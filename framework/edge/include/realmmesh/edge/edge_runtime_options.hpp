#pragma once

#include <chrono>
#include <cstddef>

namespace realm::edge {

struct EdgeRuntimeOptions {
    std::size_t inbound_capacity{65'536};
    std::size_t outbound_capacity{65'536};
    std::size_t max_commands_per_cycle{4'096};
    std::chrono::milliseconds io_poll_interval{2};
};

}
