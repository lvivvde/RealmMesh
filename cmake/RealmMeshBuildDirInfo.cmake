set(REALMMESH_BUILD_DIR_INFO_FILE_NAME "realmmesh-build-dir.txt")
set(REALMMESH_PRESET_NAME_REGEX "^[A-Za-z0-9][A-Za-z0-9_.+-]*$")

function(_realmmesh_write_if_changed path content)
    if(EXISTS "${path}")
        file(READ "${path}" existing)
        if(existing STREQUAL content)
            return()
        endif()
    endif()
    file(WRITE "${path}" "${content}")
endfunction()

function(realmmesh_write_build_dir_info)
    if(NOT DEFINED REALMMESH_PRESET OR REALMMESH_PRESET STREQUAL "")
        return()
    endif()
    if(NOT REALMMESH_PRESET MATCHES "${REALMMESH_PRESET_NAME_REGEX}")
        message(WARNING
            "REALMMESH_PRESET \"${REALMMESH_PRESET}\" is not a usable preset "
            "name (letters, digits and _ . + -, starting with a letter or "
            "digit); build directory info was not recorded.")
        return()
    endif()

    set(identity_file
        "${CMAKE_BINARY_DIR}/${REALMMESH_BUILD_DIR_INFO_FILE_NAME}")
    if(EXISTS "${identity_file}")
        file(STRINGS "${identity_file}" previous_preset REGEX "^preset=")
        string(REGEX REPLACE "^preset=" "" previous_preset "${previous_preset}")
        if(NOT previous_preset STREQUAL "" AND
           NOT previous_preset STREQUAL REALMMESH_PRESET)
            message(WARNING
                "${CMAKE_BINARY_DIR} was previously configured by preset "
                "\"${previous_preset}\" and is now configured by preset "
                "\"${REALMMESH_PRESET}\"; the two presets share one cache. "
                "Give each preset its own binaryDir.")
        endif()
    endif()

    string(CONCAT content
        "preset=${REALMMESH_PRESET}\n"
        "source_dir=${PROJECT_SOURCE_DIR}\n"
        "binary_dir=${CMAKE_BINARY_DIR}\n"
        "generator=${CMAKE_GENERATOR}\n")
    _realmmesh_write_if_changed("${identity_file}" "${content}")
    _realmmesh_write_if_changed(
        "${PROJECT_SOURCE_DIR}/build/.build-dirs/${REALMMESH_PRESET}.txt"
        "${content}")
    message(STATUS
        "realm_build_dir: preset ${REALMMESH_PRESET} -> ${CMAKE_BINARY_DIR}")
endfunction()
