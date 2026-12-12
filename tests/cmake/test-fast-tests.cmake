add_test(
    NAME TestFastScriptTest.FastEntryWatchAndJobsBudget
    COMMAND bash
        "${PROJECT_SOURCE_DIR}/tests/scripts/test_fast_test.sh"
        "${PROJECT_SOURCE_DIR}"
        "${CMAKE_COMMAND}"
)
set_tests_properties(
    TestFastScriptTest.FastEntryWatchAndJobsBudget
    PROPERTIES LABELS integration TIMEOUT 600
)
