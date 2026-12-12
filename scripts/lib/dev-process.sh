#!/usr/bin/env bash

realmmesh_realpath() {
    local realmmesh_target="$1"
    local realmmesh_dir realmmesh_base
    if [[ -d "${realmmesh_target}" ]]; then
        (cd "${realmmesh_target}" && pwd -P)
        return 0
    fi
    realmmesh_dir="$(dirname "${realmmesh_target}")"
    realmmesh_base="$(basename "${realmmesh_target}")"
    printf '%s/%s\n' "$(cd "${realmmesh_dir}" && pwd -P)" "${realmmesh_base}"
}

realmmesh_process_state() {
    ps -o state= -p "$1" 2>/dev/null | tr -d '[:space:]'
}

realmmesh_is_zombie_process() {
    local realmmesh_state
    realmmesh_state="$(realmmesh_process_state "$1")"
    [[ -n "${realmmesh_state}" && "${realmmesh_state:0:1}" == "Z" ]]
}

realmmesh_process_command_line() {
    ps -ww -o args= -p "$1" 2>/dev/null |
        sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//'
}

realmmesh_process_executable() {
    local realmmesh_command
    realmmesh_command="$(realmmesh_process_command_line "$1")" || return 1
    [[ -n "${realmmesh_command}" ]] || return 1
    printf '%s\n' "${realmmesh_command%% *}"
}

realmmesh_process_has_arguments() {
    local realmmesh_pid="$1"
    shift
    local realmmesh_command
    realmmesh_command="$(realmmesh_process_command_line "${realmmesh_pid}")" ||
        return 1
    [[ " ${realmmesh_command} " == *" $* "* ]]
}

realmmesh_process_cwd() {
    local realmmesh_pid="$1"
    if [[ -d /proc ]]; then
        readlink "/proc/${realmmesh_pid}/cwd" 2>/dev/null
        return 0
    fi
    lsof -a -p "${realmmesh_pid}" -d cwd -Fn 2>/dev/null |
        sed -n 's/^n//p' | head -n 1
}

realmmesh_detach_command() {
    if command -v setsid >/dev/null 2>&1; then
        printf 'setsid\n'
        return 0
    fi
    local realmmesh_helper="$1/realm_detach"
    if [[ -x "${realmmesh_helper}" ]]; then
        printf '%s\n' "${realmmesh_helper}"
        return 0
    fi
    printf 'setsid is unavailable and the detach helper is missing: %s\n' \
        "${realmmesh_helper}" >&2
    printf 'Build it with ./scripts/build.sh (add --preset NAME for another preset).\n' >&2
    return 1
}
