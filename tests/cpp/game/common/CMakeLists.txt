realm_add_gtest(account_store_test
    SOURCES account_store_test.cpp
    LIBS realm_game_common
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
)

realm_add_gtest(player_data_store_test
    SOURCES player_data_store_test.cpp
    LIBS realmmesh_test_mongodb realm_game_common
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    DEFINITIONS REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    LABELS integration
    DISCOVER_PROPERTIES TIMEOUT 60
)

realm_add_gtest(admission_grant_test
    SOURCES admission_grant_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(admission_security_config_test
    SOURCES admission_security_config_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(base64url_test
    SOURCES base64url_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(compact_jws_test
    SOURCES compact_jws_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(edge_attach_protocol_test
    SOURCES edge_attach_protocol_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(realm_protocol_test
    SOURCES realm_protocol_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(identity_replay_guard_test
    SOURCES identity_replay_guard_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(identity_token_test
    SOURCES identity_token_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(json_test
    SOURCES json_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(queue_number_test
    SOURCES queue_number_test.cpp
    LIBS realm_game_common
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
)

realm_add_gtest(queue_number_v2_test
    SOURCES queue_number_v2_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(session_ticket_test
    SOURCES session_ticket_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(new_chain_flow_test
    SOURCES new_chain_flow_test.cpp
    LIBS realmmesh_test_mongodb
        nlohmann_json::nlohmann_json
        realm_cluster
        realm_game_common
        realm_gateway_service
        realm_network
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    DEFINITIONS
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_MESH_EXECUTABLE="$<TARGET_FILE:realm_mesh>"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS
        realm_mesh
        realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE TIMEOUT 30
)

realm_add_gtest(scene_protocol_test
    SOURCES scene_protocol_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(scene_store_test
    SOURCES scene_store_test.cpp
    LIBS realmmesh_test_mongodb realm_game_common
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    LABELS integration
    DISCOVER_PROPERTIES TIMEOUT 60
)

realm_add_gtest(chat_protocol_test
    SOURCES chat_protocol_test.cpp
    LIBS realm_game_common
)

realm_add_gtest(friend_command_test
    SOURCES friend_command_test.cpp
    LIBS realm_game_common
)
