add_test(
    NAME DependencyIsolationTest
    COMMAND "${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_CMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DREALM_MESH_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/dependency-isolation"
        -P "${PROJECT_SOURCE_DIR}/tests/cmake/dependency_isolation_test.cmake"
)
set_tests_properties(DependencyIsolationTest PROPERTIES LABELS integration)
