#include "realmmesh/network/http/http_server.hpp"

#include <gtest/gtest.h>
#include <openssl/ssl.h>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace realm::network {
namespace {

class Descriptor final {
public:
    explicit Descriptor(int value)
        : value_(value) {}
    ~Descriptor() {
        if (value_ >= 0) ::close(value_);
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    [[nodiscard]] int get() const noexcept { return value_; }

private:
    int value_;
};

struct SslContextDeleter {
    void operator()(SSL_CTX* value) const noexcept { SSL_CTX_free(value); }
};
struct SslDeleter {
    void operator()(SSL* value) const noexcept { SSL_free(value); }
};

void write_all(SSL* ssl, std::string_view bytes) {
    const auto* data = reinterpret_cast<const std::byte*>(bytes.data());
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        std::size_t written = 0;
        ASSERT_EQ(
            SSL_write_ex(ssl, data + offset, bytes.size() - offset, &written),
            1);
        offset += written;
    }
}

[[nodiscard]] std::string read_response(SSL* ssl) {
    std::string wire;
    std::array<char, 2048> buffer{};
    const auto receive = [&](std::string& into) -> bool {
        std::size_t received = 0;
        if (SSL_read_ex(ssl, buffer.data(), buffer.size(), &received) != 1) {
            ADD_FAILURE() << "connection closed before response completed";
            return false;
        }
        into.append(buffer.data(), received);
        return true;
    };
    while (wire.find("\r\n\r\n") == std::string::npos) {
        if (!receive(wire)) {
            return wire;
        }
    }
    const auto head_end = wire.find("\r\n\r\n");
    std::size_t content_length = 0;
    std::istringstream head(wire.substr(0, head_end));
    std::string line;
    while (std::getline(head, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        constexpr std::string_view name = "Content-Length:";
        if (line.rfind(name, 0) == 0) {
            content_length = std::stoul(line.substr(name.size()));
        }
    }
    const std::size_t body_target = head_end + 4 + content_length;
    while (wire.size() < body_target) {
        if (!receive(wire)) {
            return wire;
        }
    }
    return wire;
}

void expect_connection_closed(SSL* ssl) {
    std::array<char, 64> buffer{};
    std::size_t received = 0;
    const int result =
        SSL_read_ex(ssl, buffer.data(), buffer.size(), &received);
    EXPECT_NE(result, 1);
    if (result != 1) {
        const int error = SSL_get_error(ssl, result);
        EXPECT_TRUE(
            error == SSL_ERROR_ZERO_RETURN || error == SSL_ERROR_SYSCALL ||
            error == SSL_ERROR_SSL)
            << "unexpected SSL error " << error;
    }
}

class TlsClient final {
public:
    void connect(std::uint16_t port) {
        const int descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_GE(descriptor, 0);
        socket_ = std::make_unique<Descriptor>(descriptor);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        ASSERT_EQ(::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr), 1);
        ASSERT_EQ(
            ::connect(
                socket_->get(),
                reinterpret_cast<const sockaddr*>(&address),
                sizeof(address)),
            0);

        context_.reset(SSL_CTX_new(TLS_client_method()));
        ASSERT_NE(context_, nullptr);
        ASSERT_EQ(
            SSL_CTX_set_min_proto_version(context_.get(), TLS1_3_VERSION), 1);
        ASSERT_EQ(
            SSL_CTX_set_max_proto_version(context_.get(), TLS1_3_VERSION), 1);
        ASSERT_EQ(
            SSL_CTX_load_verify_locations(
                context_.get(), REALMMESH_TEST_TLS_CERTIFICATE, nullptr),
            1);
        SSL_CTX_set_verify(context_.get(), SSL_VERIFY_PEER, nullptr);

        ssl_.reset(SSL_new(context_.get()));
        ASSERT_NE(ssl_, nullptr);
        ASSERT_EQ(SSL_set_fd(ssl_.get(), socket_->get()), 1);
        ASSERT_EQ(SSL_set_tlsext_host_name(ssl_.get(), "localhost"), 1);
        ASSERT_EQ(SSL_set1_host(ssl_.get(), "localhost"), 1);
        static constexpr std::array<unsigned char, 9> alpn{
            8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
        ASSERT_EQ(SSL_set_alpn_protos(ssl_.get(), alpn.data(), alpn.size()), 0);
        ASSERT_EQ(SSL_connect(ssl_.get()), 1);
    }

    void assert_negotiated_http1_over_tls13() {
        EXPECT_EQ(SSL_version(ssl_.get()), TLS1_3_VERSION);
        const unsigned char* selected_alpn = nullptr;
        unsigned int selected_alpn_size = 0;
        SSL_get0_alpn_selected(ssl_.get(), &selected_alpn, &selected_alpn_size);
        EXPECT_EQ(
            std::string(
                reinterpret_cast<const char*>(selected_alpn),
                selected_alpn_size),
            "http/1.1");
    }

    void send(std::string_view wire) { write_all(ssl_.get(), wire); }

    [[nodiscard]] std::string read_response() {
        return ::realm::network::read_response(ssl_.get());
    }

    void expect_closed() { expect_connection_closed(ssl_.get()); }

    void half_close() {
        ASSERT_GE(SSL_shutdown(ssl_.get()), 0);
        ASSERT_EQ(::shutdown(socket_->get(), SHUT_WR), 0);
    }

private:
    std::unique_ptr<Descriptor> socket_;
    std::unique_ptr<SSL_CTX, SslContextDeleter> context_;
    std::unique_ptr<SSL, SslDeleter> ssl_;
};

struct CapturedRequest final {
    std::string method;
    std::string target;
    std::string host;
    std::string body;
};

std::jthread run_server(HttpServer& server, std::atomic<bool>& stop) {
    return std::jthread([&server, &stop] {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
            server.poll_once(std::chrono::milliseconds(20));
        }
    });
}

TEST(HttpServerTest, ServesKeepAliveRequestsOverTls13WithAlpn) {
    std::vector<CapturedRequest> requests;
    std::mutex capture_mutex;
    auto handler = [&](const Http1Request& request) -> Http1Response {
        {
            const std::lock_guard lock(capture_mutex);
            requests.push_back({
                .method = request.method,
                .target = request.target,
                .host =
                    request.header("host") == nullptr
                        ? std::string{}
                        : *request.header("host"),
                .body = request.body,
            });
        }
        if (request.method == "GET") {
            return {.status = 200, .headers = {}, .body = "queue-progress"};
        }
        return {.status = 202, .headers = {}, .body = "verify-accepted"};
    };

    HttpServerConfig config;
    config.tls_identity = {
        .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
        .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
        .alpn = "http/1.1",
    };
    HttpServer server("127.0.0.1", 0, config, handler);
    std::atomic<bool> stop{false};
    std::jthread server_thread = run_server(server, stop);

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.assert_negotiated_http1_over_tls13();

    client.send("GET /v1/queue/progress HTTP/1.1\r\n"
                "Host: login.realmmesh.example\r\n"
                "\r\n");
    const auto first = client.read_response();
    EXPECT_EQ(first.find("HTTP/1.1 200 "), 0U);
    EXPECT_NE(first.find("Content-Length: 14"), std::string::npos);
    EXPECT_NE(first.find("Connection: keep-alive"), std::string::npos);
    EXPECT_NE(first.rfind("queue-progress"), std::string::npos);

    client.send("POST /v1/login/verify HTTP/1.1\r\n"
                "Host: login.realmmesh.example\r\n"
                "Content-Length: 19\r\n"
                "\r\n"
                "{\"account\":\"edwin\"}");
    const auto second = client.read_response();
    EXPECT_EQ(second.find("HTTP/1.1 202 "), 0U);
    EXPECT_NE(second.rfind("verify-accepted"), std::string::npos);

    stop = true;
    server_thread.join();

    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests[0].method, "GET");
    EXPECT_EQ(requests[0].target, "/v1/queue/progress");
    EXPECT_EQ(requests[0].host, "login.realmmesh.example");
    EXPECT_EQ(requests[0].body, "");
    EXPECT_EQ(requests[1].method, "POST");
    EXPECT_EQ(requests[1].target, "/v1/login/verify");
    EXPECT_EQ(requests[1].body, "{\"account\":\"edwin\"}");
}

