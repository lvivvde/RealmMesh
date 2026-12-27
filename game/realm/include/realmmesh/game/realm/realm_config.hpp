#pragma once

#include "realmmesh/game/common/player_data_config.hpp"
#include "realmmesh/game/common/scene_store.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace realm::game::realm {

struct RealmConfig {
    struct SceneTarget {
        std::uint64_t shard_id{2};
        std::string host{"127.0.0.1"};
        std::uint16_t port{7201};
        std::string instance_id{"scene-dev-02"};
        std::string server_identity{"scene-dev-02.scene.service"};
        std::int32_t entry_x{0};
        std::int32_t entry_y{0};
    };
    struct SceneClient {
        bool enabled{false};
        /// 动态分片承载 CAS 与排空；只使用已发现且认证就绪的实例。
        bool dynamic{false};
        std::string host{"127.0.0.1"};
        std::uint16_t port{7200};
        std::string instance_id{"scene-dev-01"};
        std::string server_identity{"scene-dev-01.scene.service"};
        std::string ca_file;
        std::string certificate_file;
        std::string private_key_file;
        std::vector<SceneTarget> targets;
    } scene;
    bool expedition_letter_enabled{true};
    common::SceneLocation expedition_letter_guide{1, 1, 1};
    common::SceneLocation expedition_letter_keeper{2, 1, 2};
    bool camp_supply_enabled{true};
    common::SceneLocation camp_supply_trainer{1, 4, 2};
    struct ChatTarget {
        std::string instance_id{"chat-dev-01"};
        std::string server_identity{"chat-dev-01.chat.service"};
        std::string host{"127.0.0.1"};
        std::uint16_t port{7300};
        // 0 = Realm Channel，1/2 = 对应 Scene Channel。每频道仅一个承载。
        std::vector<std::uint64_t> channels{0, 1, 2};
    };
    struct ChatClient {
        bool enabled{false};
        std::string realm_instance_id{"realm-dev-01"};
        bool discovery_enabled{false};
        std::string discovery_endpoint, discovery_prefix;
        std::string ca_file, certificate_file, private_key_file;
        std::vector<ChatTarget> targets;
    } chat;
    struct Friends {
        bool enabled{false};
        std::string ca_file, certificate_file, private_key_file;
        std::map<std::string, std::string> server_identities;
    } friends;
    std::filesystem::path training_rule_file;
    std::size_t data_workers{4};
    std::chrono::milliseconds data_request_timeout{6000};
    std::chrono::milliseconds data_cleanup_reserve{1000};
    std::size_t data_capacity{256};
    std::size_t max_pending_per_session{16};
    std::chrono::seconds retry_after{1};
    std::size_t max_events_per_frame{4'096};
    common::PlayerDataConfig player_data;
};

}
