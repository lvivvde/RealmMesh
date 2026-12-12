#pragma once


#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace realm::test_support {

class LoopbackPortReservations final {
public:
    LoopbackPortReservations() = default;
    ~LoopbackPortReservations() { release(); }
    LoopbackPortReservations(const LoopbackPortReservations&) = delete;
    LoopbackPortReservations& operator=(const LoopbackPortReservations&) = delete;

    [[nodiscard]] std::uint16_t reserve() {
        auto& descriptor = descriptors_.emplace_back(-1);
#if defined(SOCK_CLOEXEC)
        descriptor = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
        descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
        if (descriptor >= 0 && ::fcntl(descriptor, F_SETFD, FD_CLOEXEC) < 0)
            throw std::runtime_error("cannot isolate probe socket");
#endif
        if (descriptor < 0)
            throw std::runtime_error("cannot open probe socket");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(
                descriptor,
                reinterpret_cast<const sockaddr*>(&address),
                sizeof(address)) != 0)
            throw std::runtime_error("cannot bind probe socket");
        socklen_t length = sizeof(address);
        if (::getsockname(
                descriptor,
                reinterpret_cast<sockaddr*>(&address),
                &length) != 0)
            throw std::runtime_error("cannot read probe socket port");
        return ntohs(address.sin_port);
    }

    void release() noexcept {
        for (const int descriptor : descriptors_)
            if (descriptor >= 0) ::close(descriptor);
        descriptors_.clear();
    }

private:
    std::vector<int> descriptors_;
};

[[nodiscard]] inline std::vector<std::uint16_t> unused_loopback_ports(
    std::size_t count) {
    LoopbackPortReservations reservations;
    std::vector<std::uint16_t> ports;
    ports.reserve(count);
    for (std::size_t index = 0; index < count; ++index)
        ports.push_back(reservations.reserve());
    return ports;
}

[[nodiscard]] inline bool loopback_port_open(
    std::uint16_t port,
    std::chrono::milliseconds timeout = std::chrono::milliseconds{-1}) {
    const int descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool bounded = timeout.count() >= 0;
    if (bounded && ::fcntl(descriptor, F_SETFL, O_NONBLOCK) < 0) {
        ::close(descriptor);
        throw std::runtime_error("cannot configure port probe");
    }
    bool open = ::connect(
        descriptor,
        reinterpret_cast<const sockaddr*>(&address),
        sizeof(address)) == 0;
    if (bounded && !open && errno == EINPROGRESS) {
        pollfd probe{descriptor, POLLOUT, 0};
        int error = 0;
        socklen_t length = sizeof(error);
        open = ::poll(&probe, 1, static_cast<int>(timeout.count())) > 0 &&
               (probe.revents & POLLOUT) != 0 &&
               ::getsockopt(
                   descriptor, SOL_SOCKET, SO_ERROR, &error, &length) == 0 &&
               error == 0;
    }
    ::close(descriptor);
    return open;
}