TEST(HttpServerTest, RejectsUnsupportedVersionThenCloses) {
    HttpServerConfig config;
    config.tls_identity = {
        .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
        .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
        .alpn = "http/1.1",
    };
    HttpServer server(
        "127.0.0.1",
        0,
        config,
        [](const Http1Request&) -> Http1Response {
            return {.status = 200, .headers = {}, .body = "ok"};
        });
    std::atomic<bool> stop{false};
    std::jthread server_thread = run_server(server, stop);

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET / HTTP/1.0\r\n"
                "Host: login.realmmesh.example\r\n"
                "\r\n");
    const auto response = client.read_response();
    EXPECT_EQ(response.find("HTTP/1.1 505 "), 0U);
    EXPECT_NE(response.find("Connection: close"), std::string::npos);
    client.expect_closed();

    stop = true;
    server_thread.join();
}

TEST(HttpServerTest, HonorsClientRequestedClose) {
    HttpServerConfig config;
    config.tls_identity = {
        .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
        .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
        .alpn = "http/1.1",
    };
    HttpServer server(
        "127.0.0.1",
        0,
        config,
        [](const Http1Request&) -> Http1Response {
            return {.status = 200, .headers = {}, .body = "ok"};
        });
    std::atomic<bool> stop{false};
    std::jthread server_thread = run_server(server, stop);

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET /v1/health HTTP/1.1\r\n"
                "Host: login.realmmesh.example\r\n"
                "Connection: close\r\n"
                "\r\n");
    const auto response = client.read_response();
    EXPECT_EQ(response.find("HTTP/1.1 200 "), 0U);
    EXPECT_NE(response.find("Connection: close"), std::string::npos);
    client.expect_closed();

    stop = true;
    server_thread.join();
}

