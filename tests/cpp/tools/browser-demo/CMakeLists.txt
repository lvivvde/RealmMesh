realm_add_gtest(adventure_catalog_test
    SOURCES adventure_catalog_test.cpp
    LIBS adventure_catalog nlohmann_json::nlohmann_json
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    DEFINITIONS REALMMESH_ADVENTURE_FILE="${PROJECT_SOURCE_DIR}/tools/browser-demo/adventure.json"
)

realm_add_gtest(browser_friend_test
    SOURCES browser_friend_test.cpp
    LIBS RealmMesh::GameCommon nlohmann_json::nlohmann_json
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tools/browser-demo
)
