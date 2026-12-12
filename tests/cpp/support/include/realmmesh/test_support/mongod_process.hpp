#pragma once


#include "realmmesh/test_support/etcd_process.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <charconv>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace realm::test_support {

class MongodProcess final {
public:
    enum class TestCommands { Disabled, Enabled };

private:
    enum class Ownership { Private, Ctest };
    explicit MongodProcess(
        Ownership ownership,
        TestCommands test_commands = TestCommands::Disabled)
        : shared_(ownership == Ownership::Ctest) {
        if (ownership == Ownership::Ctest && borrow_ctest_fixture()) return;
        const auto binary = tool_binary(
            "REALMMESH_MONGOD_BINARY", "mongodb-8.0.32", "mongod");
        std::error_code error;
        data_dir_ = std::filesystem::temp_directory_path() /
            ("realmmesh-mongod-" +
             std::to_string(static_cast<long long>(::getpid())) + "-" +
             std::to_string(next_instance()));
        std::filesystem::remove_all(data_dir_, error);
        std::filesystem::create_directories(data_dir_, error);
        if (error) throw std::runtime_error("cannot create mongod data dir");

        port_ = unused_loopback_ports(1).at(0);
        const auto port = std::to_string(port_);
        const auto log = (data_dir_ / "mongod.log").string();
        pid_ = ::fork();
        if (pid_ < 0) throw std::runtime_error("fork failed");
        if (pid_ == 0) {
            if (test_commands == TestCommands::Enabled) {
                ::execlp(
                    binary.c_str(),
                    binary.c_str(),
                    "--replSet",
                    "rs0",
                    "--bind_ip",
                    "127.0.0.1",
                    "--port",
                    port.c_str(),
                    "--dbpath",
                    data_dir_.c_str(),
                    "--logpath",
                    log.c_str(),
                    "--nounixsocket",
                    "--wiredTigerCacheSizeGB",
                    "0.25",
                    "--setParameter",
                    "enableTestCommands=1",
                    static_cast<char*>(nullptr));
                _exit(127);
            }
            ::execlp(
                binary.c_str(),
                binary.c_str(),
                "--replSet",
                "rs0",
                "--bind_ip",
                "127.0.0.1",
                "--port",
                port.c_str(),
                "--dbpath",
                data_dir_.c_str(),
                "--logpath",
                log.c_str(),
                "--nounixsocket",
                "--wiredTigerCacheSizeGB",
                "0.25",
                static_cast<char*>(nullptr));
            _exit(127);
        }
        try {
            initiate_replica_set();
        } catch (...) {
            stop();
            throw;
        }
    }

public:
    MongodProcess() : MongodProcess(Ownership::Private) {}
    explicit MongodProcess(TestCommands test_commands)
        : MongodProcess(Ownership::Private, test_commands) {}
    ~MongodProcess() { stop(); }
    MongodProcess(const MongodProcess&) = delete;
    MongodProcess& operator=(const MongodProcess&) = delete;

    [[nodiscard]] static MongodProcess& shared() {
        static MongodProcess process{Ownership::Ctest};
        return process;
    }

