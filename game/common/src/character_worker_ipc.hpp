#pragma once

#include <chrono>
#include <string>
#include <thread>

namespace realm::game::common::character_worker {

using Deadline = std::chrono::steady_clock::time_point;

[[noreturn]] void unavailable();
[[nodiscard]] std::string exchange(std::string request, Deadline deadline);
[[nodiscard]] std::string receive_request();
[[nodiscard]] std::jthread monitor_parent(Deadline deadline);
[[noreturn]] void send_reply(std::string reply, Deadline deadline);

}
