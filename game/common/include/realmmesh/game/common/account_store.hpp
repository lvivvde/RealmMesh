#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace realm::game::common {

struct AccountRecord {
    std::uint64_t account_id{0};
    bool banned{false};
    bool whitelisted{false};
};

class AccountStore {
public:
    virtual ~AccountStore() = default;

    [[nodiscard]] virtual std::optional<AccountRecord> authenticate(
        std::string_view account, std::string_view credential) const = 0;
};

class ConfigAccountStore final : public AccountStore {
public:
    [[nodiscard]] static ConfigAccountStore load(
        const std::filesystem::path& path);

    [[nodiscard]] std::optional<AccountRecord> authenticate(
        std::string_view account, std::string_view credential) const override;

private:
    struct Entry {
        std::string credential;
        AccountRecord record;
    };

    std::unordered_map<std::string, Entry> accounts_;
};

}