    void stop() noexcept {
        if (borrowed_) return;
        if (pid_ > 0) {
            static_cast<void>(::kill(pid_, SIGCONT));
            static_cast<void>(::kill(pid_, SIGTERM));
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
            int status = 0;
            while (true) {
                const auto reaped = ::waitpid(pid_, &status, WNOHANG);
                if (reaped == pid_ || (reaped < 0 && errno == ECHILD)) break;
                if (std::chrono::steady_clock::now() >= deadline) {
                    static_cast<void>(::kill(pid_, SIGKILL));
                    while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
            pid_ = -1;
        }
        std::error_code error;
        std::filesystem::remove_all(data_dir_, error);
    }

    /// 只允许暂停此对象独占的后端；共享 CTest 实例不可被故障注入。
    void pause() {
        if (borrowed_ || pid_ <= 0 || ::kill(pid_, SIGSTOP) != 0)
            throw std::runtime_error("cannot pause private mongod process");
    }
    void resume() {
        if (borrowed_ || pid_ <= 0 || ::kill(pid_, SIGCONT) != 0)
            throw std::runtime_error("cannot resume private mongod process");
    }

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    /// 是否为 shared() 返回的共享副本集(CTest 借用或本二进制内共享)。
    [[nodiscard]] bool is_shared() const noexcept { return shared_; }

    [[nodiscard]] std::string uri() const {
        return "mongodb://127.0.0.1:" + std::to_string(port_) +
               "/?replicaSet=rs0";
    }

    [[nodiscard]] static std::string fresh_database() {
        return "realmmesh_test_" +
               std::to_string(static_cast<long long>(::getpid())) + "_" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
               std::to_string(next_instance());
    }

    /// 删除 fresh_database() 建的库，控制共享副本集上库与集合的累积。
    /// 只接受 realmmesh_test_ 前缀；清理失败不影响用例结论，故不抛错，
    /// 但把失败写到 stderr,库静默累积时日志里有迹可查。
    void drop_database(const std::string& database) const noexcept {
        if (port_ == 0 || !database.starts_with("realmmesh_test_")) return;
        try {
            const char* initializer = selected_initializer();
            const auto dropped =
                initializer != nullptr && *initializer != '\0'
                    ? run_process(
                          initializer,
                          {"--drop-database",
                           "127.0.0.1:" + std::to_string(port_),
                           database})
                    : run_mongosh(
                          "mongodb://127.0.0.1:" + std::to_string(port_) +
                              "/" + database + "?replicaSet=rs0",
                          "db.dropDatabase()");
            if (dropped.status != 0) {
                std::fprintf(
                    stderr,
                    "warning: dropping test database %s failed (status %d): "
                    "%s\n",
                    database.c_str(),
                    dropped.status,
                    dropped.output.c_str());
            }
        } catch (const std::exception& error) {
            std::fprintf(
                stderr,
                "warning: dropping test database %s failed: %s\n",
                database.c_str(),
                error.what());
        } catch (...) {
        }
    }

    [[nodiscard]] std::string eval(
        const std::string& database, const std::string& script) const {
        const auto [status, output] = run_mongosh(
            "mongodb://127.0.0.1:" + std::to_string(port_) + "/" + database +
                "?replicaSet=rs0",
            script);
        if (status != 0) {
            throw std::runtime_error("mongosh eval failed: " + output);
        }
        return output;
    }

private:
    struct Captured final {
        int status{-1};
        std::string output;
    };

    [[nodiscard]] static std::uint64_t next_instance() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }

    [[nodiscard]] static std::string tool_binary(
        const char* environment,
        [[maybe_unused]] const char* tool_directory,
        const char* name) {
        const char* override_path = std::getenv(environment);
        if (override_path != nullptr && *override_path != '\0') {
            return override_path;
        }
        if (const char* path = std::getenv("PATH"); path != nullptr) {
            std::string_view remaining(path);
            while (!remaining.empty()) {
                const auto separator = remaining.find(':');
                const auto directory = remaining.substr(0, separator);
                if (!directory.empty()) {
                    const auto candidate =
                        std::filesystem::path(directory) / name;
                    if (::access(candidate.c_str(), X_OK) == 0) {
                        return candidate.string();
                    }
                }
                if (separator == std::string_view::npos) break;
                remaining.remove_prefix(separator + 1);
            }
        }
#ifdef REALMMESH_TEST_SOURCE_DIR
        const auto in_tree = std::filesystem::path(REALMMESH_TEST_SOURCE_DIR) /
            ".tools" / tool_directory / "bin" / name;
        if (std::filesystem::is_regular_file(in_tree)) return in_tree.string();
#endif
        return name;
    }

    [[nodiscard]] static Captured run_mongosh(
        const std::string& connection, const std::string& script) {
        const auto binary = tool_binary(
            "REALMMESH_MONGOSH_BINARY", "mongosh-2.12.0", "mongosh");
        auto captured = run_process(binary, {connection, "--quiet", "--norc", "--eval", script});
        if (captured.status == 127) {
            throw std::runtime_error(
                "mongosh not found at " + binary +
                "; install MongoDB first (see tests/README.md)");
        }
        return captured;
    }

    [[nodiscard]] static Captured run_process(
        const std::string& binary, const std::vector<std::string>& arguments) {
        std::vector<char*> argv{const_cast<char*>(binary.c_str())};
        for (const auto& argument : arguments) {
            argv.push_back(const_cast<char*>(argument.c_str()));
        }
        argv.push_back(nullptr);
        std::array<int, 2> pipe_fds{};
        if (::pipe(pipe_fds.data()) != 0) {
            throw std::runtime_error("cannot create mongosh pipe");
        }
        const pid_t child = ::fork();
        if (child < 0) {
            ::close(pipe_fds[0]);
            ::close(pipe_fds[1]);
            throw std::runtime_error("fork failed");
        }
        if (child == 0) {
            ::dup2(pipe_fds[1], STDOUT_FILENO);
            ::dup2(pipe_fds[1], STDERR_FILENO);
            ::close(pipe_fds[0]);
            ::close(pipe_fds[1]);
            ::execvp(binary.c_str(), argv.data());
            _exit(127);
        }
        ::close(pipe_fds[1]);
        Captured captured;
        std::array<char, 4096> buffer{};
        while (true) {
            const auto count = ::read(pipe_fds[0], buffer.data(), buffer.size());
            if (count <= 0) break;
            captured.output.append(
                buffer.data(), static_cast<std::size_t>(count));
        }
        ::close(pipe_fds[0]);
        int status = 0;
        static_cast<void>(::waitpid(child, &status, 0));
        captured.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        while (!captured.output.empty() && captured.output.back() == '\n') {
            captured.output.pop_back();
        }
        return captured;
    }

    [[nodiscard]] static const char* selected_initializer() {
        const char* initializer = std::getenv("REALMMESH_TEST_MONGODB_INITIALIZER");
#ifdef REALMMESH_TEST_MONGODB_INITIALIZER_PATH
        if (initializer == nullptr || *initializer == '\0') {
            initializer = REALMMESH_TEST_MONGODB_INITIALIZER_PATH;
        }
#endif
        return initializer;
    }

    bool borrow_ctest_fixture() {
        const char* root = std::getenv("REALMMESH_TEST_MONGODB_SESSION_DIRECTORY");
        if (root == nullptr || *root == '\0') return false;
        auto owner = ::getppid();
        if (const char* selected = std::getenv("REALMMESH_TEST_MONGODB_OWNER")) {
            const std::string_view text{selected};
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), owner);
            if (error != std::errc{} || end != text.data() + text.size() || owner <= 0) {
                throw std::runtime_error("invalid CTest MongoDB fixture owner");
            }
            auto ancestor = ::getppid();
            for (int depth = 0; ancestor > 1 && ancestor != owner && depth < 64; ++depth) {
                const auto parent = run_process("ps", {"-p", std::to_string(ancestor), "-o", "ppid="});
                if (parent.status != 0) break;
                try { ancestor = static_cast<pid_t>(std::stol(parent.output)); }
                catch (...) { break; }
            }
            if (ancestor != owner) throw std::runtime_error("CTest MongoDB owner is not an ancestor");
        }
        std::ifstream ready{std::filesystem::path{root} /
            ("ctest-" + std::to_string(owner)) / "port"};
        long recorded_owner = 0;
        long guardian = 0;
        int port = 0;
        std::string extra;
        if (!(ready >> recorded_owner >> guardian >> port) || (ready >> extra) ||
            recorded_owner != owner || guardian <= 0 || port <= 0 || port > 65535 ||
            ::kill(static_cast<pid_t>(guardian), 0) != 0) {
            throw std::runtime_error("shared MongoDB fixture is not ready for this CTest owner");
        }
        const char* initializer = selected_initializer();
        if (initializer == nullptr || *initializer == '\0') {
            throw std::runtime_error("shared MongoDB fixture requires its native initializer");
        }
        port_ = static_cast<std::uint16_t>(port);
        const auto initialized = run_process(initializer, {"127.0.0.1:" + std::to_string(port_), "30000"});
        if (initialized.status != 0) {
            throw std::runtime_error("shared MongoDB readiness failed: " + initialized.output);
        }
        borrowed_ = true;
        return true;
    }

    void initiate_replica_set() {
        using namespace std::chrono_literals;
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (!loopback_port_open(port_)) {
            int status = 0;
            if (::waitpid(pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                throw std::runtime_error(
                    "mongod exited during startup; install MongoDB first "
                    "(see tests/README.md)");
            }
            if (std::chrono::steady_clock::now() > deadline) {
                throw std::runtime_error("mongod did not open its port");
            }
            std::this_thread::sleep_for(20ms);
        }

        const char* initializer = selected_initializer();
        if (initializer != nullptr && *initializer != '\0') {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) throw std::runtime_error("mongod initialization deadline exceeded");
            const auto result = run_process(initializer, {
                "127.0.0.1:" + std::to_string(port_), std::to_string(remaining)});
            if (result.status != 0) {
                throw std::runtime_error("MongoDB fixture initializer failed: " + result.output);
            }
            return;
        }

        const auto direct = "mongodb://127.0.0.1:" + std::to_string(port_) +
                            "/?directConnection=true";
        const auto member = "127.0.0.1:" + std::to_string(port_);
        const auto initiated = run_mongosh(
            direct,
            "rs.initiate({_id: 'rs0', members: [{_id: 0, host: '" + member +
                "'}]}); print('ok')");
        if (initiated.status != 0) {
            throw std::runtime_error(
                "rs.initiate failed: " + initiated.output);
        }
        while (std::chrono::steady_clock::now() < deadline) {
            const auto primary =
                run_mongosh(direct, "print(db.hello().isWritablePrimary)");
            if (primary.status == 0 && primary.output == "true") return;
            std::this_thread::sleep_for(100ms);
        }
        throw std::runtime_error("mongod did not become a writable primary");
    }

    bool shared_{false};
    bool borrowed_{false};
    pid_t pid_{-1};
    std::uint16_t port_{0};
    std::filesystem::path data_dir_;
};

