realm_add_gtest(login_verify_handler_test
    SOURCES login_verify_handler_test.cpp
    LIBS realm_login_verify_service
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
)

realm_add_gtest(login_verify_dispatcher_test
    SOURCES login_verify_dispatcher_test.cpp
    LIBS realm_login_verify_service
)

realm_add_gtest(login_verify_service_test
    SOURCES login_verify_service_test.cpp
    LIBS realmmesh_test_mongodb realm_login_verify_service
    INCLUDE_DIRS ${PROJECT_SOURCE_DIR}/tests/cpp/support/include
    DEFINITIONS
        REALMMESH_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
        REALMMESH_TEST_TLS_CERTIFICATE="${REALMMESH_TEST_TLS_CERTIFICATE}"
        REALMMESH_TEST_TLS_PRIVATE_KEY="${REALMMESH_TEST_TLS_PRIVATE_KEY}"
    DEPENDS realmmesh_test_tls_identity
    LABELS integration
    DISCOVER_PROPERTIES RUN_SERIAL TRUE TIMEOUT 30
)