[[nodiscard]] HttpServerConfig test_config() {
    HttpServerConfig config;
    config.tls_identity = {
        .certificate_chain_file = REALMMESH_TEST_TLS_CERTIFICATE,
        .private_key_file = REALMMESH_TEST_TLS_PRIVATE_KEY,
        .alpn = "http/1.1",
    };
    return config;
}

TEST(HttpServerTest, DeferredResponseHoldsPipelinedRequestsUntilCompleted) {
    std::vector<std::string> dispatched;
    std::vector<std::pair<HttpResponseToken, std::string>> pending;
    std::mutex capture_mutex;
    std::atomic<bool> release{false};
    HttpServer server(
        "127.0.0.1",
        0,
        test_config(),
        [&](const Http1Request& request,
            HttpResponseToken token) -> HttpHandlerResult {
            const std::lock_guard lock(capture_mutex);
            dispatched.push_back(request.target);
            pending.emplace_back(token, request.target);
            return HttpDeferred{};
        });
    std::atomic<bool> stop{false};
    std::jthread server_thread([&] {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
            server.poll_once(std::chrono::milliseconds(5));
            if (!release.load()) continue;
            std::vector<std::pair<HttpResponseToken, std::string>> ready;
            {
                const std::lock_guard lock(capture_mutex);
                ready.swap(pending);
            }
            for (auto& [token, target] : ready) {
                EXPECT_TRUE(server.complete(
                    token,
                    {.status = 200, .headers = {}, .body = "done" + target}));
            }
        }
    });

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET /a HTTP/1.1\r\nHost: x\r\n\r\n"
                "GET /b HTTP/1.1\r\nHost: x\r\n\r\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    {
        const std::lock_guard lock(capture_mutex);
        EXPECT_EQ(dispatched, std::vector<std::string>{"/a"});
    }

    release = true;
    const auto first = client.read_response();
    EXPECT_EQ(first.find("HTTP/1.1 200 "), 0U);
    EXPECT_NE(first.find("Connection: keep-alive"), std::string::npos);
    EXPECT_NE(first.rfind("done/a"), std::string::npos);
    const auto second = client.read_response();
    EXPECT_NE(second.rfind("done/b"), std::string::npos);

    client.send("GET /c HTTP/1.1\r\nHost: x\r\n\r\n");
    const auto third = client.read_response();
    EXPECT_NE(third.rfind("done/c"), std::string::npos);

    stop = true;
    server_thread.join();
}

