#include "queue_test_https.hpp"

#include "realmmesh/game/common/identity_token.hpp"
#include "realmmesh/game/common/queue_number_v2.hpp"
#include "realmmesh/network/http/http1_response_parser.hpp"

#include <nlohmann/json.hpp>
#include <openssl/err.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using namespace realm::game;
using namespace realm::network;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Ticket {
    std::uint64_t number{};
    std::string token;
};

struct Connection {
    std::string request;
    double latency_ms{};
    double completed_at{};
};

struct Progress {
    std::vector<double> latency_ms;
    std::uint64_t released{};
    bool failed{};
};

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void barrier(std::string_view state, std::string_view command) {
    std::cout << state << std::endl;
    std::string line;
    if (!std::getline(std::cin, line) || line != command) {
        throw std::runtime_error("queue replica controller disconnected");
    }
}

std::string jti(std::size_t index) {
    const auto suffix = std::to_string(index);
    return std::string(32 - suffix.size(), 'c') + suffix;
}

ByteBuffer exchange(std::uint16_t port, std::string_view request, bool pipelined) {
    ERR_clear_error();
    errno = 0;
    const auto response = queue::test_https::https_exchange(port, request, pipelined);
    if (!response) {
        const auto failure = errno;
        throw std::runtime_error(
            "missing HTTPS response, errno=" + std::to_string(failure) +
            ", tls_error=" + std::to_string(ERR_get_error()));
    }
    ByteBuffer input;
    input.append(std::as_bytes(std::span{*response}));
    return input;
}

Json read_body(Http1ResponseParser& parser, ByteBuffer& input, int status) {
    const auto parsed = parser.try_parse(input);
    if (!parsed.response || parsed.response->status != status) {
        throw std::runtime_error(
            "unexpected HTTP status " +
            std::to_string(parsed.response ? parsed.response->status : 0));
    }
    return Json::parse(parsed.response->body);
}

void poll_progress(std::stop_token stop, std::uint16_t port, Progress& progress) {
    try {
        do {
            const auto start = Clock::now();
            auto input = exchange(
                port, "GET /v1/queue/progress HTTP/1.1\r\nHost: localhost\r\n"
                      "Connection: close\r\n\r\n", false);
            Http1ResponseParser parser;
            const auto body = read_body(parser, input, 200);
            const auto released = body.at("released_number").get<std::uint64_t>();
            if (!input.empty() || released < progress.released) {
                throw std::runtime_error("progress regressed");
            }
            progress.released = released;
            progress.latency_ms.push_back(elapsed(start) * 1000);
        } while (!stop.stop_requested());
    } catch (...) {
        progress.failed = true;
    }
}

void issue(std::uint16_t port, const std::string& request, std::span<Ticket> tickets) {
    auto input = exchange(port, request, tickets.size() > 1);
    Http1ResponseParser parser;
    for (auto& ticket : tickets) {
        const auto body = read_body(parser, input, 202);
        ticket.number = body.at("number").get<std::uint64_t>();
        ticket.token = body.at("queue_number_token").get<std::string>();
    }
    if (!input.empty()) throw std::runtime_error("extra pipeline response");
}

Json latencies(std::vector<double> values) {
    if (values.empty()) throw std::runtime_error("no latency samples");
    std::sort(values.begin(), values.end());
    return {
        {"count", values.size()},
        {"p50_ms", values[(values.size() - 1) / 2]},
        {"p95_ms", values[(values.size() * 95 - 1) / 100]},
        {"p99_ms", values[(values.size() * 99 - 1) / 100]},
        {"max_ms", values.back()},
    };
}

Json verify(
    const std::vector<Ticket>& tickets,
    const std::vector<std::string>& identities,
    std::size_t depth,
    std::chrono::system_clock::time_point expiry) {
    const auto seed = common::seed_from_environment("REALMMESH_QUEUE_NUMBER_KEY_SEED");
    const common::QueueNumberV2Codec codec(
        {"queue-number-v2", seed},
        {{"queue-number-v2", common::ed25519_public_key_from_seed(seed)}}, 1h);
    const auto now = std::chrono::system_clock::now();
    const auto count = tickets.size();
    std::vector<std::size_t> index(count, count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& ticket = tickets[i];
        const auto claims = codec.validate(ticket.token, jti(i), expiry, now);
        if (!claims || claims->number != ticket.number || ticket.number == 0 ||
            ticket.number > count || index[ticket.number - 1] != count ||
            (i % depth != 0 && ticket.number <= tickets[i - 1].number)) {
            throw std::runtime_error("invalid, duplicate, missing or out-of-order ticket");
        }
        index[ticket.number - 1] = i;
    }
    Json samples = Json::array();
    const auto size = std::min<std::size_t>(count, 13);
    for (std::size_t i = 0; i < size; ++i) {
        const auto at = index[size == 1 ? 0 : (count - 1) * i / (size - 1)];
        samples.push_back({{"identity", identities[at]},
                           {"number", tickets[at].number},
                           {"token", tickets[at].token}});
    }
    return samples;
}

