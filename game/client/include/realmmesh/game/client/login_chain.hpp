#pragma once

#include "realmmesh/game/client/adaptive_poller.hpp"
#include "realmmesh/game/client/login_stage.hpp"
#include "realmmesh/network/client/preferred_transport_connector.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace realm::game::client {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

enum class PortFailureCategory { Protocol, Transport, Timeout };

enum class PortRecovery { Retry, Restart, Fail };

struct PortStatus final {
    bool ok{false};
    ChainFailure failure{ChainFailure::None};
    bool credential_expired{false};
    PortFailureCategory category{PortFailureCategory::Protocol};
    PortRecovery recovery{PortRecovery::Retry};
    std::chrono::seconds retry_after{0};
    std::string detail;

    [[nodiscard]] static PortStatus success();
    [[nodiscard]] static PortStatus error(
        ChainFailure failure,
        std::string detail = {},
        bool credential_expired = false,
        PortFailureCategory category = PortFailureCategory::Protocol,
        PortRecovery recovery = PortRecovery::Retry,
        std::chrono::seconds retry_after = std::chrono::seconds{0});
};

template <typename T>
struct PortValue final {
    PortStatus status;
    T value{};
};

struct VerifyResult final {
    std::string identity_token;
};

struct TicketResult final {
    std::string queue_number_token;
    std::uint64_t number{0};
};

struct ProgressResult final {
    std::uint64_t released_number{0};
    double admit_rate{0};
};

struct TicketMeResult final {
    std::uint64_t position{0};
    std::string admission_grant;
    std::chrono::seconds admission_grant_ttl{0};
};

struct HandoffResult final {
    std::string enter_realm_ticket;
    std::vector<network::client::EndpointCandidate> realm_endpoints;
};

class GatewaySession {
public:
    GatewaySession() = default;
    virtual ~GatewaySession() = default;
    GatewaySession(const GatewaySession&) = delete;
    GatewaySession& operator=(const GatewaySession&) = delete;
};

enum class RealmCallStatus { Ok, Rejected, Displaced, Disconnected, Malformed };

template <typename T>
struct RealmReply final {
    RealmCallStatus status{RealmCallStatus::Disconnected};
    int error_code{0};
    std::chrono::seconds retry_after{0};
    T value{};

    [[nodiscard]] bool ok() const noexcept {
        return status == RealmCallStatus::Ok;
    }
};

struct RealmCharacterView final {
    std::uint64_t character_id{0};
    std::string name;
    std::uint64_t exp{0};
    std::uint32_t level{0};
    std::uint64_t training_tokens{0};
    std::uint32_t expedition_letter_stage{0};
    bool training_token_equipped{false};
    bool star_chart_rubbing_equipped{false};
    std::uint64_t supply_packs{0};
};

struct RealmRoster final {
    std::vector<RealmCharacterView> characters;
    std::uint64_t last_selected_character_id{0};
};

struct RealmSelection final {
    RealmCharacterView character;
    std::uint64_t training_seq{0};
};

struct RealmTraining final {
    std::uint64_t character_id{0};
    std::uint64_t exp{0};
    std::uint32_t level{0};
    std::uint64_t seq{0};
    bool replayed{false};
    std::uint64_t training_tokens{0};
};

class SceneSession;
class ChatSession;
class PartySession;
class FriendSession;

class RealmSession {
public:
    RealmSession() = default;
    virtual ~RealmSession() = default;
    RealmSession(const RealmSession&) = delete;
    RealmSession& operator=(const RealmSession&) = delete;

    [[nodiscard]] virtual bool heartbeat(TimePoint deadline) = 0;
    virtual void close() noexcept = 0;
    [[nodiscard]] virtual SceneSession* scene() noexcept { return nullptr; }
    [[nodiscard]] virtual ChatSession* chat() noexcept { return nullptr; }
    [[nodiscard]] virtual PartySession* party() noexcept { return nullptr; }
    [[nodiscard]] virtual FriendSession* friends() noexcept { return nullptr; }

