add_library(realm_game_friend
    src/friend_config_lua.cpp
    src/friend_store.cpp
    src/friend_presence.cpp
    src/friend_module.cpp
)
add_library(RealmMesh::FriendService ALIAS realm_game_friend)
target_include_directories(realm_game_friend PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(realm_game_friend PRIVATE realm_game_common Mongo::cxx realm_concurrency realm_edge realm_observability realm_service_host realm_scripting)
target_compile_features(realm_game_friend PUBLIC cxx_std_20)
set_target_properties(realm_game_friend PROPERTIES CXX_EXTENSIONS OFF)
if(NOT MSVC)
    target_compile_options(realm_game_friend PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
endif()
