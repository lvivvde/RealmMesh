#!/usr/bin/env bash

realmmesh_jobs_cap=8
realmmesh_gib=1073741824

realmmesh_is_positive_integer() {
    [[ "$1" =~ ^[1-9][0-9]*$ ]]
}

realmmesh_compute_jobs_budget() {
    local cpus="$1"
    local memory="$2"
    if ! realmmesh_is_positive_integer "${cpus}" ||
        ! realmmesh_is_positive_integer "${memory}"; then
        echo 1
        return 0
    fi
    local by_memory=$(((memory - 2 * realmmesh_gib) / (2 * realmmesh_gib)))
    if [[ "${memory}" -lt $((4 * realmmesh_gib)) ]]; then
        by_memory=1
    fi
    local budget="${cpus}"
    [[ "${budget}" -le "${realmmesh_jobs_cap}" ]] || budget="${realmmesh_jobs_cap}"
    [[ "${budget}" -le "${by_memory}" ]] || budget="${by_memory}"
    echo "${budget}"
}

realmmesh_cgroup_memory_limit() {
    local cgroup_path limit=""
    cgroup_path="$(sed -n 's/^0:://p' /proc/self/cgroup 2>/dev/null | head -n 1)"
    if [[ -n "${cgroup_path}" && -r "/sys/fs/cgroup${cgroup_path}/memory.max" ]]; then
        limit="$(cat "/sys/fs/cgroup${cgroup_path}/memory.max")"
    elif [[ -r /sys/fs/cgroup/memory.max ]]; then
        limit="$(cat /sys/fs/cgroup/memory.max)"
    elif [[ -r /sys/fs/cgroup/memory/memory.limit_in_bytes ]]; then
        limit="$(cat /sys/fs/cgroup/memory/memory.limit_in_bytes)"
    fi
    if realmmesh_is_positive_integer "${limit}"; then
        echo "${limit}"
    fi
}

realmmesh_cgroup_cpu_limit() {
    local cgroup_path quota period
    cgroup_path="$(sed -n 's/^0:://p' /proc/self/cgroup 2>/dev/null | head -n 1)"
    [[ -n "${cgroup_path}" && -r "/sys/fs/cgroup${cgroup_path}/cpu.max" ]] || return 0
    read -r quota period <"/sys/fs/cgroup${cgroup_path}/cpu.max" || return 0
    if realmmesh_is_positive_integer "${quota}" &&
        realmmesh_is_positive_integer "${period}"; then
        echo $(((quota + period - 1) / period))
    fi
}

realmmesh_detect_build_resources() {
    realmmesh_detected_cpus=""
    realmmesh_detected_memory=""
    case "$(uname -s)" in
        Darwin)
            realmmesh_detected_cpus="$(sysctl -n hw.logicalcpu 2>/dev/null || true)"
            realmmesh_detected_memory="$(sysctl -n hw.memsize 2>/dev/null || true)"
            ;;
        Linux)
            realmmesh_detected_cpus="$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || true)"
            local cpu_limit
            cpu_limit="$(realmmesh_cgroup_cpu_limit)"
            if [[ -n "${cpu_limit}" && -n "${realmmesh_detected_cpus}" &&
                "${cpu_limit}" -lt "${realmmesh_detected_cpus}" ]]; then
                realmmesh_detected_cpus="${cpu_limit}"
            fi
            local mem_kib
            mem_kib="$(sed -n 's/^MemTotal:[[:space:]]*\([0-9][0-9]*\) kB$/\1/p' /proc/meminfo 2>/dev/null)"
            if realmmesh_is_positive_integer "${mem_kib}"; then
                realmmesh_detected_memory=$((mem_kib * 1024))
            fi
            local mem_limit
            mem_limit="$(realmmesh_cgroup_memory_limit)"
            if [[ -n "${mem_limit}" ]] && { [[ -z "${realmmesh_detected_memory}" ]] ||
                [[ "${mem_limit}" -lt "${realmmesh_detected_memory}" ]]; }; then
                realmmesh_detected_memory="${mem_limit}"
            fi
            ;;
    esac
    realmmesh_is_positive_integer "${realmmesh_detected_cpus}" || realmmesh_detected_cpus=""
    realmmesh_is_positive_integer "${realmmesh_detected_memory}" || realmmesh_detected_memory=""
}

realmmesh_format_gib() {
    if [[ -z "$1" ]]; then
        echo "unknown"
    else
        awk -v bytes="$1" 'BEGIN { printf "%.2f GiB", bytes / 1073741824 }'
    fi
}

realmmesh_resolve_build_jobs() {
    local explicit="$1"
    realmmesh_detect_build_resources
    local budget
    budget="$(realmmesh_compute_jobs_budget \
        "${realmmesh_detected_cpus}" "${realmmesh_detected_memory}")"

    if [[ -n "${explicit}" ]]; then
        if ! realmmesh_is_positive_integer "${explicit}"; then
            printf -- '--jobs must be a positive integer, got "%s".\n' "${explicit}" >&2
            return 1
        fi
        realmmesh_build_jobs="${explicit}"
        realmmesh_build_jobs_source="--jobs"
    elif [[ -n "${CMAKE_BUILD_PARALLEL_LEVEL:-}" ]]; then
        if ! realmmesh_is_positive_integer "${CMAKE_BUILD_PARALLEL_LEVEL}"; then
            printf 'CMAKE_BUILD_PARALLEL_LEVEL must be a positive integer, got "%s".\n' \
                "${CMAKE_BUILD_PARALLEL_LEVEL}" >&2
            return 1
        fi
        realmmesh_build_jobs="${CMAKE_BUILD_PARALLEL_LEVEL}"
        realmmesh_build_jobs_source="CMAKE_BUILD_PARALLEL_LEVEL"
    else
        realmmesh_build_jobs="${budget}"
        realmmesh_build_jobs_source="budget"
    fi
    realmmesh_build_jobs_report="build jobs: ${realmmesh_build_jobs} (from ${realmmesh_build_jobs_source}; budget ${budget} = min(${realmmesh_detected_cpus:-unknown} CPUs, ${realmmesh_jobs_cap}, memory $(realmmesh_format_gib "${realmmesh_detected_memory}")))"
}
