realm_add_gtest(loadgen_core_test
    SOURCES loadgen_core_test.cpp
    LIBS realm_loadgen_core
)

realm_add_gtest(loadgen_login_chain_test
    SOURCES login_chain_adapter_test.cpp
    LIBS realm_loadgen_core
)

realm_add_gtest(metrics_scrape_test
    SOURCES metrics_scrape_test.cpp
    LIBS realm_loadgen_core
)

realm_add_gtest(loadgen_integration_test
    SOURCES loadgen_integration_test.cpp
    LIBS realmmesh_test_mongodb
        realm_loadgen_core
        realm_mesh_modules
        realm_service_host
        httplib::httplib
        nlohmann_json::nlohmann_json
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    DEFINITIONS
        REALMMESH_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_LOADGEN_BINARY="$<TARGET_FILE:realm_mesh_loadgen>"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity realm_mesh_loadgen
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE
)