TEST(HttpServerTest, CompletingAfterConnectionClosedReturnsFalse) {
    auto config = test_config();
    config.idle_timeout = std::chrono::milliseconds(100);
    std::atomic<HttpResponseToken> token{0};
    std::atomic<bool> deferred{false};
    HttpServer server(
        "127.0.0.1",
        0,
        config,
        [&](const Http1Request&, HttpResponseToken issued) -> HttpHandlerResult {
            token = issued;
            deferred = true;
            return HttpDeferred{};
        });

    TlsClient client;
    std::atomic<bool> stop{false};
    std::jthread server_thread = run_server(server, stop);
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET /slow HTTP/1.1\r\nHost: x\r\n\r\n");
    client.expect_closed();
    stop = true;
    server_thread.join();

    ASSERT_TRUE(deferred.load());
    EXPECT_FALSE(server.complete(
        token.load(), {.status = 200, .headers = {}, .body = "late"}));
}

TEST(HttpServerTest, DeferredResponseSurvivesClientHalfClose) {
    std::atomic<HttpResponseToken> token{0};
    std::atomic<bool> deferred{false};
    std::atomic<bool> release{false};
    std::atomic<bool> completed{false};
    HttpServer server(
        "127.0.0.1",
        0,
        test_config(),
        [&](const Http1Request&, HttpResponseToken issued) -> HttpHandlerResult {
            token = issued;
            deferred = true;
            return HttpDeferred{};
        });
    std::atomic<bool> stop{false};
    std::jthread server_thread([&] {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!stop.load() && std::chrono::steady_clock::now() < deadline) {
            server.poll_once(std::chrono::milliseconds(5));
            if (release.load() && deferred.load() && !completed.load()) {
                completed = server.complete(
                    token.load(), {.status = 200, .headers = {}, .body = "late"});
            }
        }
    });

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET /slow HTTP/1.1\r\nHost: x\r\n\r\n");
    const auto deferred_by =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!deferred.load() && std::chrono::steady_clock::now() < deferred_by) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(deferred.load());
    ASSERT_NO_FATAL_FAILURE(client.half_close());
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    release = true;
    const auto response = client.read_response();
    EXPECT_EQ(response.find("HTTP/1.1 200 "), 0U);
    EXPECT_NE(response.rfind("late"), std::string::npos);
    client.expect_closed();

    stop = true;
    server_thread.join();
    EXPECT_TRUE(completed.load());
}

TEST(HttpServerTest, DeferringHandlerMayAnswerImmediately) {
    HttpServer server(
        "127.0.0.1",
        0,
        test_config(),
        [](const Http1Request&, HttpResponseToken) -> HttpHandlerResult {
            return Http1Response{.status = 503, .headers = {{"Retry-After", "1"}}, .body = ""};
        });
    std::atomic<bool> stop{false};
    std::jthread server_thread = run_server(server, stop);

    TlsClient client;
    ASSERT_NO_FATAL_FAILURE(client.connect(server.local_port()));
    client.send("GET /busy HTTP/1.1\r\nHost: x\r\n\r\n");
    const auto response = client.read_response();
    EXPECT_EQ(response.find("HTTP/1.1 503 "), 0U);
    EXPECT_NE(response.find("Retry-After: 1"), std::string::npos);

    stop = true;
    server_thread.join();
}

}
}
