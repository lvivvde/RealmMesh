#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace realm::network {

struct Http1Response final {
    int status{200};
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    [[nodiscard]] const std::string* header(std::string_view name) const;
};

[[nodiscard]] std::string serialize_http1_response(
    const Http1Response& response,
    bool keep_alive);

}