///
/// 指向共享副本集时放宽超时：全量 CTest 下共享 mongod 偶发 2 秒以上的
/// journal/majority 等待，生产的 2 秒快速失败会让服务回 3010。写关注等待
/// 放到 4.5 秒，套接字超时 7 秒必须长于它，免得驱动先断开、写结果未知;
/// 用例经 retry_unavailable 发的请求截止再长于二者(见 journey_fixture.hpp
/// 的 data_call_deadline),服务先回可重试的 3010。层级：写关注 < 套接字
/// < 请求截止。with_transaction 对提交的写关注超时会自动重试，单次请求
/// 的服务端耗时没有严格上界，截止只覆盖一次重试的常见情形。独占
/// mongod(含故障注入夹具)保持生产值，暂停后端时的时序不变。
inline void point_player_data_at(
    const std::filesystem::path& config_root,
    const MongodProcess& mongod,
    const std::string& database) {
    const auto file = config_root / "common" / "player_data.lua";
    std::string contents;
    {
        std::ifstream input(file);
        contents.assign(
            std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>());
    }
    const auto replace = [&](std::string_view from, const std::string& to) {
        const auto position = contents.find(from);
        if (position == std::string::npos) {
            throw std::runtime_error(
                "player_data.lua lacks " + std::string(from));
        }
        contents.replace(position, from.size(), to);
    };
    replace(
        R"(uri = "mongodb://127.0.0.1:27017/?replicaSet=rs0")",
        "uri = \"" + mongod.uri() + "\"");
    replace(R"(database = "realmmesh")", "database = \"" + database + "\"");
    if (mongod.is_shared()) {
        replace("socket_timeout_ms = 2000", "socket_timeout_ms = 7000");
        replace(
            "write_concern_timeout_ms = 2000",
            "write_concern_timeout_ms = 4500");
    }
    if (const auto start = contents.find("uri_environment");
        start != std::string::npos) {
        const auto line_start = contents.rfind('\n', start);
        const auto line_end = contents.find('\n', start);
        contents.erase(
            line_start == std::string::npos ? 0 : line_start + 1,
            line_end == std::string::npos ? std::string::npos
                                          : line_end - line_start);
    }
    std::ofstream output(file, std::ios::trunc);
    output << contents;
    if (!output) {
        throw std::runtime_error("cannot rewrite " + file.string());
    }
}

}
