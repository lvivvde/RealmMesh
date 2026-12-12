cmake_minimum_required(VERSION 3.20)

include("${CMAKE_CURRENT_LIST_DIR}/cmake/RealmMeshNinja.cmake")
realmmesh_require_ninja()

project(
    RealmMesh
    VERSION 0.1.0
    DESCRIPTION "A frame-driven C++ game server"
    LANGUAGES C CXX
)

include("${PROJECT_SOURCE_DIR}/cmake/RealmMeshCCache.cmake")
realmmesh_configure_ccache()

include("${PROJECT_SOURCE_DIR}/cmake/RealmMeshOpenSSL.cmake")
realmmesh_find_openssl()

include("${PROJECT_SOURCE_DIR}/cmake/RealmMeshBuildDirInfo.cmake")
realmmesh_write_build_dir_info()

realmmesh_use_ninja_link_pool()

add_subdirectory(third_party/lua)
add_subdirectory(third_party/sol2)
add_subdirectory(third_party/sodium)
add_subdirectory(third_party/json)
add_subdirectory(third_party/httplib)
add_subdirectory(third_party/msquic)
add_subdirectory(third_party/protobuf)
add_subdirectory(third_party/spdlog)
add_subdirectory(third_party/mongo)
add_subdirectory(proto)
add_subdirectory(framework/concurrency)
add_subdirectory(framework/observability)
add_subdirectory(framework/scripting)
add_subdirectory(framework/scheduler)
add_subdirectory(framework/service)
add_subdirectory(framework/network)
add_subdirectory(framework/edge)
add_subdirectory(framework/cluster)
add_subdirectory(framework/service_host)
add_subdirectory(game/common)
add_subdirectory(game/client)
add_subdirectory(game/gateway)
add_subdirectory(game/login_verify)
add_subdirectory(game/queue)
add_subdirectory(game/realm)
add_subdirectory(game/scene)
add_subdirectory(game/chat)
add_subdirectory(game/friend)
add_subdirectory(apps/mesh_host)
add_subdirectory(tools/loadgen)
add_subdirectory(tools/scene-control)
add_subdirectory(tools/browser-demo)
if(APPLE)
    add_subdirectory(tools/detach)
endif()

include(CTest)
if(BUILD_TESTING)
    include(FetchContent)

    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.tar.gz
        URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(googletest)

    FetchContent_Declare(
        luaunit
        URL https://github.com/bluebird75/luaunit/archive/refs/tags/LUAUNIT_V3_5.tar.gz
        URL_HASH SHA256=bd0085dc35c847afab0dbafc3669490ddc81b85623068ee0debe7667ffc03454
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    if(POLICY CMP0169)
        cmake_policy(PUSH)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_GetProperties(luaunit)
    if(NOT luaunit_POPULATED)
        FetchContent_Populate(luaunit)
    endif()
    if(POLICY CMP0169)
        cmake_policy(POP)
    endif()

    add_subdirectory(tests/cpp)
    add_subdirectory(tests/lua)
    realmmesh_write_unit_test_registry()
else()
    file(REMOVE "${CMAKE_BINARY_DIR}/realmmesh-unit-targets.txt")
endif()
