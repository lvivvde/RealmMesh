#pragma once

#include "realmmesh/game/common/account_store.hpp"
#include "realmmesh/game/common/scene_store.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace realm::game::common {

struct AccountProvisioning final {
    std::uint64_t account_id{0};
    std::string account_name;
    std::string credential;
    bool banned{false};
    bool whitelisted{false};
};

struct CharacterRecord final {
    std::uint64_t character_id{0};
    std::uint64_t account_id{0};
    std::uint32_t realm_id{0};
    std::string name;
    std::uint64_t revision{1};
};

struct AccountLoginFacts final {
    std::uint64_t account_id{0};
};

class PlayerDataError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class PlayerDataReader {
public:
    virtual ~PlayerDataReader() = default;

    [[nodiscard]] virtual std::optional<AccountLoginFacts> login_facts(
        std::uint64_t account_id) const = 0;
};

struct RealmCharacter final {
    std::uint64_t character_id{0};
    std::string name;
    std::uint64_t exp{0};
    std::uint64_t last_training_seq{0};
    std::uint64_t training_tokens{0};
    std::uint32_t expedition_letter_stage{0};
    bool training_token_equipped{false};
    bool star_chart_rubbing_equipped{false};
    std::uint64_t supply_packs{0};
};

/// Realm 经验榜的公开条目。同经验共享名次，下一名按已占席位计算。
struct ExperienceRanking final {
    std::size_t rank;
    std::uint64_t character_id;
    std::string name;
    std::uint64_t exp;
    bool training_token_equipped{false};
    bool star_chart_rubbing_equipped{false};
};

struct CharacterRoster final {
    std::vector<RealmCharacter> characters;
    std::uint64_t last_selected_character_id{0};
};

enum class CreateCharacterOutcome : std::uint8_t {
    Created,
    NameTaken,
    LimitReached,
};

struct CreateCharacterResult final {
    CreateCharacterOutcome outcome{CreateCharacterOutcome::Created};
    RealmCharacter character;
};

/// 仅当已确认序号仍为 seq - 1 时写入新经验与 seq，并给该角色一枚训练徽记。
struct TrainingWrite final {
    std::uint64_t account_id{0};
    std::uint32_t realm_id{0};
    std::uint64_t character_id{0};
    std::uint64_t seq{0};
    std::uint64_t exp{0};
};

struct TrainingWriteResult final {
    bool committed{false};
    RealmCharacter character;
};

class RealmCharacterStore {
public:
    virtual ~RealmCharacterStore() = default;

    [[nodiscard]] virtual CharacterRoster list_characters(
        std::uint64_t account_id, std::uint32_t realm_id) const = 0;
    [[nodiscard]] virtual CreateCharacterResult create_character(
        std::uint64_t account_id,
        std::uint32_t realm_id,
        std::string_view name,
        std::size_t max_characters) = 0;
    [[nodiscard]] virtual std::optional<RealmCharacter> choose_character(
        std::uint64_t account_id,
        std::uint32_t realm_id,
        std::uint64_t character_id) = 0;
    /// 角色送信：领取仅允许 0→1，交付仅允许 1→2。重复或越序请求返回已有状态。
    [[nodiscard]] virtual std::optional<RealmCharacter> update_expedition_letter(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool deliver) = 0;
    /// 佩戴至少需要一枚徽记，摘下不消耗徽记。条件不满足或重发时返回
    /// 当前角色；角色不属于该账号与 Realm 时返回 nullopt。
    [[nodiscard]] virtual std::optional<RealmCharacter> set_training_token_equipped(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool equipped) = 0;
    /// 拓片须完成送信才可佩戴。佩戴任一饰品会在同一次写入中替换当前饰品。
    [[nodiscard]] virtual std::optional<RealmCharacter> set_star_chart_rubbing_equipped(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool equipped) = 0;
    /// 每个补给包消耗两枚未佩戴的徽记。目标数量须等于已有数量加一。
    /// 重试、越序或余额不足返回当前状态；角色归属不匹配返回 nullopt。
    [[nodiscard]] virtual std::optional<RealmCharacter> redeem_camp_supply(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        std::uint64_t target_count) = 0;
    [[nodiscard]] virtual std::optional<TrainingWriteResult> record_training(
        const TrainingWrite& write) = 0;
};

enum class CredentialHashCost : std::uint8_t {
    Interactive,
    Minimum,
};

