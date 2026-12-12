realm_add_gtest(service_host_test
    SOURCES
        layered_config_loader_test.cpp
        mesh_host_e2e_test.cpp
        mesh_host_test.cpp
        mode2_test.cpp
        observability_artifacts_test.cpp
        service_host_test.cpp
        startup_topology_test.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS realmmesh_test_mongodb
        httplib::httplib
        nlohmann_json::nlohmann_json
        realm_mesh_modules
        realm_game_realm
        realm_scripting
        realm_service_host
    DEFINITIONS
        REALMMESH_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE
)

realm_add_gtest(config_headers_test
    SOURCES config_headers_test.cpp
    LIBS realm_service_host
        realm_gateway_service
        realm_game_realm
        realm_login_verify_service
        realm_queue_service
)

realm_add_gtest(configs_load_smoke_test
    SOURCES configs_load_smoke_test.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS realm_service_host
        realm_game_chat
        realm_game_friend
        realm_gateway_service
        realm_game_realm
        realm_login_verify_service
        realm_queue_service
        realm_scripting
    DEFINITIONS
        REALMMESH_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
)

realm_add_gtest(service_module_registry_test
    SOURCES service_module_registry_test.cpp
    LIBS realm_service_host
)

realm_add_gtest(load_topology_test
    SOURCES load_topology_test.cpp
    LIBS realm_service_host
)
