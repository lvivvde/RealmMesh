#include "adventure.hpp"
#include "realmmesh/test_support/temporary_directory.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {

class AdventureCatalogTest : public ::testing::Test {
protected:
    void SetUp() override {
        std::ifstream input(REALMMESH_ADVENTURE_FILE);
        ASSERT_TRUE(input.is_open());
        catalog = nlohmann::json::parse(input);
    }

    std::filesystem::path save() const {
        const auto path = directory.path() / "adventure.json";
        std::ofstream file(path);
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file << catalog;
        return path;
    }

    nlohmann::json catalog;
    realm::test_support::TemporaryDirectory directory{"adventure-catalog-"};
};

TEST_F(AdventureCatalogTest, AcceptsShippedScenesAndNpcs) {
    const auto loaded = adventure::load_catalog(save());
    EXPECT_EQ(loaded.scenes.size(), catalog.at("scenes").size());
    ASSERT_EQ(loaded.npcs.size(), catalog.at("npcs").size());
    ASSERT_FALSE(loaded.npcs.empty());
    const auto& first = catalog.at("npcs").at(0);
    const auto& encounter = loaded.interact(first.at("sceneId").get<std::uint64_t>(),
                                            first.at("x").get<int>(),
                                            first.at("y").get<int>(),
                                            first.at("id").get<std::string>());
    EXPECT_EQ(encounter.name, first.at("name").get<std::string>());
}

TEST_F(AdventureCatalogTest, RejectsDuplicateNpcIdentity) {
    auto& npcs = catalog.at("npcs");
    auto duplicate = npcs.at(0);
    npcs.push_back(duplicate);
    const auto path = save();
    EXPECT_THROW(static_cast<void>(adventure::load_catalog(path)), std::runtime_error);
}

TEST_F(AdventureCatalogTest, RejectsOutOfBoundsNpcPosition) {
    catalog.at("npcs").at(0)["x"] = 1000000;
    const auto path = save();
    EXPECT_THROW(static_cast<void>(adventure::load_catalog(path)), std::runtime_error);
}

TEST_F(AdventureCatalogTest, RejectsTravelToMissingScene) {
    for (auto& npc : catalog.at("npcs")) {
        if (npc.at("action") == "travel") {
            npc["target"] = 999;
            const auto path = save();
            EXPECT_THROW(static_cast<void>(adventure::load_catalog(path)), std::runtime_error);
            return;
        }
    }
    FAIL() << "演示场景目录至少应有一个转场 NPC";
}

}  // namespace
