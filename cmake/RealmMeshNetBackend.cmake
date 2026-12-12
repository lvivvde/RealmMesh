function(realm_mesh_select_net_backend system_name requested out_variable)
    set(_valid_backends auto epoll kqueue iocp)
    list(FIND _valid_backends "${requested}" _requested_index)
    if(_requested_index EQUAL -1)
        message(FATAL_ERROR
            "REALMMESH_NET_BACKEND='${requested}' is not a known backend. "
            "Valid values: ${_valid_backends} (see ADR-0002).")
    endif()

    if(requested STREQUAL "iocp")
        message(FATAL_ERROR
            "REALMMESH_NET_BACKEND=iocp is recognised but not implemented: "
            "RealmMesh has no Windows Event Loop backend yet (see ADR-0002).")
    endif()

    if(system_name STREQUAL "Linux")
        set(_platform_backend epoll)
    elseif(system_name STREQUAL "Darwin")
        set(_platform_backend kqueue)
    elseif(system_name STREQUAL "Windows")
        set(_platform_backend iocp)
    else()
        message(FATAL_ERROR
            "realm_network has no Event Loop backend for '${system_name}'. "
            "Known platforms: Linux, Darwin, Windows (see ADR-0001).")
    endif()

    if(requested STREQUAL "auto")
        set(_resolved "${_platform_backend}")
    elseif(requested STREQUAL "${_platform_backend}")
        set(_resolved "${requested}")
    else()
        message(FATAL_ERROR
            "REALMMESH_NET_BACKEND=${requested} does not match platform "
            "'${system_name}', whose backend is ${_platform_backend} "
            "(see ADR-0002).")
    endif()

    if(_resolved STREQUAL "iocp")
        message(FATAL_ERROR
            "realm_network has no Event Loop backend for '${system_name}': iocp "
            "is recognised but not implemented (see ADR-0002).")
    endif()

    set(${out_variable} "${_resolved}" PARENT_SCOPE)
endfunction()
