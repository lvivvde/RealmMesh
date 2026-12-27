add_library(realm_game_common
    src/isolated_character_data.cpp
    src/character_worker_ipc_posix.cpp
    src/account_store.cpp
    src/chat_protocol.cpp
    src/friend_protocol.cpp
    src/friend_rpc.cpp
    src/admission_grant.cpp
    src/admission_security_config.cpp
    src/base64url.cpp
    src/compact_jws.cpp
    src/edge_protocol.cpp
    src/identity_token.cpp
    src/json.cpp
    src/player_data_config.cpp
    src/player_data_config_lua.cpp
    src/player_data_store.cpp
    src/queue_number_v2.cpp
    src/scene_store.cpp
    src/scene_protocol.cpp
    src/scene_internal_protocol.cpp
    src/realm_protocol.cpp
    src/session_ticket.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(realm_game_common PRIVATE src/character_worker_linux.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_sources(realm_game_common PRIVATE src/character_worker_darwin.cpp)
else()
    message(FATAL_ERROR "Character worker requires Linux or macOS (ADR-0002)")
endif()

add_library(RealmMesh::GameCommon ALIAS realm_game_common)

target_include_directories(realm_game_common
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_link_libraries(realm_game_common PUBLIC
    RealmMesh::Protocol
    Sodium::Sodium
)
target_link_libraries(realm_game_common PRIVATE
    RealmMesh::Scripting
    realm_cluster
    realm_network
    Mongo::cxx
)
target_compile_features(realm_game_common PUBLIC cxx_std_20)
set_target_properties(realm_game_common PROPERTIES CXX_EXTENSIONS OFF)

if(MSVC)
    target_compile_options(realm_game_common PRIVATE /W4 /permissive-)
else()
    target_compile_options(realm_game_common PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
    )
endif()
