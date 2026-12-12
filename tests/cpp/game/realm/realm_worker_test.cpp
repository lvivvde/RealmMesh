#include "realmmesh/player_data_internal/v1/player_data_internal.pb.h"
#include "realmmesh/test_support/mongod_process.hpp"

#include <gtest/gtest.h>
#include <arpa/inet.h>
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
        realmmesh::protocol::player_data_internal::v1::CreateRequest request;
        request.set_version(2);
        request.set_lifetime_ms(1000);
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

TEST(RealmWorkerTest, RejectsIncompleteRequestBeforeOpeningDatabase) {
    Worker worker;
    realmmesh::protocol::player_data_internal::v1::CreateRequest request;
    request.set_version(1);
    request.set_lifetime_ms(1000);
    worker.frame(request.SerializeAsString());
    EXPECT_EQ(worker.exit_code(), 2);
}

TEST(RealmWorkerTest, ParentChannelLossTerminatesBlockedDatabaseOperation) {
    realm::test_support::MongodProcess mongo{
        realm::test_support::MongodProcess::TestCommands::Enabled};
    const auto database = realm::test_support::MongodProcess::fresh_database();
    static_cast<void>(mongo.eval("admin", R"js(
const r = db.runCommand({configureFailPoint:'failCommand', mode:'alwaysOn', data:{
  failCommands:['findAndModify'], blockConnection:true, blockTimeMS:5000
}}); if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    Worker worker;
    realmmesh::protocol::player_data_internal::v1::CreateRequest request;
    request.set_version(1);
    request.set_uri(mongo.uri());
    request.set_database(database);
    request.set_server_selection_ms(2000);
    request.set_socket_ms(10000);
    request.set_write_concern_ms(2000);
    request.set_transaction_ms(5000);
    request.set_pool_wait_ms(2000);
    request.set_lifetime_ms(10000);
    request.set_account_id(42);
    request.set_realm_id(1);
    request.set_name("ParentLost");
    request.set_max_characters(3);
    worker.frame(request.SerializeAsString());
    static_cast<void>(mongo.eval("admin", R"js(
const r = db.runCommand({waitForFailPoint:'failCommand', timesEntered:1, maxTimeMS:3000});
if (!r.ok) throw new Error(JSON.stringify(r));
)js"));
    const auto start = Clock::now();
    worker.disconnect();
    EXPECT_EQ(worker.exit_code(), 124);
    EXPECT_LT(Clock::now() - start, 1s);
}
}
