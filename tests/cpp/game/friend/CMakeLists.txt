realm_add_gtest(friend_protocol_test SOURCES friend_protocol_test.cpp LIBS realm_game_common)

realm_add_gtest(friend_journey_test SOURCES friend_journey_test.cpp
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LIBS realmmesh_test_mongodb realm_game_realm realm_game_common realm_cluster realm_network httplib::httplib
    DEFINITIONS REALMMESH_MESH_EXECUTABLE="$<TARGET_FILE:realm_mesh>"
        REALMMESH_TEST_SERVICE_TLS_DIRECTORY="${REALMMESH_TEST_SERVICE_TLS_DIRECTORY}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
    DEPENDS realm_mesh realmmesh_test_service_identities realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES TIMEOUT 120)
