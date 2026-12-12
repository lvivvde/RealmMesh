realm_add_gtest(gateway_server_test
    SOURCES gateway_server_test.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS realm_gateway_service
    DEFINITIONS
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
)

realm_add_gtest(gateway_primary_transport_test
    SOURCES gateway_primary_transport_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(gateway_headers_test
    SOURCES gateway_headers_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(account_fetch_port_test
    SOURCES account_fetch_port_test.cpp
    LIBS realm_gateway_service
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
)

realm_add_gtest(admission_consumption_store_test
    SOURCES admission_consumption_store_test.cpp
    LIBS realm_gateway_service nlohmann_json::nlohmann_json
)

realm_add_gtest(gateway_admission_test
    SOURCES gateway_admission_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(gateway_login_config_test
    SOURCES gateway_login_config_test.cpp
    LIBS realm_gateway_service realm_scripting
)

realm_add_gtest(gateway_credential_ingress_test
    SOURCES gateway_credential_ingress_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(gateway_login_pipeline_test
    SOURCES gateway_login_pipeline_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(gateway_ingress_throttle_test
    SOURCES gateway_ingress_throttle_test.cpp
    LIBS realm_gateway_service
)

realm_add_gtest(gateway_frame_test
    SOURCES
        gateway_frame_test.cpp
        ${PROJECT_SOURCE_DIR}/tests/cpp/support/src/fake_service_registry.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS realm_gateway_service
        realm_cluster
        nlohmann_json::nlohmann_json
    DEFINITIONS
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE
)
