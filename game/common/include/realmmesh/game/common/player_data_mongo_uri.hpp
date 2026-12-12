#pragma once

#include <string>

namespace realm::game::common {
struct MongoPlayerDataOptions;
[[nodiscard]] std::string player_data_mongo_uri(
    std::string uri, const MongoPlayerDataOptions& options);
}
