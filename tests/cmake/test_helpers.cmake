include(GoogleTest)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/RealmMeshNinja.cmake")

if(NOT TARGET realmmesh_unit_tests)
    add_custom_target(realmmesh_unit_tests)
endif()

function(_realm_test_classification out_class labels)
    set(classes "")
    foreach(label IN LISTS labels)
        if(label STREQUAL "unit" OR label STREQUAL "integration")
            list(APPEND classes "${label}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES classes)
    list(LENGTH classes class_count)
    if(NOT class_count EQUAL 1)
        message(FATAL_ERROR
            "Test labels \"${labels}\" must carry exactly one of unit / integration "
            "(see tests/cmake/test_helpers.cmake).")
    endif()
    set(${out_class} "${classes}" PARENT_SCOPE)
endfunction()

function(_realm_register_unit_target target)
    get_property(registered GLOBAL PROPERTY REALMMESH_UNIT_TARGETS)
    if(NOT target IN_LIST registered)
        set_property(GLOBAL APPEND PROPERTY REALMMESH_UNIT_TARGETS "${target}")
        add_dependencies(realmmesh_unit_tests "${target}")
    endif()
endfunction()

function(realm_add_gtest name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG ""
        ""
        "SOURCES;LIBS;INCLUDE_DIRS;DEFINITIONS;DEPENDS;LABELS;DISCOVER_PROPERTIES")

    if(NOT ARG_LABELS)
        set(ARG_LABELS unit)
    endif()
    _realm_test_classification(test_class "${ARG_LABELS}")

    add_executable(${name} ${ARG_SOURCES})
    realmmesh_link_outside_pool(${name})
    target_link_libraries(${name} PRIVATE GTest::gtest_main ${ARG_LIBS})
    target_compile_features(${name} PRIVATE cxx_std_20)

    if(ARG_INCLUDE_DIRS)
        target_include_directories(${name} PRIVATE ${ARG_INCLUDE_DIRS})
    endif()
    if(ARG_DEFINITIONS)
        target_compile_definitions(${name} PRIVATE ${ARG_DEFINITIONS})
    endif()
    if(ARG_DEPENDS)
        add_dependencies(${name} ${ARG_DEPENDS})
    endif()

    set(mongodb_properties "")
    if(realmmesh_test_mongodb IN_LIST ARG_LIBS)
        set(mongodb_properties
            FIXTURES_REQUIRED realmmesh_mongodb
            ENVIRONMENT "REALMMESH_TEST_MONGODB_SESSION_DIRECTORY=${CMAKE_BINARY_DIR}/mongodb-ctest-fixtures")
    endif()

    if(ARG_DISCOVER_PROPERTIES OR mongodb_properties)
        gtest_discover_tests(${name}
            WORKING_DIRECTORY "${REALMMESH_TEST_WORKING_DIRECTORY}"
            PROPERTIES ${ARG_DISCOVER_PROPERTIES} ${mongodb_properties}
        )
    else()
        gtest_discover_tests(${name}
            WORKING_DIRECTORY "${REALMMESH_TEST_WORKING_DIRECTORY}"
        )
    endif()

    set(labels ${ARG_LABELS} "target=${name}")
    set(label_script "${CMAKE_CURRENT_BINARY_DIR}/${name}_realmmesh_labels.cmake")
    file(CONFIGURE OUTPUT "${label_script}" CONTENT [=[
if(DEFINED @name@_TESTS)
  if(@name@_TESTS)
    set_tests_properties(${@name@_TESTS} PROPERTIES LABELS "@labels@")
  endif()
else()
  set_tests_properties(@name@_NOT_BUILT PROPERTIES LABELS "@labels@")
endif()
]=] @ONLY)
    set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${label_script}")

    if(test_class STREQUAL "unit")
        _realm_register_unit_target(${name})
    endif()
endfunction()

function(realm_add_lua_test name script)
    cmake_parse_arguments(PARSE_ARGV 2 ARG "" "" "LABELS")

    if(NOT ARG_LABELS)
        set(ARG_LABELS unit lua)
    endif()
    _realm_test_classification(test_class "${ARG_LABELS}")

    add_test(NAME ${name}
        COMMAND "$<TARGET_FILE:realm_lua_cli>" "${script}")
    set_tests_properties(${name} PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        ENVIRONMENT "LUA_PATH=${luaunit_SOURCE_DIR}/?.lua\;\;"
        LABELS "${ARG_LABELS};target=realm_lua_cli")

    if(test_class STREQUAL "unit")
        _realm_register_unit_target(realm_lua_cli)
    endif()
endfunction()

function(realmmesh_write_unit_test_registry)
    get_property(targets GLOBAL PROPERTY REALMMESH_UNIT_TARGETS)
    list(SORT targets)
    set(content "")
    foreach(target IN LISTS targets)
        string(APPEND content "${target}=$<TARGET_FILE:${target}>\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/realmmesh-unit-targets.txt"
        CONTENT "${content}")
endfunction()
