add_test(
    NAME BuildDirScriptTest.PresetEntriesResolveRecordedBuildDirs
    COMMAND bash
        "${PROJECT_SOURCE_DIR}/tests/scripts/build_dir_info_test.sh"
        "${PROJECT_SOURCE_DIR}"
        "${CMAKE_COMMAND}"
)
set_tests_properties(
    BuildDirScriptTest.PresetEntriesResolveRecordedBuildDirs
    PROPERTIES LABELS integration TIMEOUT 180
)
