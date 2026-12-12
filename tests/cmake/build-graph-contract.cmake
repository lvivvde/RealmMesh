add_test(
    NAME BuildGraphTest
    COMMAND "${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_CMAKE_COMMAND=${CMAKE_COMMAND}"
        "-DREALM_MESH_TEST_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DREALM_MESH_TEST_WORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/build-graph"
        "-DREALM_MESH_TEST_BINARY_DIR=${CMAKE_BINARY_DIR}"
        "-DREALM_MESH_TEST_GENERATOR=${CMAKE_GENERATOR}"
        -P "${PROJECT_SOURCE_DIR}/tests/cmake/build_graph_test.cmake"
)
set_tests_properties(BuildGraphTest PROPERTIES LABELS integration)
