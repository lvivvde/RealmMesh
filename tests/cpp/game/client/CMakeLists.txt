realm_add_gtest(adaptive_poller_test
    SOURCES adaptive_poller_test.cpp
    LIBS realm_game_client
)

realm_add_gtest(login_chain_test
    SOURCES login_chain_test.cpp
    LIBS realm_game_client
)

realm_add_gtest(wire_login_transport_test
    SOURCES wire_login_transport_test.cpp
    LIBS
        realm_game_client
        RealmMesh::GameCommon
)

realm_add_gtest(wire_login_transport_integration_test
    SOURCES wire_login_transport_integration_test.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS
        realm_game_client
        realm_game_realm
        RealmMesh::GameCommon
    DEFINITIONS
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE
)

realm_add_gtest(scene_session_test SOURCES scene_session_test.cpp
    LIBS realm_game_client realm_game_common realm_network
    DEFINITIONS
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration DISCOVER_PROPERTIES TIMEOUT 10)

realm_add_gtest(chat_session_test SOURCES chat_session_test.cpp
    LIBS realm_game_client realm_game_common realm_network
    DEFINITIONS
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration DISCOVER_PROPERTIES TIMEOUT 10)
