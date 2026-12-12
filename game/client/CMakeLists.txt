add_library(realm_game_client
    src/adaptive_poller.cpp
    src/login_chain.cpp
    src/login_stage.cpp
    src/wire_login_transport.cpp
)
add_library(RealmMesh::GameClient ALIAS realm_game_client)

target_include_directories(realm_game_client
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(realm_game_client PUBLIC cxx_std_20)
set_target_properties(realm_game_client PROPERTIES CXX_EXTENSIONS OFF)

target_link_libraries(realm_game_client
    PUBLIC RealmMesh::Network
    PUBLIC RealmMesh::GameCommon
)

if(MSVC)
    target_compile_options(realm_game_client PRIVATE /W4 /permissive-)
else()
    target_compile_options(realm_game_client PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion
    )
endif()
