add_test(
    NAME NetBackendSwitchTest
    COMMAND "${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_CMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DREALM_MESH_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}"
        -P "${PROJECT_SOURCE_DIR}/tests/cmake/net_backend_test.cmake"
)
set_tests_properties(NetBackendSwitchTest PROPERTIES LABELS integration)