    [[nodiscard]] virtual RealmReply<RealmRoster> list_characters(
        TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<RealmCharacterView> create_character(
        std::string_view name, TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<RealmSelection> select_character(
        std::uint64_t character_id, TimePoint deadline) = 0;
    [[nodiscard]] virtual RealmReply<RealmTraining> train(
        std::uint64_t seq, TimePoint deadline) = 0;
    /// 当前角色在对应 NPC 处领取或交付营地书信，回包为已确认的角色摘要。
    [[nodiscard]] virtual RealmReply<RealmCharacterView> expedition_letter(
        bool deliver, TimePoint deadline) = 0;
    /// 在营地按目标补给包数量兑换。同一次操作重试时使用相同目标。
    [[nodiscard]] virtual RealmReply<RealmCharacterView> redeem_camp_supply(
        std::uint64_t target_count, TimePoint deadline) = 0;
    /// 按目标状态佩戴或卸下当前角色的训练徽记，返回 Realm 确认的角色摘要。
    [[nodiscard]] virtual RealmReply<RealmCharacterView> set_training_token_equipped(
        bool equipped, TimePoint deadline) = 0;
    /// 佩戴或摘下任务奖励星图拓片，共用训练徽记的饰品槽。
    [[nodiscard]] virtual RealmReply<RealmCharacterView> set_star_chart_rubbing_equipped(
        bool equipped, TimePoint deadline) = 0;
};

class LoginChainTransport {
public:
    virtual ~LoginChainTransport() = default;

    virtual PortValue<VerifyResult> verify(
        std::string_view account,
        std::string_view credential,
        TimePoint deadline) = 0;
    virtual PortValue<TicketResult> take_ticket(
        std::string_view identity_token,
        TimePoint deadline) = 0;
    virtual PortValue<ProgressResult> poll_progress(TimePoint deadline) = 0;
    virtual PortValue<TicketMeResult> ticket_me(
        std::string_view queue_number_token,
        TimePoint deadline) = 0;

    virtual PortValue<std::unique_ptr<GatewaySession>> connect_gateway(
        std::span<const network::client::EndpointCandidate> candidates,
        TimePoint deadline) = 0;
    virtual PortStatus attach(
        GatewaySession& session,
        std::string_view identity_token,
        std::string_view admission_grant,
        TimePoint deadline) = 0;
    virtual PortValue<HandoffResult> await_handoff(
        GatewaySession& session,
        TimePoint deadline) = 0;

    virtual PortValue<std::unique_ptr<RealmSession>> connect_realm(
        std::span<const network::client::EndpointCandidate> candidates,
        TimePoint deadline) = 0;
    virtual PortStatus enter_realm(
        RealmSession& session,
        std::string_view enter_realm_ticket,
        TimePoint deadline) = 0;
};

struct LoginChainConfig final {
    PollTierConfig poll;
    std::vector<network::client::EndpointCandidate> gateway_endpoints;
    std::chrono::milliseconds gateway_retry_delay{200};
    std::chrono::milliseconds realm_retry_delay{200};
    std::chrono::seconds enter_realm_ttl{60};
    std::chrono::milliseconds pressure_poll_interval{10};
    void (*on_queue_position)(std::uint64_t){nullptr};
};

enum class LoginTarget { Verify, Tickets, Poll, Gateway, GatewaySoak, Full };
enum class PollingProfile { ClientRealistic, Pressure };

class LoginRun final {
public:
    [[nodiscard]] static LoginRun verify(
        std::string account, std::string credential, TimePoint deadline);
    [[nodiscard]] static LoginRun tickets(
        std::string account, std::string credential, TimePoint deadline);
    [[nodiscard]] static LoginRun poll(
        std::string account,
        std::string credential,
        TimePoint deadline,
        PollingProfile profile);
    [[nodiscard]] static LoginRun gateway(
        std::string account,
        std::string credential,
        TimePoint deadline,
        PollingProfile profile);
    [[nodiscard]] static std::optional<LoginRun> gateway_soak(
        std::string account,
        std::string credential,
        TimePoint deadline,
        PollingProfile profile,
        TimePoint hold_until);
    [[nodiscard]] static LoginRun full(
        std::string account, std::string credential, TimePoint deadline);
    [[nodiscard]] static LoginRun full_for_loadgen(
        std::string account,
        std::string credential,
        TimePoint deadline,
        PollingProfile profile);

    LoginRun(LoginRun&&) noexcept = default;
    LoginRun& operator=(LoginRun&&) noexcept = default;
    LoginRun(const LoginRun&) = delete;
    LoginRun& operator=(const LoginRun&) = delete;

    [[nodiscard]] LoginTarget target() const noexcept { return target_; }
    [[nodiscard]] PollingProfile polling_profile() const noexcept {
        return polling_profile_;
    }
    [[nodiscard]] std::string_view account() const noexcept { return account_; }
    [[nodiscard]] std::string_view credential() const noexcept {
        return credential_;
    }
    [[nodiscard]] TimePoint deadline() const noexcept { return deadline_; }
    [[nodiscard]] TimePoint hold_until() const noexcept { return hold_until_; }

private:
    LoginRun(LoginTarget target,
             std::string account,
             std::string credential,
             TimePoint deadline,
             PollingProfile profile,
             TimePoint hold_until = {});

    LoginTarget target_;
    std::string account_;
    std::string credential_;
    TimePoint deadline_;
    PollingProfile polling_profile_;
    TimePoint hold_until_{};
};

struct VerifySuccess final {
    std::string identity_token;
};
struct TicketsSuccess final {
    std::string identity_token;
    std::string queue_number_token;
    std::uint64_t number{0};
};
struct PollSuccess final {
    std::string admission_grant;
    std::uint64_t number{0};
    std::optional<std::chrono::seconds> eta;
};
struct GatewaySuccess final {
    HandoffResult handoff;
    std::uint64_t number{0};
    std::optional<std::chrono::seconds> eta;
};
struct GatewaySoakSuccess final {
    HandoffResult handoff;
    std::uint64_t number{0};
    std::optional<std::chrono::seconds> eta;
    TimePoint held_until;
};
struct FullSuccess final {
    std::unique_ptr<RealmSession> session;
    std::uint64_t number{0};
    std::optional<std::chrono::seconds> eta;
};

using LoginSuccess = std::variant<VerifySuccess,
                                  TicketsSuccess,
                                  PollSuccess,
                                  GatewaySuccess,
                                  GatewaySoakSuccess,
                                  FullSuccess>;

struct LoginFailure final {
    LoginStage stage{LoginStage::Idle};
    ChainFailure reason{ChainFailure::None};
    std::string detail;
    std::uint64_t number{0};
    std::optional<std::chrono::seconds> eta;
};

class LoginResult final {
public:
    LoginResult(LoginResult&&) noexcept = default;
    LoginResult& operator=(LoginResult&&) noexcept = default;
    LoginResult(const LoginResult&) = delete;
    LoginResult& operator=(const LoginResult&) = delete;

    [[nodiscard]] bool succeeded() const noexcept {
        return std::holds_alternative<LoginSuccess>(value_);
    }
    [[nodiscard]] const LoginSuccess* success() const noexcept {
        return std::get_if<LoginSuccess>(&value_);
    }
    [[nodiscard]] LoginSuccess* success() noexcept {
        return std::get_if<LoginSuccess>(&value_);
    }
    [[nodiscard]] const LoginFailure* failure() const noexcept {
        return std::get_if<LoginFailure>(&value_);
    }

private:
    friend class LoginChain;
    explicit LoginResult(LoginSuccess success) : value_(std::move(success)) {}
    explicit LoginResult(LoginFailure failure) : value_(std::move(failure)) {}

    std::variant<LoginSuccess, LoginFailure> value_;
};

class LoginChain final {
public:
    explicit LoginChain(
        LoginChainTransport& transport,
        LoginChainConfig config = {});

    [[nodiscard]] LoginResult run(LoginRun request);

    [[nodiscard]] std::chrono::milliseconds last_poll_interval() const
        noexcept {
        return last_poll_interval_;
    }

private:
    struct ChainCredentials final {
        std::string identity_token;
        std::string queue_number_token;
        std::uint64_t number{0};
        std::string admission_grant;
        std::string enter_realm_ticket;
    };
    enum class Action { Advanced, RestartLogin, Failed };

    [[nodiscard]] Action poll_until_admitted(TimePoint deadline);
    [[nodiscard]] Action connect_gateway_and_handoff(
        TimePoint deadline,
        std::unique_ptr<GatewaySession>& session_out);
    [[nodiscard]] Action redeem_realm(
        TimePoint deadline,
        std::unique_ptr<RealmSession>& session_out);
    [[nodiscard]] Action take_ticket(TimePoint deadline);

    [[nodiscard]] bool within_admission_grant_window(TimePoint now) const;
    [[nodiscard]] LoginResult fail(LoginStage stage) const;
    void set_stage(LoginStage stage) noexcept { stage_ = stage; }
    void wait_for(std::chrono::milliseconds duration, TimePoint deadline);

    LoginChainTransport& transport_;
    LoginChainConfig config_;
    AdaptivePoller poller_;
    ChainCredentials credentials_;
    LoginStage stage_{LoginStage::Idle};
    ChainFailure failure_{ChainFailure::None};
    std::string failure_detail_;
    std::chrono::milliseconds last_poll_interval_{0};
    std::optional<std::chrono::seconds> eta_;
    std::vector<network::client::EndpointCandidate> realm_endpoints_;
    TimePoint admitted_at_{};
    std::chrono::seconds admission_grant_ttl_{0};
    PollingProfile polling_profile_{PollingProfile::ClientRealistic};
};

}
