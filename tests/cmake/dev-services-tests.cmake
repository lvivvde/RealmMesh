function(add_dev_services_test name test_case timeout)
    add_test(
        NAME "DevServicesScriptTest.${name}"
        COMMAND bash
            "${PROJECT_SOURCE_DIR}/tests/scripts/dev_services_test.sh"
            "${test_case}"
            "${PROJECT_SOURCE_DIR}"
            "$<TARGET_FILE:realm_mesh>"
            "${REALMMESH_TEST_TLS_CERTIFICATE}"
            "${REALMMESH_TEST_TLS_PRIVATE_KEY}"
            ${ARGN}
    )
    set_tests_properties("DevServicesScriptTest.${name}" PROPERTIES
        LABELS integration
        ENVIRONMENT "REALMMESH_TEST_MONGODB_INITIALIZER=$<TARGET_FILE:realmmesh_mongodb_fixture>;REALMMESH_TEST_MONGODB_SESSION_DIRECTORY=${CMAKE_BINARY_DIR}/mongodb-ctest-fixtures"
        FIXTURES_REQUIRED realmmesh_mongodb
        RUN_SERIAL TRUE
        TIMEOUT "${timeout}"
        SKIP_RETURN_CODE 77
    )
endfunction()

add_dev_services_test(TickRateControlsFrameBudget tick_rate_controls_frame_budget 40)
add_dev_services_test(StartUsesSupervisor start_uses_supervisor 20)
add_dev_services_test(
    UnreadyRealmBlocksDependents unready_realm_blocks_dependents 20)
add_dev_services_test(ChildFailureStopsGroup child_failure_stops_group 20)
add_dev_services_test(StopIsReverseOrdered stop_is_reverse_ordered 20)
add_dev_services_test(StopDuringProcessChecks stop_during_process_checks 20)
add_dev_services_test(StopAfterInterruptedWorkerWait stop_after_interrupted_worker_wait 20)
add_dev_services_test(StopDuringStartup stop_during_startup 20)
add_dev_services_test(CommandsManageServiceGroup commands_manage_service_group 30)
add_dev_services_test(
    NewChainFlowUsesServiceGroup
    new_chain_flow_uses_service_group
    30
    "$<TARGET_FILE:new_chain_flow_test>"
)
add_dev_services_test(
    FourProcessFullRepeats
    four_process_full_repeats
    90
    "$<TARGET_FILE:new_chain_flow_test>"
    "$<TARGET_FILE:realm_mesh_loadgen>"
)
foreach(limit IN ITEMS Step Gateway Realm)
    string(TOLOWER "${limit}" case_suffix)
    add_dev_services_test(
        FourProcessRelease${limit}
        four_process_release_${case_suffix}
        90
        "$<TARGET_FILE:new_chain_flow_test>"
        "$<TARGET_FILE:realm_mesh_loadgen>"
    )
endforeach()
add_dev_services_test(
    FourProcessFailureRecovery
    four_process_failure_recovery
    120
    "$<TARGET_FILE:new_chain_flow_test>"
    "$<TARGET_FILE:realm_mesh_loadgen>"
)

add_test(
    NAME LinuxAcceptanceScriptTest.PlanDescribesEveryMilestone
    COMMAND bash
        "${PROJECT_SOURCE_DIR}/tests/scripts/linux_login_acceptance_test.sh"
        "${PROJECT_SOURCE_DIR}"
)
set_tests_properties(
    LinuxAcceptanceScriptTest.PlanDescribesEveryMilestone
    PROPERTIES LABELS integration
)

# 报告缺证据必须失败；合成输入只验证报告逻辑，不替代真实后端旅程。
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME SceneAcceptanceReportTest.FailClosed
    COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/scripts/scene_acceptance_report_test.py"
        "${PROJECT_SOURCE_DIR}")
set_tests_properties(SceneAcceptanceReportTest.FailClosed PROPERTIES
    LABELS integration TIMEOUT 20)

# Chat C5 报告同样必须在发现清单、故障矩阵、实际指标或回收证据
# 缺失时失败；合成输入只验证报告器，不替代真实多进程验收。
add_test(NAME ChatAcceptanceReportTest.FailClosed
    COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/scripts/chat_acceptance_report_test.py"
        "${PROJECT_SOURCE_DIR}")
set_tests_properties(ChatAcceptanceReportTest.FailClosed PROPERTIES
    LABELS integration TIMEOUT 20)

add_test(NAME QueueReplicaAcceptanceTest.QuorumAndCapacity
    COMMAND "${Python3_EXECUTABLE}" -B
        "${PROJECT_SOURCE_DIR}/tests/scripts/queue_replica_acceptance_test.py")
set_tests_properties(QueueReplicaAcceptanceTest.QuorumAndCapacity PROPERTIES
    LABELS integration TIMEOUT 20)

add_test(NAME QueueReplicaAcceptanceTest.EtcdMutualTls
    COMMAND "${Python3_EXECUTABLE}" -B
        "${PROJECT_SOURCE_DIR}/tests/scripts/queue_etcd_tls_test.py" "${CMAKE_BINARY_DIR}")
set_tests_properties(QueueReplicaAcceptanceTest.EtcdMutualTls PROPERTIES
    LABELS integration RUN_SERIAL TRUE TIMEOUT 75)

foreach(kind IN ITEMS report fixture)
    add_test(NAME LoginEntryAcceptanceTest.${kind}
        COMMAND "${Python3_EXECUTABLE}" -B
            "${PROJECT_SOURCE_DIR}/tests/scripts/login_entry_${kind}_test.py")
    set_tests_properties(LoginEntryAcceptanceTest.${kind} PROPERTIES
        LABELS integration TIMEOUT 20)
endforeach()

add_test(NAME LoginEntryAcceptanceTest.FullLoginChain
    COMMAND "${Python3_EXECUTABLE}" -B
        "${PROJECT_SOURCE_DIR}/tests/scripts/login_entry_acceptance_test.py" "${CMAKE_BINARY_DIR}")
set_tests_properties(LoginEntryAcceptanceTest.FullLoginChain PROPERTIES
    LABELS integration RUN_SERIAL TRUE TIMEOUT 120)

add_test(NAME M5PlanTest.FreezeAndReconcile
    COMMAND "${Python3_EXECUTABLE}"
        "${PROJECT_SOURCE_DIR}/tests/scripts/m5_plan_test.py"
        "${PROJECT_SOURCE_DIR}")
set_tests_properties(M5PlanTest.FreezeAndReconcile PROPERTIES
    LABELS integration TIMEOUT 60)
