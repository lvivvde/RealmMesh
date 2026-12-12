#include "realmmesh/game/common/player_data_store.hpp"
#include "realmmesh/network/tcp/tcp_listener.hpp"
#include "realmmesh/player_data_internal/v1/player_data_internal.pb.h"
#include "realmmesh/test_support/mongod_process.hpp"

#include <gtest/gtest.h>
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace wire = realmmesh::protocol::player_data_internal::v1;

wire::DataRequest request_for(const std::string& uri, const std::string& database,
                              Clock::time_point deadline) {
    wire::DataRequest request;
    request.set_version(2);
    request.set_uri(uri);
    request.set_database(database);
    request.set_server_selection_ms(5000);
    request.set_socket_ms(10000);
    request.set_write_concern_ms(2000);
    request.set_transaction_ms(5000);
    request.set_pool_wait_ms(2000);
    request.set_work_deadline_ns(std::chrono::duration_cast<std::chrono::nanoseconds>(
        deadline.time_since_epoch()).count());
    request.set_account_id(42);
    request.set_realm_id(1);
    return request;
}

class Worker {
public:
    Worker() {
        int sockets[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0)
            throw std::runtime_error("socketpair failed");
        pid_ = ::fork();
        if (pid_ == 0) {
            ::close(sockets[0]);
            if (::dup2(sockets[1], 3) < 0) ::_exit(126);
            if (sockets[1] != 3) ::close(sockets[1]);
            ::execl(REALMMESH_MESH_EXECUTABLE, REALMMESH_MESH_EXECUTABLE,
                    "--player-data-worker", static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(sockets[1]);
        fd_ = sockets[0];
        if (pid_ < 0) { ::close(fd_); fd_ = -1; throw std::runtime_error("fork failed"); }
    }
    ~Worker() {
        disconnect();
        if (pid_ > 0) {
            ::kill(pid_, SIGKILL);
            while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        }
    }
    void disconnect() { if (fd_ >= 0) { ::close(fd_); fd_ = -1; } }
    void send(const std::string& bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::write(fd_, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("worker write failed");
            offset += static_cast<std::size_t>(count);
        }
    }
    void frame(const std::string& bytes) {
        const auto length = htonl(static_cast<std::uint32_t>(bytes.size()));
        send(std::string(reinterpret_cast<const char*>(&length), sizeof(length)) + bytes);
    }
    bool reported_unavailable() const {
        std::uint32_t length{};
        if (::recv(fd_, &length, sizeof(length), MSG_WAITALL) != sizeof(length)) return false;
        const auto size = ntohl(length);
        if (size == 0 || size > 65536) return false;
        std::string bytes(size, '\0');
        if (::recv(fd_, bytes.data(), size, MSG_WAITALL) != static_cast<ssize_t>(size)) return false;
        wire::DataReply reply;
        return reply.ParseFromString(bytes) && reply.version() == 2 && !reply.ok();
    }
    int exit_code() {
        const auto deadline = Clock::now() + 2s;
        int status = 0;
        while (Clock::now() < deadline) {
            const auto result = ::waitpid(pid_, &status, WNOHANG);
            if (result == pid_) {
                pid_ = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
            }
            if (result < 0 && errno != EINTR) return -3;
            std::this_thread::sleep_for(1ms);
        }
        return -1;
    }
private:
    pid_t pid_{-1};
    int fd_{-1};
};

TEST(RealmWorkerTest, RejectsOversizeVersionMismatchAndTruncatedFrames) {
    {
        Worker worker;
        const auto length = htonl(65537);
        worker.send(std::string(reinterpret_cast<const char*>(&length), sizeof(length)));
        EXPECT_EQ(worker.exit_code(), 2);
    }
    {
        Worker worker;
        wire::DataRequest request;
        request.set_version(1);
        request.set_list(true);
        request.set_work_deadline_ns(std::chrono::duration_cast<std::chrono::nanoseconds>(
            (Clock::now() + 1s).time_since_epoch()).count());
        worker.frame(request.SerializeAsString());
        EXPECT_EQ(worker.exit_code(), 2);
    }
    {
        Worker worker;
        worker.send(std::string(2, '\0'));
        worker.disconnect();
        EXPECT_EQ(worker.exit_code(), 2);
    }
}

TEST(RealmWorkerTest, RejectsLateOrUnboundedWorkBeforeOpeningAConnection) {
    for (const auto interval : {-1s, 65s}) {
        Worker worker;
        auto request = request_for("mongodb://127.0.0.1:1/", "fixture", Clock::now() + interval);
        request.set_list(true);
        worker.frame(request.SerializeAsString());
        EXPECT_EQ(worker.exit_code(), 2);
    }
}

TEST(RealmWorkerTest, TlsHandshakeStallCannotExtendTheOriginalDeadline) {
    realm::network::TcpListener server("127.0.0.1", 0);
    Worker worker;
    const auto start = Clock::now();
    const auto uri = "mongodb://127.0.0.1:" + std::to_string(server.local_port()) +
                     "/?replicaSet=rs0&tls=true";
    auto request = request_for(uri, "fixture", start + 750ms);
    request.set_list(true);
    worker.frame(request.SerializeAsString());
    pollfd incoming{server.native_handle(), POLLIN, 0};
    ASSERT_EQ(::poll(&incoming, 1, 1000), 1);
    auto connection = server.accept();
    ASSERT_TRUE(connection);
    pollfd sent{connection->native_handle(), POLLIN, 0};
    ASSERT_EQ(::poll(&sent, 1, 1000), 1);
    unsigned char record{};
    ASSERT_EQ(::recv(sent.fd, &record, 1, MSG_DONTWAIT), 1);
    ASSERT_EQ(record, 0x16);
    const auto code = worker.exit_code();
    EXPECT_LT(Clock::now() - start, 1250ms);
    EXPECT_TRUE(code == 124 || code == 2 || (code == 0 && worker.reported_unavailable()))
        << code;
}

TEST(RealmWorkerTest, ParentChannelLossTerminatesBlockedDatabaseOperation) {
    realm::test_support::MongodProcess mongo{
        realm::test_support::MongodProcess::TestCommands::Enabled};
    const auto database = realm::test_support::MongodProcess::fresh_database();
    static_cast<void>(realm::game::common::MongoPlayerDataStore(mongo.uri(), database));
    static_cast<void>(mongo.eval("admin", R"js(
const r = db.runCommand({configureFailPoint:'failCommand', mode:'alwaysOn', data:{
  failCommands:['findAndModify'], blockConnection:true, blockTimeMS:5000
}}); if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    for (const int attempt : {1, 2}) {
        SCOPED_TRACE(attempt);
        Worker worker;
        auto request = request_for(mongo.uri(), database, Clock::now() + 10s);
        request.mutable_create()->set_name("ParentLost");
        request.mutable_create()->set_max_characters(3);
        worker.frame(request.SerializeAsString());
        static_cast<void>(mongo.eval("admin",
            "const r = db.runCommand({waitForFailPoint:'failCommand', timesEntered:" +
            std::to_string(attempt) + ", maxTimeMS:3000});"
            "if (!r.ok) throw new Error(JSON.stringify(r));"));
        const auto start = Clock::now();
        if (attempt == 2) worker.send("incomplete second frame");
        worker.disconnect();
        EXPECT_EQ(worker.exit_code(), 124);
        EXPECT_LT(Clock::now() - start, 1s);
    }
}
}