struct MongoPlayerDataOptions final {
    std::chrono::milliseconds server_selection_timeout{2'000};
    std::chrono::milliseconds socket_timeout{2'000};
    /// majority + journal 写关注的等待上限（wtimeout，ADR-0011），同时作为
    /// 事务 maxCommitTimeMS（单次服务端提交上限）。与套接字
    /// 超时分开配置；超时即按数据源不可用失败，已落主节点的写不回滚。
    /// 不得长于 socket_timeout,否则构造时拒绝。
    std::chrono::milliseconds write_concern_timeout{2'000};
    /// 事务执行/重试预算；使用 steady_clock，在数据库操作之间检查。
    /// 到期不再发起操作或重试；已发出的同步驱动调用及 abort 清理仍受
    /// server_selection_timeout/socket_timeout 约束，不能被此预算中途取消。
    /// 不确定提交按数据源不可用/SceneWriteUncertain 返回，不能视为回滚。
    std::chrono::milliseconds transaction_timeout{5'000};
    /// 连接池耗尽时等待可用客户端的上限；超时按数据源不可用失败。
    /// 独立于取得连接后才开始的 transaction_timeout，不创建后台任务。
    std::chrono::milliseconds pool_wait_timeout{2'000};
    std::optional<std::filesystem::path> bootstrap_accounts_file;
    CredentialHashCost credential_hash_cost{CredentialHashCost::Interactive};
};

struct PlayerDataConfig final {
    std::string uri;
    std::string database;
    MongoPlayerDataOptions options;
};

class MongoPlayerDataStore final : public AccountStore,
                                   public PlayerDataReader,
                                   public RealmCharacterStore,
                                   public RealmSceneStore,
                                   public SceneShardStore {
public:
    MongoPlayerDataStore(
        std::string uri,
        std::string database,
        MongoPlayerDataOptions options = {});
    MongoPlayerDataStore(
        PlayerDataConfig config,
        std::chrono::steady_clock::time_point realm_work_deadline);
    ~MongoPlayerDataStore();

    MongoPlayerDataStore(const MongoPlayerDataStore&) = delete;
    MongoPlayerDataStore& operator=(const MongoPlayerDataStore&) = delete;

    [[nodiscard]] std::optional<AccountRecord> authenticate(
        std::string_view account,
        std::string_view credential) const override;
    [[nodiscard]] std::optional<AccountLoginFacts> login_facts(
        std::uint64_t account_id) const override;
    [[nodiscard]] CharacterRoster list_characters(
        std::uint64_t account_id, std::uint32_t realm_id) const override;
    /// 最多返回本 Realm 的前 20 个角色；同分时按角色名稳定排列。
    [[nodiscard]] std::vector<ExperienceRanking> experience_leaderboard(
        std::uint32_t realm_id) const;
    [[nodiscard]] CreateCharacterResult create_character(
        std::uint64_t account_id,
        std::uint32_t realm_id,
        std::string_view name,
        std::size_t max_characters) override;
    [[nodiscard]] std::optional<RealmCharacter> choose_character(
        std::uint64_t account_id,
        std::uint32_t realm_id,
        std::uint64_t character_id) override;
    [[nodiscard]] std::optional<RealmCharacter> realm_character(
        std::uint64_t account_id,
        std::uint32_t realm_id,
        std::uint64_t character_id) const;
    [[nodiscard]] std::optional<RealmCharacter> update_expedition_letter(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool deliver) override;
    [[nodiscard]] std::optional<RealmCharacter> set_training_token_equipped(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool equipped) override;
    [[nodiscard]] std::optional<RealmCharacter> set_star_chart_rubbing_equipped(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        bool equipped) override;
    [[nodiscard]] std::optional<RealmCharacter> redeem_camp_supply(
        std::uint64_t account_id, std::uint32_t realm_id, std::uint64_t character_id,
        std::uint64_t target_count) override;
    [[nodiscard]] std::optional<TrainingWriteResult> record_training(
        const TrainingWrite& write) override;

    [[nodiscard]] std::optional<SceneStateRecord> initialize_scene(
        const SceneCharacterKey& character) override;
    [[nodiscard]] std::optional<SceneStateRecord> scene_state(
        const SceneCharacterKey& character) const override;
    [[nodiscard]] SceneWriteResult commit_scene(
        const SceneWrite& write) override;
    [[nodiscard]] bool revoke_scene(
        const SceneCharacterKey& character,
        std::uint64_t expected_epoch,
        const SceneOwner& expected_owner) override;
    [[nodiscard]] std::optional<SceneShardRecord> shard_state(
        std::uint32_t realm_id, std::uint64_t shard_id) const override;
    [[nodiscard]] std::optional<SceneInstanceState> scene_instance_state(
        const std::string& instance_id) const override;
    [[nodiscard]] bool compare_exchange_scene_instance(
        const std::optional<SceneInstanceState>& expected,
        const SceneInstanceState& desired) override;
    [[nodiscard]] bool compare_exchange_shard(
        const std::optional<SceneShardRecord>& expected,
        const SceneShardRecord& desired) override;

    void provision_account(const AccountProvisioning& account);
    void insert_account(const AccountProvisioning& account);
    void set_account_access(
        std::uint64_t account_id, bool banned, bool whitelisted);
    void provision_character(const CharacterRecord& character);
    void select_character(
        std::uint64_t account_id, std::uint64_t character_id);
    [[nodiscard]] bool bootstrap_from_lua(
        const std::filesystem::path& accounts_file);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}
