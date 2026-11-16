// #186 能力探针；只连接 runner 创建的隔离副本集，不进入产品构建。
#include <mongoc/mongoc.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

using Clock = std::chrono::steady_clock;
long elapsed(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
struct Document {
    bson_t* value;
    explicit Document(const std::string& json) : value(bson_new_from_json(
        reinterpret_cast<const uint8_t*>(json.data()), json.size(), nullptr)) {
        if (!value) throw std::runtime_error("invalid probe BSON");
    }
    ~Document() { bson_destroy(value); }
};
bool command(mongoc_client_t* client, const char* database, const std::string& json,
             const bson_t* options = nullptr) {
    Document document(json);
    bson_error_t error{};
    bson_t reply;
    const bool ok = mongoc_client_command_with_opts(
        client, database, document.value, nullptr, options, &reply, &error);
    bson_destroy(&reply);
    return ok;
}
void require(bool ok) { if (!ok) throw std::runtime_error("probe setup failed"); }
void fault(mongoc_client_t* admin, const std::string& operation, int duration) {
    require(command(admin, "admin",
        "{\"configureFailPoint\":\"failCommand\",\"mode\":\"alwaysOn\",\"data\":{"
        "\"appName\":\"deadline-probe\",\"failCommands\":[\"" + operation +
        "\"],\"blockConnection\":true,\"blockTimeMS\":" + std::to_string(duration) + "}}"));
}
int main(int argc, char** argv) {
    try {
        if (argc != 3) return 64;
        const int port = std::stoi(argv[1]);
        if (port <= 0 || port > 65535) return 64;
        const std::string mode = argv[2];
        mongoc_init();
        const std::string address = "mongodb://127.0.0.1:" + std::to_string(port) +
            "/?replicaSet=rs0&serverSelectionTimeoutMS=1000&connectTimeoutMS=1000&socketTimeoutMS=2000";
        auto* admin = mongoc_client_new(address.c_str());
        auto* client = mongoc_client_new((address + "&appName=deadline-probe").c_str());
        require(admin && client);
        require(command(client, "admin", "{\"ping\":1}"));
        require(command(client, "deadline_probe", "{\"create\":\"items\"}"));
        long operation_ms = 0;
        bool operation_ok = false;
        if (mode == "sequence" || mode == "isolated") {
            fault(admin, "find", mode == "sequence" ? 150 : 1500);
            const auto start = Clock::now();
            std::cout << "READY" << std::endl;
            operation_ok = true;
            for (int i = 0; i < (mode == "sequence" ? 3 : 1); ++i)
                operation_ok &= command(client, "deadline_probe", "{\"find\":\"items\",\"filter\":{}}");
            operation_ms = elapsed(start);
        } else if (mode == "abort" || mode == "destroy" || mode == "commit") {
            bson_error_t error{};
            auto* session = mongoc_client_start_session(client, nullptr, &error);
            require(session != nullptr);
            auto* options = mongoc_transaction_opts_new();
            auto* wc = mongoc_write_concern_new();
            mongoc_write_concern_set_wmajority(wc, 1000);
            mongoc_write_concern_set_journal(wc, true);
            mongoc_transaction_opts_set_write_concern(options, wc);
            require(mongoc_client_session_start_transaction(session, options, &error));
            bson_t session_options = BSON_INITIALIZER;
            require(mongoc_client_session_append(session, &session_options, &error));
            require(command(client, "deadline_probe",
                "{\"insert\":\"items\",\"documents\":[{\"_id\":1}]}", &session_options));
            fault(admin, mode == "commit" ? "commitTransaction" : "abortTransaction", 1500);
            // 公开 C API；不访问 C++ impl 或驱动私有状态。
            mongoc_client_set_sockettimeoutms(client, 100);
            const auto start = Clock::now();
            if (mode == "destroy") {
                mongoc_client_session_destroy(session);
                session = nullptr;
                operation_ok = true; // 仅表示析构返回，不是远端 abort 已确认。
            } else if (mode == "abort") {
                operation_ok = mongoc_client_session_abort_transaction(session, &error);
            } else {
                bson_t reply;
                operation_ok = mongoc_client_session_commit_transaction(session, &reply, &error);
                bson_destroy(&reply);
            }
            operation_ms = elapsed(start);
            if (session) mongoc_client_session_destroy(session);
            bson_destroy(&session_options);
            mongoc_transaction_opts_destroy(options);
            mongoc_write_concern_destroy(wc);
        } else return 64;
        require(command(admin, "admin", "{\"configureFailPoint\":\"failCommand\",\"mode\":\"off\"}"));
        mongoc_client_set_sockettimeoutms(client, 2000);
        const bool recovery = command(client, "admin", "{\"ping\":1}");
        const auto start = Clock::now();
        mongoc_client_destroy(client);
        const auto destroy_ms = elapsed(start);
        mongoc_client_destroy(admin);
        mongoc_cleanup();
        std::cout << "{\"mode\":\"" << mode << "\",\"operation_ms\":" << operation_ms
                  << ",\"operation_ok\":" << (operation_ok ? "true" : "false")
                  << ",\"ping_recovery\":" << (recovery ? "true" : "false")
                  << ",\"client_destroy_ms\":" << destroy_ms << "}" << std::endl;
        return recovery ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
