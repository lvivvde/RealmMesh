function(realmmesh_cache_migration_hint out_variable flags)
    set(${out_variable}
        "    cmake -S \"${CMAKE_SOURCE_DIR}\" -B \"${CMAKE_BINARY_DIR}\"${flags}\nor, through a preset:\n    cmake --preset <name>${flags}"
        PARENT_SCOPE)
endfunction()

function(realmmesh_cache_isolation_begin context)
    set(_entries "")
    set(_unset_flags "")
    foreach(_key IN LISTS ARGN)
        if(DEFINED CACHE{${_key}})
            get_property(_type CACHE "${_key}" PROPERTY TYPE)
            string(APPEND _entries "\n    ${_key}:${_type}=$CACHE{${_key}}")
            string(APPEND _unset_flags " -U${_key}")
        endif()
    endforeach()
    if(_entries STREQUAL "")
        return()
    endif()
    realmmesh_cache_migration_hint(_hint "${_unset_flags}")
    message(FATAL_ERROR
        "${context} owns these cache keys and sets them per dependency, but the "
        "cache already holds:${_entries}\n"
        "They are left over from an older or interrupted RealmMesh configure, or "
        "come from a generic -D override that would leak into every dependency; "
        "per-dependency values are not configurable. Remove them and "
        "configure again:\n${_hint}")
endfunction()

function(realmmesh_cache_isolation_end)
    foreach(_key IN LISTS ARGN)
        unset(${_key} CACHE)
    endforeach()
endfunction()
