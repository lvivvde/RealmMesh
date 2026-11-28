add_library(realm_game_common
    src/account_store.cpp
    src/chat_protocol.cpp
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
# Lua 与 MongoDB 驱动只用在实现(.cpp):私有依赖。公共头里唯一碰 sol2 的
# 是 Lua 解析入口 player_data_config_lua.hpp(#126),包含它的目标须自行
# 链接 RealmMesh::Scripting;普通配置头不传递 sol2。
target_link_libraries(realm_game_common PRIVATE
    RealmMesh::Scripting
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
