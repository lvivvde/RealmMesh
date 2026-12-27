add_test(
    NAME DependencyIsolationTest
    COMMAND "${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_CMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DREALM_MESH_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/dependency-isolation"
        "-DREALM_MESH_TEST_LIBRARY_ARCHITECTURE=${CMAKE_LIBRARY_ARCHITECTURE}"
        "-DREALM_MESH_TEST_OPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}"
        "-DREALM_MESH_TEST_OPENSSL_SSL_LIBRARY=${OPENSSL_SSL_LIBRARY}"
        "-DREALM_MESH_TEST_OPENSSL_CRYPTO_LIBRARY=${OPENSSL_CRYPTO_LIBRARY}"
        -P "${PROJECT_SOURCE_DIR}/tests/cmake/dependency_isolation_test.cmake"
)
set_tests_properties(DependencyIsolationTest PROPERTIES LABELS integration)

FetchContent_GetProperties(sol2_source SOURCE_DIR sol2_dir)
add_test(
    NAME Sol2PatchTest.ReapplyingPreservesTheHeader
    COMMAND "${CMAKE_COMMAND}"
        "-Dsource=${sol2_dir}"
        "-Dwork=${CMAKE_CURRENT_BINARY_DIR}/sol2-patch-test"
        -P "${PROJECT_SOURCE_DIR}/tests/cmake/sol2_patch_test.cmake"
)
set_tests_properties(Sol2PatchTest.ReapplyingPreservesTheHeader PROPERTIES LABELS integration TIMEOUT 15)
