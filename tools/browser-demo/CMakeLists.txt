add_library(adventure_catalog STATIC adventure.cpp adventure_config.cpp)
target_compile_features(adventure_catalog PUBLIC cxx_std_20)
target_include_directories(adventure_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(adventure_catalog PRIVATE nlohmann_json::nlohmann_json)

add_executable(realm_browser_client client.cpp)
target_compile_definitions(realm_browser_client PRIVATE
    REALMMESH_DEFAULT_DEMO_CATALOG="${CMAKE_CURRENT_SOURCE_DIR}/adventure.json")
target_link_libraries(realm_browser_client PRIVATE adventure_catalog RealmMesh::GameClient nlohmann_json::nlohmann_json)
