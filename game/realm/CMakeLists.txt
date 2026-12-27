add_library(realm_game_realm
    src/character_name.cpp
    src/realm_config_lua.cpp
    src/realm_frame.cpp
    src/realm_friends.cpp
    src/realm_presence.cpp
    src/realm_module.cpp
    src/realm_sessions.cpp
    src/realm_parties.cpp
    src/realm_scenes.cpp
    src/scene_peer.cpp
    src/realm_chat.cpp
    src/chat_peer.cpp
    src/training_rule.cpp
)

add_library(RealmMesh::GameRealm ALIAS realm_game_realm)

target_include_directories(realm_game_realm
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(realm_game_realm PUBLIC
    realm_cluster
    realm_concurrency
    realm_edge
    realm_game_common
    realm_observability
    realm_service_host
)
target_link_libraries(realm_game_realm PRIVATE realm_scripting)

target_compile_features(realm_game_realm PUBLIC cxx_std_20)
set_target_properties(realm_game_realm PROPERTIES
    CXX_EXTENSIONS OFF
)

if(MSVC)
    target_compile_options(realm_game_realm PRIVATE /W4 /permissive-)
else()
    target_compile_options(realm_game_realm PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
    )
endif()
