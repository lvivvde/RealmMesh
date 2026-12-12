#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>

namespace realm::scripting {
class LuaRuntime;
}

namespace realm::game::realm {

class TrainingRule final {
public:
    explicit TrainingRule(const std::filesystem::path& file);
    ~TrainingRule();

    TrainingRule(const TrainingRule&) = delete;
    TrainingRule& operator=(const TrainingRule&) = delete;

    [[nodiscard]] std::optional<std::uint64_t> train(std::uint64_t exp);
    [[nodiscard]] std::uint32_t level(std::uint64_t exp);

private:
    [[nodiscard]] scripting::LuaRuntime& runtime();
    void build();

    std::string file_;
    std::string source_;
    std::thread::id owner_;
    std::unique_ptr<scripting::LuaRuntime> runtime_;
};

}