void run(const Json& options) {
    const auto port = options.at("port").get<std::uint16_t>();
    const auto clients = options.at("connections").get<std::size_t>();
    const auto depth = options.at("depth").get<std::size_t>();
    const auto pipeline = options.at("pipeline").get<std::size_t>();
    if (!port || !clients || clients > 256 || !depth || depth > 1000000 / clients ||
        !pipeline || pipeline > 16 || depth % pipeline != 0) {
        throw std::invalid_argument("invalid queue replica workload");
    }
    const auto count = clients * depth;
    const auto now = std::chrono::system_clock::now();
    const auto expiry = now + 30min;
    const common::IdentityTokenCodec signer(
        common::seed_from_environment("REALMMESH_IDENTITY_KEY_SEED"), "login-verify-v1");
    std::vector<std::string> identities(count + 4);
    std::vector<Connection> connections(count / pipeline);
    for (std::size_t i = 0; i < identities.size(); ++i) {
        identities[i] = signer.issue({"realmmesh/login-verify", 42, jti(i), now, expiry});
        if (i >= count) continue;
        auto& request = connections[i / pipeline].request;
        request += "POST /v1/queue/tickets HTTP/1.1\r\nHost: localhost\r\n"
                   "Authorization: Bearer " + identities[i] + "\r\nContent-Length: 0\r\n";
        if ((i + 1) % pipeline == 0) request += "Connection: close\r\n";
        request += "\r\n";
    }

    std::vector<Ticket> tickets(count);
    std::atomic_bool failed{};
    std::atomic_size_t completed{};
    std::vector<std::jthread> workers;
    Progress progress;
    barrier("ready", "start");
    const auto cpu = std::clock();
    const auto start = Clock::now();
    std::jthread reader([&](std::stop_token stop) { poll_progress(stop, port, progress); });
    for (std::size_t i = 0; i < clients; ++i) {
        workers.emplace_back([&, i] {
            for (std::size_t j = i * depth; j < (i + 1) * depth && !failed; j += pipeline) {
                auto& connection = connections[j / pipeline];
                try {
                    const auto before = Clock::now();
                    issue(port, connection.request, std::span{tickets}.subspan(j, pipeline));
                    connection.latency_ms = elapsed(before) * 1000;
                    connection.completed_at = elapsed(start);
                    completed += pipeline;
                } catch (const std::exception& error) {
                    if (!failed.exchange(true)) {
                        std::cerr << "HTTPS issuance failed at request " << j << " ("
                                  << error.what() << "), confirmed=" << completed.load()
                                  << ", elapsed_s=" << elapsed(start) << "\n";
                    }
                }
            }
        });
    }
    workers.clear();
    const auto seconds = elapsed(start);
    const double cpu_seconds = static_cast<double>(std::clock() - cpu) / CLOCKS_PER_SEC;
    reader.request_stop();
    reader.join();
    barrier("finished", "report");
    if (failed || completed != count || progress.failed || progress.released > count ||
        (seconds >= 4.0 && !progress.released)) {
        throw std::runtime_error("incomplete issuance or concurrent progress failure");
    }

    auto samples = verify(tickets, identities, depth, expiry);
    std::vector<double> delays;
    std::vector<std::size_t> windows(static_cast<std::size_t>(seconds / 10) + 1);
    for (const auto& connection : connections) {
        delays.push_back(connection.latency_ms);
        windows[static_cast<std::size_t>(connection.completed_at / 10)] += pipeline;
    }
    Json result{
        {"seconds", seconds},
        {"verified", count},
        {"confirmed_per_second", count / seconds},
        {"client_cpu_seconds", cpu_seconds},
        {"confirmed_by_10s", windows},
        {"connection", latencies(std::move(delays))},
        {"progress", latencies(std::move(progress.latency_ms))},
        {"released", progress.released},
        {"checks", {{"samples", std::move(samples)},
                    {"fresh", std::vector<std::string>(identities.begin() + count, identities.end())}}},
    };
    std::cout << result.dump() << std::endl;
}

}

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    try {
        std::string line;
        if (!std::getline(std::cin, line)) return 1;
        run(Json::parse(line));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
