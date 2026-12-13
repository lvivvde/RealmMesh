#pragma once

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace realm::test_support {

class MeshProcess final {
public:
    explicit MeshProcess(
        const std::filesystem::path& config_root, const char* tick_rate = nullptr) {
        pid_ = ::fork();
        if (pid_ < 0) throw std::runtime_error("fork failed");
        if (pid_ == 0) {
            ::execl(
                REALMMESH_MESH_EXECUTABLE,
                REALMMESH_MESH_EXECUTABLE,
                "--config",
                config_root.c_str(),
                tick_rate ? "--tick-rate" : nullptr,
                tick_rate,
                static_cast<char*>(nullptr));
            _exit(127);
        }
    }
    ~MeshProcess() { stop(); }
    MeshProcess(const MeshProcess&) = delete;
    MeshProcess& operator=(const MeshProcess&) = delete;

    [[nodiscard]] pid_t pid() const noexcept { return pid_; }

    void pause() {
        if (pid_ <= 0 || ::kill(pid_, SIGSTOP) != 0)
            throw std::runtime_error("cannot pause mesh process");
        paused_ = true;
    }

    void resume() {
        if (pid_ <= 0 || ::kill(pid_, SIGCONT) != 0)
            throw std::runtime_error("cannot resume mesh process");
        paused_ = false;
    }

    void crash() noexcept {
        if (pid_ <= 0) return;
        static_cast<void>(::kill(pid_, SIGKILL));
        int status = 0;
        while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
        pid_ = -1;
    }

    void stop() noexcept {
        if (pid_ <= 0) return;
        if (paused_) static_cast<void>(::kill(pid_, SIGCONT));
        static_cast<void>(::kill(pid_, SIGINT));
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds{5};
        int status = 0;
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
    }

private:
    pid_t pid_{-1};
    bool paused_{false};
};

[[nodiscard]] inline std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

inline void rewrite(
    const std::filesystem::path& path,
    std::string_view from,
    const std::string& to) {
    auto contents = read_file(path);
    const auto position = contents.find(from);
    if (position == std::string::npos) {
        throw std::runtime_error(
            "missing '" + std::string(from) + "' in " + path.string());
    }
    for (auto at = position; at != std::string::npos;
         at = contents.find(from, at + to.size())) {
        contents.replace(at, from.size(), to);
    }
    std::ofstream output(path, std::ios::trunc);
    output << contents;
    if (!output) throw std::runtime_error("cannot rewrite " + path.string());
}

inline void copy_configs(
    const std::filesystem::path& target, std::string_view main_config) {
    std::filesystem::copy(
        std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) / "configs",
        target,
        std::filesystem::copy_options::recursive);
    std::ofstream output(target / "main.config", std::ios::trunc);
    output << main_config;
}

}