[[nodiscard]] inline bool etcd_health_ready(std::uint16_t port) {
    const int descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    if (descriptor < 0) return false;
    const timeval timeout{.tv_sec = 0, .tv_usec = 200'000};
    static_cast<void>(::setsockopt(
        descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
    static_cast<void>(::setsockopt(
        descriptor, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(
            descriptor,
            reinterpret_cast<const sockaddr*>(&address),
            sizeof(address)) != 0) {
        ::close(descriptor);
        return false;
    }

    constexpr std::string_view request =
        "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    std::size_t sent = 0;
    while (sent < request.size()) {
        const auto count = ::send(
            descriptor, request.data() + sent, request.size() - sent, 0);
        if (count <= 0) {
            ::close(descriptor);
            return false;
        }
        sent += static_cast<std::size_t>(count);
    }

    std::string response;
    std::array<char, 1024> buffer{};
    while (true) {
        const auto count = ::recv(descriptor, buffer.data(), buffer.size(), 0);
        if (count <= 0) break;
        response.append(buffer.data(), static_cast<std::size_t>(count));
    }
    ::close(descriptor);
    return response.find(" 200 ") != std::string::npos &&
           response.find("\"health\":\"true\"") != std::string::npos;
}

class EtcdProcess final {
public:
    EtcdProcess() {
        const auto binary = etcd_binary();
        if (!std::filesystem::is_regular_file(binary)) {
            throw std::runtime_error(
                "etcd binary not found at " + binary.string() +
                "; run ./scripts/install-etcd.sh first");
        }
        std::error_code error;
        data_dir_ = std::filesystem::temp_directory_path() /
            ("realmmesh-etcd-" +
             std::to_string(static_cast<long long>(::getpid())));
        std::filesystem::remove_all(data_dir_, error);
        std::filesystem::create_directories(data_dir_, error);
        if (error) throw std::runtime_error("cannot create etcd data dir");

        const auto ports = unused_loopback_ports(2);
        client_port_ = ports.at(0);
        peer_port_ = ports.at(1);
        const std::string client_url =
            "http://127.0.0.1:" + std::to_string(client_port_);
        const std::string peer_url =
            "http://127.0.0.1:" + std::to_string(peer_port_);
        const std::string cluster = "realmmesh-test=" + peer_url;

        pid_ = ::fork();
        if (pid_ < 0) throw std::runtime_error("fork failed");
        if (pid_ == 0) {
            ::execl(
                binary.c_str(),
                binary.c_str(),
                "--name",
                "realmmesh-test",
                "--data-dir",
                data_dir_.c_str(),
                "--listen-client-urls",
                client_url.c_str(),
                "--advertise-client-urls",
                client_url.c_str(),
                "--listen-peer-urls",
                peer_url.c_str(),
                "--initial-advertise-peer-urls",
                peer_url.c_str(),
                "--initial-cluster",
                cluster.c_str(),
                "--log-level",
                "error",
                static_cast<char*>(nullptr));
            _exit(127);
        }
    }
    ~EtcdProcess() { stop(); }
    EtcdProcess(const EtcdProcess&) = delete;
    EtcdProcess& operator=(const EtcdProcess&) = delete;

    void stop() noexcept {
        if (pid_ <= 0) return;
        if (paused_) {
            static_cast<void>(::kill(pid_, SIGCONT));
            paused_ = false;
        }
        static_cast<void>(::kill(pid_, SIGTERM));
        int status = 0;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds{2};
        for (;;) {
            const auto reaped = ::waitpid(pid_, &status, WNOHANG);
            if (reaped == pid_ || (reaped < 0 && errno == ECHILD)) break;
            if (std::chrono::steady_clock::now() >= deadline) {
                static_cast<void>(::kill(pid_, SIGKILL));
                while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
                }
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
        pid_ = -1;
        std::error_code error;
        std::filesystem::remove_all(data_dir_, error);
    }

    void pause() {
        if (pid_ <= 0 || ::kill(pid_, SIGSTOP) != 0) {
            throw std::runtime_error("cannot pause etcd process");
        }
        paused_ = true;
    }

    void resume() {
        if (pid_ <= 0 || ::kill(pid_, SIGCONT) != 0) {
            throw std::runtime_error("cannot resume etcd process");
        }
        paused_ = false;
    }

    [[nodiscard]] std::string endpoint() const {
        return "http://127.0.0.1:" + std::to_string(client_port_);
    }

    void wait_ready(std::chrono::milliseconds timeout =
                        std::chrono::milliseconds{10'000}) {
        using namespace std::chrono_literals;
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (etcd_health_ready(client_port_)) return;
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("etcd did not open its client port");
    }

private:
    [[nodiscard]] static std::filesystem::path etcd_binary() {
        const char* override_path = std::getenv("REALMMESH_ETCD_BINARY");
        if (override_path != nullptr && *override_path != '\0') {
            return override_path;
        }
#ifdef REALMMESH_TEST_SOURCE_DIR
        const std::filesystem::path in_tree =
            std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) / ".tools" /
            "etcd-v3.6.14" / "etcd";
        if (std::filesystem::is_regular_file(in_tree)) {
            return in_tree;
        }
#endif
        return "etcd";
    }

    pid_t pid_{-1};
    std::uint16_t client_port_{0};
    std::uint16_t peer_port_{0};
    std::filesystem::path data_dir_;
    bool paused_{false};
};

}
