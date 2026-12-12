#!/usr/bin/env bash
set -euo pipefail

realmmesh_case="${1:?test case is required}"
realmmesh_source_root="${2:?source root is required}"
realmmesh_mesh_binary="${3:?realm_mesh binary is required}"
realmmesh_tls_certificate="${4:?TLS certificate is required}"
realmmesh_tls_private_key="${5:?TLS private key is required}"
realmmesh_new_chain_test="${6:-}"
realmmesh_loadgen_binary="${7:-}"

if ! ps -o pid= -p "$$" >/dev/null 2>&1; then
    printf '%s\n' \
        'SKIP: ps is unavailable in this environment, but dev-services.sh needs it to identify service processes' >&2
    exit 77
fi

realmmesh_scratch="$(mktemp -d)"
realmmesh_test_root="${realmmesh_scratch}/RealmMesh"
realmmesh_script="${realmmesh_test_root}/scripts/dev-services.sh"

cleanup() {
    local realmmesh_status=$?
    if [[ -n "${realmmesh_loadgen_pid:-}" ]]; then
        kill -TERM "${realmmesh_loadgen_pid}" 2>/dev/null || true
        wait "${realmmesh_loadgen_pid}" 2>/dev/null || true
        cat "${realmmesh_scratch}/loadgen.log" >&2
    fi
    if [[ "${realmmesh_status}" -ne 0 &&
        -f "${realmmesh_test_root}/.runtime/logs/supervisor/console.log" ]]; then
        printf '%s\n' '--- supervisor log ---' >&2
        sed -n '1,240p' \
            "${realmmesh_test_root}/.runtime/logs/supervisor/console.log" >&2
    fi
    if [[ "${realmmesh_status}" -ne 0 &&
        -d "${realmmesh_test_root}/configs/logs" ]]; then
        printf '%s\n' '--- structured logs ---' >&2
        find "${realmmesh_test_root}/configs/logs" -maxdepth 3 -type f \
            -print -exec sed -n '1,40p' {} \; >&2
    fi
    if [[ "${realmmesh_status}" -ne 0 &&
        -d "${realmmesh_test_root}/.runtime/logs" ]]; then
        printf '%s\n' '--- service console logs ---' >&2
        find "${realmmesh_test_root}/.runtime/logs" -maxdepth 3 -type f \
            -print -exec sed -n '1,80p' {} \; >&2
    fi
    if [[ "${realmmesh_status}" -ne 0 ]]; then
        local realmmesh_debug_pid_file
        for realmmesh_debug_pid_file in \
            "${realmmesh_test_root}"/.runtime/pids/*.pid; do
            [[ -f "${realmmesh_debug_pid_file}" ]] || continue
            local realmmesh_debug_pid
            realmmesh_debug_pid="$(<"${realmmesh_debug_pid_file}")"
            ps -o pid=,ppid=,stat=,args= -p "${realmmesh_debug_pid}" >&2 || true
        done
    fi
    if [[ -f "${realmmesh_script}" ]]; then
        bash "${realmmesh_script}" stop >/dev/null 2>&1 || true
    fi
    if [[ -n "${realmmesh_starter_pid:-}" ]]; then
        kill -TERM "${realmmesh_starter_pid}" 2>/dev/null || true
        wait "${realmmesh_starter_pid}" 2>/dev/null || true
    fi
    if [[ -n "${realmmesh_etcd_pid:-}" ]]; then
        kill -CONT "${realmmesh_etcd_pid}" 2>/dev/null || true
        kill -TERM "${realmmesh_etcd_pid}" 2>/dev/null || true
        wait "${realmmesh_etcd_pid}" 2>/dev/null || true
    fi
    if [[ -n "${realmmesh_mongod_pid:-}" ]]; then
        kill -TERM "${realmmesh_mongod_pid}" 2>/dev/null || true
        wait "${realmmesh_mongod_pid}" 2>/dev/null || true
    fi
    local realmmesh_pid_file
    for realmmesh_pid_file in "${realmmesh_test_root}"/.runtime/pids/*.pid; do
        [[ -f "${realmmesh_pid_file}" ]] || continue
        local realmmesh_pid
        realmmesh_pid="$(<"${realmmesh_pid_file}")"
        if [[ "${realmmesh_pid}" =~ ^[1-9][0-9]*$ ]]; then
            kill -TERM "${realmmesh_pid}" 2>/dev/null || true
        fi
    done
    rm -rf -- "${realmmesh_scratch}"
    return "${realmmesh_status}"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkdir -p "${realmmesh_test_root}/scripts/lib" \
    "${realmmesh_test_root}/build/dev/bin" \
    "${realmmesh_test_root}/configs"
cp "${realmmesh_source_root}/scripts/dev-services.sh" "${realmmesh_script}"
cp "${realmmesh_source_root}/scripts/lib/dev-process.sh" \
    "${realmmesh_test_root}/scripts/lib/dev-process.sh"
cp "${realmmesh_source_root}/scripts/lib/build-dir.sh" \
    "${realmmesh_test_root}/scripts/lib/build-dir.sh"
cp -R "${realmmesh_source_root}/configs/common" \
    "${realmmesh_test_root}/configs/common"
cp -R "${realmmesh_source_root}/configs/services" \
    "${realmmesh_test_root}/configs/services"
cp "${realmmesh_source_root}/configs/main.config" \
    "${realmmesh_test_root}/configs/main.config"
ln -s "${realmmesh_mesh_binary}" \
    "${realmmesh_test_root}/build/dev/bin/realm_mesh"

if ! command -v setsid >/dev/null 2>&1; then
    realmmesh_detach_binary="$(dirname "${realmmesh_mesh_binary}")/realm_detach"
    if [[ ! -x "${realmmesh_detach_binary}" ]]; then
        printf 'realm_detach is required when setsid is unavailable: %s\n' \
            "${realmmesh_detach_binary}" >&2
        exit 2
    fi
    ln -s "${realmmesh_detach_binary}" \
        "${realmmesh_test_root}/build/dev/bin/realm_detach"
fi

realmmesh_build_dir_info="$(printf '%s\n' \
    "preset=dev" \
    "source_dir=${realmmesh_test_root}" \
    "binary_dir=${realmmesh_test_root}/build/dev" \
    "generator=Unix Makefiles")"
mkdir -p "${realmmesh_test_root}/build/.build-dirs"
printf '%s\n' "${realmmesh_build_dir_info}" \
    >"${realmmesh_test_root}/build/.build-dirs/dev.txt"
printf '%s\n' "${realmmesh_build_dir_info}" \
    >"${realmmesh_test_root}/build/dev/realmmesh-build-dir.txt"
: >"${realmmesh_test_root}/build/dev/CMakeCache.txt"

realmmesh_ports=()
while IFS= read -r realmmesh_port; do
    realmmesh_ports+=("${realmmesh_port}")
done < <(python3 - <<'PY'
import random
import socket

chosen = []
sockets = []
while len(chosen) < 11:
    port = random.randint(20000, 30000)
    if port in chosen:
        continue
    listener = socket.socket()
    try:
        listener.bind(("127.0.0.1", port))
    except OSError:
        continue
    chosen.append(port)
    sockets.append(listener)
for port in chosen:
    print(port)
PY
)

realmmesh_realm_port="${realmmesh_ports[0]}"
realmmesh_gateway_port="${realmmesh_ports[1]}"
realmmesh_realm_metrics_port="${realmmesh_ports[2]}"
realmmesh_gateway_metrics_port="${realmmesh_ports[3]}"
realmmesh_etcd_client_port="${realmmesh_ports[4]}"
realmmesh_etcd_peer_port="${realmmesh_ports[5]}"
realmmesh_login_verify_port="${realmmesh_ports[6]}"
realmmesh_queue_port="${realmmesh_ports[7]}"
realmmesh_login_verify_metrics_port="${realmmesh_ports[8]}"
realmmesh_queue_metrics_port="${realmmesh_ports[9]}"
realmmesh_mongod_port="${realmmesh_ports[10]}"
realmmesh_etcd_endpoint="http://127.0.0.1:${realmmesh_etcd_client_port}"

realmmesh_etcd_binary="${REALMMESH_ETCD_BINARY:-${realmmesh_source_root}/.tools/etcd-v3.6.14/etcd}"
if [[ ! -x "${realmmesh_etcd_binary}" ]]; then
    printf 'etcd is required by the gateway admission store; run ./scripts/install-etcd.sh first (looked at %s)\n' \
        "${realmmesh_etcd_binary}" >&2
    exit 2
fi
realmmesh_etcd_data_dir="${realmmesh_scratch}/etcd-data"
mkdir -p "${realmmesh_etcd_data_dir}"
"${realmmesh_etcd_binary}" \
    --name realmmesh-dev-services-test \
    --data-dir "${realmmesh_etcd_data_dir}" \
    --listen-client-urls "${realmmesh_etcd_endpoint}" \
    --advertise-client-urls "${realmmesh_etcd_endpoint}" \
    --listen-peer-urls "http://127.0.0.1:${realmmesh_etcd_peer_port}" \
    --initial-advertise-peer-urls "http://127.0.0.1:${realmmesh_etcd_peer_port}" \
    --initial-cluster "realmmesh-dev-services-test=http://127.0.0.1:${realmmesh_etcd_peer_port}" \
    --log-level error > "${realmmesh_scratch}/etcd.log" 2>&1 &
realmmesh_etcd_pid=$!

realmmesh_mongodb_root="${realmmesh_source_root}"
source "${realmmesh_source_root}/scripts/lib/mongodb-tools.sh"
if ! realmmesh_mongod_bin="$(realmmesh_mongod_binary)" ||
    ! realmmesh_mongosh_bin="$(realmmesh_mongosh_binary)"; then
    realmmesh_mongodb_install_hint >&2
    exit 2
fi
realmmesh_mongodb_database="realmmesh_test_$(python3 -c 'import uuid; print(uuid.uuid4().hex)')"
if [[ -n "${REALMMESH_TEST_MONGODB_SESSION_DIRECTORY:-}" ]]; then
    export REALMMESH_TEST_MONGODB_OWNER="${REALMMESH_TEST_MONGODB_OWNER:-${PPID}}"
    realmmesh_mongod_port="$(python3 "${realmmesh_source_root}/tests/scripts/mongodb_ctest_fixture.py" \
        member "${REALMMESH_TEST_MONGODB_SESSION_DIRECTORY}" --owner "${REALMMESH_TEST_MONGODB_OWNER}")"
    realmmesh_mongod_member="127.0.0.1:${realmmesh_mongod_port}"
else
    realmmesh_mongod_data_dir="${realmmesh_scratch}/mongod-data"
    mkdir -p "${realmmesh_mongod_data_dir}"
    "${realmmesh_mongod_bin}" \
        --replSet rs0 \
        --bind_ip 127.0.0.1 \
        --port "${realmmesh_mongod_port}" \
        --dbpath "${realmmesh_mongod_data_dir}" \
        --logpath "${realmmesh_scratch}/mongod.log" \
        --nounixsocket \
        --wiredTigerCacheSizeGB 0.25 > /dev/null 2>&1 &
    realmmesh_mongod_pid=$!
    realmmesh_mongod_member="127.0.0.1:${realmmesh_mongod_port}"
fi
realmmesh_etcd_probe_body="$(python3 - <<'PY'
import base64
import json

print(json.dumps({
    "key": base64.b64encode(b"/realmmesh/test/readiness").decode(),
    "value": base64.b64encode(b"1").decode(),
}))
PY
)"
realmmesh_etcd_ready=0
for _ in {1..20}; do
    if curl --silent --fail --connect-timeout 0.3 --max-time 0.5 \
        --header 'Content-Type: application/json' \
        --request POST --data "${realmmesh_etcd_probe_body}" \
        "${realmmesh_etcd_endpoint}/v3/kv/put" > /dev/null; then
        realmmesh_etcd_ready=1
        break
    fi
    sleep 0.25
done
if [[ "${realmmesh_etcd_ready}" -ne 1 ]]; then
    printf 'etcd did not accept writes; see %s\n' \
        "${realmmesh_scratch}/etcd.log" >&2
    exit 1
fi
initialize_test_mongodb() {
    if [[ -n "${REALMMESH_TEST_MONGODB_INITIALIZER:-}" ]]; then
        "${REALMMESH_TEST_MONGODB_INITIALIZER}" "${realmmesh_mongod_member}" 30000
    else
        "${realmmesh_source_root}/scripts/mongodb-init-replset.sh" \
            "${realmmesh_mongosh_bin}" "${realmmesh_mongod_member}"
    fi
}
if ! initialize_test_mongodb; then
    printf 'mongod did not become the rs0 primary; see %s\n' \
        "${realmmesh_scratch}/mongod.log" >&2
    exit 1
fi

player_data_eval() {
    "${realmmesh_mongosh_bin}" --quiet --norc \
        "mongodb://${realmmesh_mongod_member}/${realmmesh_mongodb_database}?replicaSet=rs0" \
        --eval "$1"
}

etcd_range_body() {
    python3 - "$1" <<'PY'
import base64
import json
import sys

print(json.dumps({"key": base64.b64encode(sys.argv[1].encode()).decode()}))
PY
}
realmmesh_gateway_budget_range_body="$(etcd_range_body \
    /realmmesh/budgets/service/gateway/gateway-dev-01/budget)"
realmmesh_realm_budget_range_body="$(etcd_range_body \
    /realmmesh/budgets/service/realm/realm-dev-01/budget)"
realmmesh_queue_registration_range_body="$(etcd_range_body \
    /realmmesh/services/queue/queue-dev-01)"
realmmesh_login_verify_registration_range_body="$(etcd_range_body \
    /realmmesh/services/login_verify/login-verify-dev-01)"

rewrite_config() {
    local realmmesh_config_file="$1"
    shift
    sed "$@" "${realmmesh_config_file}" > "${realmmesh_config_file}.tmp"
    mv "${realmmesh_config_file}.tmp" "${realmmesh_config_file}"
}

rewrite_config "${realmmesh_test_root}/configs/services/realm.lua" \
    -e "s/listen_port = 7100/listen_port = ${realmmesh_realm_port}/" \
    -e "s/metrics_port = 9102/metrics_port = ${realmmesh_realm_metrics_port}/"
rewrite_config "${realmmesh_test_root}/configs/services/gateway.lua" \
    -e "s/listen_port = 8000/listen_port = ${realmmesh_gateway_port}/g" \
    -e "s/downstream_port = 7100/downstream_port = ${realmmesh_realm_port}/" \
    -e "s/metrics_port = 9103/metrics_port = ${realmmesh_gateway_metrics_port}/"
rewrite_config "${realmmesh_test_root}/configs/services/login_verify.lua" \
    -e "s/listen_port = 0/listen_port = ${realmmesh_login_verify_port}/" \
    -e "s/metrics_port = 9104/metrics_port = ${realmmesh_login_verify_metrics_port}/"
rewrite_config "${realmmesh_test_root}/configs/services/queue.lua" \
    -e "s/listen_port = 0/listen_port = ${realmmesh_queue_port}/" \
    -e "s/metrics_port = 9105/metrics_port = ${realmmesh_queue_metrics_port}/"

rewrite_config "${realmmesh_test_root}/configs/common/discovery.lua" \
    -e "s|endpoint = \"http://127.0.0.1:2379\"|endpoint = \"${realmmesh_etcd_endpoint}\"|"
if [[ "${realmmesh_case}" == four_process_* ]]; then
    rewrite_config "${realmmesh_test_root}/configs/common/discovery.lua" \
        -e "s/enabled = false/enabled = true/"
fi
rewrite_config "${realmmesh_test_root}/configs/services/queue.lua" \
    -e "s|etcd_endpoint = \"http://127.0.0.1:2379\"|etcd_endpoint = \"${realmmesh_etcd_endpoint}\"|"
grep -q "endpoint = \"${realmmesh_etcd_endpoint}\"" \
    "${realmmesh_test_root}/configs/common/discovery.lua" || {
    printf 'failed to point service discovery at the test etcd\n' >&2
    exit 1
}
grep -q "etcd_endpoint = \"${realmmesh_etcd_endpoint}\"" \
    "${realmmesh_test_root}/configs/services/queue.lua" || {
    printf 'failed to point the queue store at the test etcd\n' >&2
    exit 1
}
unset REALMMESH_MONGODB_URI
rewrite_config "${realmmesh_test_root}/configs/common/player_data.lua" \
    -e "s|mongodb://127.0.0.1:27017/|mongodb://${realmmesh_mongod_member}/|" \
    -e "s/database = \"realmmesh\"/database = \"${realmmesh_mongodb_database}\"/" \
    -e '/uri_environment[[:space:]]*=/d'
grep -q "uri = \"mongodb://${realmmesh_mongod_member}/?replicaSet=rs0\"" \
    "${realmmesh_test_root}/configs/common/player_data.lua" || {
    printf 'failed to point player data at the test mongod\n' >&2
    exit 1
}
grep -q "database = \"${realmmesh_mongodb_database}\"" \
    "${realmmesh_test_root}/configs/common/player_data.lua" || {
    printf 'failed to isolate the test player database\n' >&2
    exit 1
}
if grep -q 'uri_environment' "${realmmesh_test_root}/configs/common/player_data.lua"; then
    printf 'failed to detach player data from the private URI override\n' >&2
    exit 1
fi

export REALMMESH_TLS_CERTIFICATE_FILE="${realmmesh_tls_certificate}"
export REALMMESH_TLS_PRIVATE_KEY_FILE="${realmmesh_tls_private_key}"
export REALMMESH_SESSION_TICKET_KEY="0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20"
export REALMMESH_IDENTITY_KEY_SEED="9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
export REALMMESH_QUEUE_NUMBER_KEY_SEED="4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"
export REALMMESH_ADMISSION_GRANT_KEY_SEED="0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
export REALMMESH_ADMISSION_GRANT_PUBLIC_KEY="207a067892821e25d770f1fba0c47c11ff4b813e54162ece9eb839e076231ab6"
export REALMMESH_ADMISSION_CONSUMPTION_DIGEST_KEY="fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
export REALMMESH_REALM_METRICS_URL="http://127.0.0.1:${realmmesh_realm_metrics_port}/metrics"
export REALMMESH_GATEWAY_METRICS_URL="http://127.0.0.1:${realmmesh_gateway_metrics_port}/metrics"

write_acceptance_accounts() {
    local realmmesh_count="${1:-1}"
    local realmmesh_index
    {
        printf 'return { accounts = {\n'
        for ((realmmesh_index = 0; realmmesh_index < realmmesh_count; ++realmmesh_index)); do
            printf '    { account = "robot-%d", credential = "loadgen-credential", whitelisted = true },\n' \
                "${realmmesh_index}"
        done
        printf '} }\n'
    } > "${realmmesh_test_root}/configs/common/accounts.lua"
}

standalone_pid_file() {
    printf '%s\n' "${realmmesh_test_root}/.runtime/pids/$1.pid"
}

start_standalone_service() {
    local realmmesh_service="$1"
    shift
    local realmmesh_pid_file
    realmmesh_pid_file="$(standalone_pid_file "${realmmesh_service}")"
    local realmmesh_log_dir="${realmmesh_test_root}/.runtime/logs/${realmmesh_service}"
    mkdir -p "$(dirname "${realmmesh_pid_file}")" "${realmmesh_log_dir}"
    (
        cd "${realmmesh_test_root}"
        exec "${realmmesh_mesh_binary}" \
            --config "${realmmesh_test_root}/configs" \
            --service "${realmmesh_service}" "$@"
    ) >> "${realmmesh_log_dir}/console.log" 2>&1 &
    printf '%s\n' "$!" > "${realmmesh_pid_file}"
}

stop_standalone_service() {
    local realmmesh_service="$1"
    local realmmesh_pid_file
    realmmesh_pid_file="$(standalone_pid_file "${realmmesh_service}")"
    [[ -f "${realmmesh_pid_file}" ]] || return 0
    local realmmesh_pid
    realmmesh_pid="$(<"${realmmesh_pid_file}")"
    kill -TERM "${realmmesh_pid}" 2>/dev/null || true
    (
        sleep 5
        kill -KILL "${realmmesh_pid}" 2>/dev/null || true
    ) &
    local realmmesh_shutdown_watchdog=$!
    wait "${realmmesh_pid}" 2>/dev/null || true
    kill -TERM "${realmmesh_shutdown_watchdog}" 2>/dev/null || true
    wait "${realmmesh_shutdown_watchdog}" 2>/dev/null || true
    rm -f -- "${realmmesh_pid_file}"
}

crash_standalone_service() {
    local realmmesh_service="$1"
    local realmmesh_pid_file
    realmmesh_pid_file="$(standalone_pid_file "${realmmesh_service}")"
    [[ -f "${realmmesh_pid_file}" ]]
    local realmmesh_pid
    realmmesh_pid="$(<"${realmmesh_pid_file}")"
    kill -KILL "${realmmesh_pid}"
    wait "${realmmesh_pid}" 2>/dev/null || true
    rm -f -- "${realmmesh_pid_file}"
}

service_metrics_port() {
    case "$1" in
        login_verify) printf '%s\n' "${realmmesh_login_verify_metrics_port}" ;;
        queue) printf '%s\n' "${realmmesh_queue_metrics_port}" ;;
        realm) printf '%s\n' "${realmmesh_realm_metrics_port}" ;;
        gateway) printf '%s\n' "${realmmesh_gateway_metrics_port}" ;;
    esac
}

wait_for_standalone_ready() {
    local realmmesh_service="$1"
    local realmmesh_metrics_port
    realmmesh_metrics_port="$(service_metrics_port "${realmmesh_service}")"
    local realmmesh_attempt
    for realmmesh_attempt in {1..150}; do
        if curl --silent --fail --connect-timeout 0.1 --max-time 0.2 \
            "http://127.0.0.1:${realmmesh_metrics_port}/metrics" 2>/dev/null |
            grep -Eq \
                "^realmmesh_service_ready\\{service_name=\"${realmmesh_service}\",service_instance=\"[^\"]+\"\\} 1$"; then
            return 0
        fi
        sleep 0.1
    done
    printf '%s did not become ready\n' "${realmmesh_service}" >&2
    return 1
}

wait_for_standalone_unready() {
    local realmmesh_service="$1"
    local realmmesh_metrics_port
    realmmesh_metrics_port="$(service_metrics_port "${realmmesh_service}")"
    local realmmesh_attempt
    for realmmesh_attempt in {1..100}; do
        if ! curl --silent --fail --connect-timeout 0.1 --max-time 0.2 \
            "http://127.0.0.1:${realmmesh_metrics_port}/metrics" 2>/dev/null |
            grep -Eq \
                "^realmmesh_service_ready\\{service_name=\"${realmmesh_service}\",service_instance=\"[^\"]+\"\\} 1$"; then
            return 0
        fi
        sleep 0.1
    done
    printf '%s stayed ready after dependency outage\n' \
        "${realmmesh_service}" >&2
    return 1
}

wait_for_etcd_key_state() {
    local realmmesh_range_body="$1"
    local realmmesh_expected_state="$2"
    local realmmesh_attempt
    for realmmesh_attempt in {1..100}; do
        local realmmesh_range_response
        if realmmesh_range_response="$(
            curl --silent --fail --connect-timeout 0.1 --max-time 0.2 \
                --header 'Content-Type: application/json' \
                --request POST --data "${realmmesh_range_body}" \
                "${realmmesh_etcd_endpoint}/v3/kv/range" 2>/dev/null
        )"; then
            local realmmesh_key_state="absent"
            if grep -Eq '"count":"?[1-9][0-9]*"?' \
                <<<"${realmmesh_range_response}"; then
                realmmesh_key_state="present"
            fi
            if [[ "${realmmesh_key_state}" == "${realmmesh_expected_state}" ]]; then
                return 0
            fi
        fi
        sleep 0.1
    done
    printf 'etcd key did not become %s\n' "${realmmesh_expected_state}" >&2
    return 1
}

queue_released_number() {
    curl --silent --fail --connect-timeout 0.1 --max-time 0.2 \
        "http://127.0.0.1:${realmmesh_queue_metrics_port}/metrics" |
        awk '$1 == "released_number" { print int($2); found = 1 }
             END { if (!found) exit 1 }'
}

start_four_services() {
    write_acceptance_accounts
    local realmmesh_service
    for realmmesh_service in login_verify queue realm gateway; do
        start_standalone_service "${realmmesh_service}"
    done
    for realmmesh_service in login_verify realm gateway queue; do
        wait_for_standalone_ready "${realmmesh_service}"
    done
}

realmmesh_full_login=(
    "${realmmesh_loadgen_binary}" --phase full --poll-interval-ms 50
    --login-verify "127.0.0.1:${realmmesh_login_verify_port}"
    --queue "127.0.0.1:${realmmesh_queue_port}"
    --gateway "127.0.0.1:${realmmesh_gateway_port}"
    --account-prefix robot --credential loadgen-credential
)

run_full_login() {
    "${realmmesh_full_login[@]}" --robots 1 --concurrency 1 --duration 8
}

expect_full_login_failure() {
    if run_full_login; then
        printf 'Full Login Chain unexpectedly succeeded during injected failure\n' >&2
        return 1
    fi
}

print_acceptance_runtime() {
    printf 'acceptance_runtime login_verify=127.0.0.1:%s queue=127.0.0.1:%s gateway=127.0.0.1:%s realm=127.0.0.1:%s etcd=%s mongodb=%s\n' \
        "${realmmesh_login_verify_port}" \
        "${realmmesh_queue_port}" \
        "${realmmesh_gateway_port}" \
        "${realmmesh_realm_port}" \
        "${realmmesh_etcd_endpoint}" \
        "${realmmesh_mongod_member}"
    if command -v shasum >/dev/null 2>&1; then
        (cd "${realmmesh_test_root}" && shasum -a 256 \
            configs/main.config configs/common/discovery.lua \
            configs/common/accounts.lua configs/common/player_data.lua \
            configs/services/login_verify.lua \
            configs/services/queue.lua configs/services/gateway.lua \
            configs/services/realm.lua) |
            sed 's/^/acceptance_runtime_config /'
    else
        (cd "${realmmesh_test_root}" && sha256sum \
            configs/main.config configs/common/discovery.lua \
            configs/common/accounts.lua configs/common/player_data.lua \
            configs/services/login_verify.lua \
            configs/services/queue.lua configs/services/gateway.lua \
            configs/services/realm.lua) |
            sed 's/^/acceptance_runtime_config /'
    fi
}

case "${realmmesh_case}" in
    tick_rate_controls_frame_budget)
        # 解析应先于配置加载；参数被意外接受时，缺失的配置也能让进程及时退出。
        expect_invalid_tick_rate() {
            local status=0
            "${realmmesh_mesh_binary}" --config "${realmmesh_scratch}/missing" \
                --tick-rate "$@" >/dev/null 2>&1 || status=$?
            if [[ "${status}" -ne 2 ]]; then
                printf 'expected exit 2 for --tick-rate [%s], got %s\n' "$*" "${status}" >&2
                return 1
            fi
        }
        expect_invalid_tick_rate
        for value in '' 0 -1 1001 100Hz; do
            expect_invalid_tick_rate "${value}"
        done

        expect_frame_budget() {
            local service="$1" expected="$2" port attempt
            port="$(service_metrics_port "${service}")"
            for attempt in {1..100}; do
                if curl --silent --fail --connect-timeout 0.1 --max-time 0.2 \
                    "http://127.0.0.1:${port}/metrics" 2>/dev/null |
                    awk -v expected="${expected}" '$1=="frame_budget_seconds" && $2==expected { found=1 } END { exit !found }'; then
                    return 0
                fi
                sleep .1
            done
            printf '%s did not report a frame budget of %s seconds\n' "${service}" "${expected}" >&2
            return 1
        }
        start_standalone_service realm
        start_standalone_service login_verify --tick-rate 100
        expect_frame_budget realm 0.05
        expect_frame_budget login_verify 0.01
        stop_standalone_service login_verify
        stop_standalone_service realm
        ;;
    start_uses_supervisor)
        bash "${realmmesh_script}" start
        realmmesh_supervisor_pid_file="${realmmesh_test_root}/.runtime/pids/supervisor.pid"
        [[ -s "${realmmesh_supervisor_pid_file}" ]]
        realmmesh_supervisor_pid="$(<"${realmmesh_supervisor_pid_file}")"
        kill -0 "${realmmesh_supervisor_pid}"
        ;;
    unready_realm_blocks_dependents)
        export REALMMESH_REALM_METRICS_URL="http://127.0.0.1:1/metrics"
        export REALMMESH_STARTUP_TIMEOUT_SECONDS=1
        if bash "${realmmesh_script}" start; then
            printf 'start unexpectedly succeeded with an unready Realm\n' >&2
            exit 1
        fi
        [[ ! -f "${realmmesh_test_root}/.runtime/pids/realm.pid" ]]
        [[ ! -f "${realmmesh_test_root}/.runtime/pids/gateway.pid" ]]
        ;;
    child_failure_stops_group)
        bash "${realmmesh_script}" start
        realmmesh_supervisor_pid="$(<"${realmmesh_test_root}/.runtime/pids/supervisor.pid")"
        realmmesh_realm_pid="$(<"${realmmesh_test_root}/.runtime/pids/realm.pid")"
        realmmesh_gateway_pid="$(<"${realmmesh_test_root}/.runtime/pids/gateway.pid")"

        kill -KILL "${realmmesh_realm_pid}"
        for realmmesh_attempt in {1..100}; do
            if ! kill -0 "${realmmesh_supervisor_pid}" 2>/dev/null &&
                ! kill -0 "${realmmesh_realm_pid}" 2>/dev/null &&
                ! kill -0 "${realmmesh_gateway_pid}" 2>/dev/null; then
                exit 0
            fi
            sleep 0.1
        done
        printf 'service group survived a Realm process failure\n' >&2
        exit 1
        ;;
    stop_is_reverse_ordered|stop_during_process_checks|stop_after_interrupted_worker_wait|stop_during_startup)
        if [[ "${realmmesh_case}" == stop_after_interrupted_worker_wait ]]; then
            export REALMMESH_TEST_WAIT_MARKER="${realmmesh_scratch}/interrupted-wait"
            export BASH_ENV="${realmmesh_scratch}/wait-interruption.sh"
            cat > "${BASH_ENV}" <<'BASH'
realmmesh_test_wait_calls=0
realmmesh_test_manager_wait=0
case " $* " in
    *" supervise "*) realmmesh_test_manager_wait=1 ;;
esac
realmmesh_test_interrupt_wait() {
    if [[ "${realmmesh_test_manager_wait}" -eq 1 && "${BASH_SUBSHELL}" -eq 0 ]]; then
        realmmesh_test_wait_calls=$((realmmesh_test_wait_calls + 1))
        if [[ "${realmmesh_test_wait_calls}" -eq 2 ]]; then
            printf '%s\n' interrupted > "${REALMMESH_TEST_WAIT_MARKER}"
            return 143
        fi
    fi
    return 0
}
shopt -s expand_aliases
alias wait='realmmesh_test_interrupt_wait && wait'
BASH
        fi
        if [[ "${realmmesh_case}" == stop_during_startup ]]; then
            export REALMMESH_REALM_METRICS_URL="http://127.0.0.1:1/metrics"
            export REALMMESH_STARTUP_TIMEOUT_SECONDS=10
            bash "${realmmesh_script}" start > "${realmmesh_scratch}/start.log" 2>&1 &
            realmmesh_starter_pid=$!
            for realmmesh_attempt in {1..50}; do
                [[ -s "${realmmesh_test_root}/.runtime/pids/realm.pid" ]] && break
                sleep 0.1
            done
        else
            bash "${realmmesh_script}" start
        fi
        realmmesh_supervisor_pid="$(<"${realmmesh_test_root}/.runtime/pids/supervisor.pid")"
        realmmesh_realm_pid="$(<"${realmmesh_test_root}/.runtime/pids/realm.pid")"
        realmmesh_gateway_pid=""
        if [[ "${realmmesh_case}" != stop_during_startup ]]; then
            realmmesh_gateway_pid="$(<"${realmmesh_test_root}/.runtime/pids/gateway.pid")"
        fi
        realmmesh_worker_pids="$(ps -axo pid=,ppid= | awk -v parent="${realmmesh_supervisor_pid}" '$2 == parent {print $1}')"
        if [[ "${realmmesh_case}" == stop_during_process_checks ]]; then
            python3 - "${realmmesh_supervisor_pid}" <<'PY'
import os
import signal
import sys
import time

pid = int(sys.argv[1])
deadline = time.monotonic() + 2
while time.monotonic() < deadline:
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        break
    time.sleep(0.0001)
PY
        fi
        bash "${realmmesh_script}" stop >/dev/null
        if [[ "${realmmesh_case}" == stop_after_interrupted_worker_wait ]]; then
            [[ -s "${REALMMESH_TEST_WAIT_MARKER}" ]]
        fi
        realmmesh_supervisor_log="${realmmesh_test_root}/.runtime/logs/supervisor/console.log"
        if [[ "${realmmesh_case}" == stop_during_startup ]]; then
            if wait "${realmmesh_starter_pid}"; then
                printf 'start unexpectedly succeeded after cancellation\n' >&2
                exit 1
            fi
            realmmesh_starter_pid=""
            grep -q '^Stopping realm$' "${realmmesh_supervisor_log}"
            if grep -q '^Stopping gateway$' "${realmmesh_supervisor_log}"; then
                printf 'Gateway started while Realm was unready\n' >&2
                exit 1
            fi
        else
            realmmesh_gateway_line="$(grep -n '^Stopping gateway$' "${realmmesh_supervisor_log}" | tail -1 | cut -d: -f1)"
            realmmesh_realm_line="$(grep -n '^Stopping realm$' "${realmmesh_supervisor_log}" | tail -1 | cut -d: -f1)"
            [[ "${realmmesh_gateway_line}" -lt "${realmmesh_realm_line}" ]]
        fi
        if grep -Eq 'trap:|unexpected EOF' "${realmmesh_supervisor_log}"; then
            printf 'Supervisor logged a signal trap parsing error\n' >&2
            exit 1
        fi
        for realmmesh_pid in "${realmmesh_supervisor_pid}" \
            "${realmmesh_gateway_pid}" "${realmmesh_realm_pid}" \
            ${realmmesh_worker_pids}; do
            [[ -n "${realmmesh_pid}" ]] || continue
            if kill -0 "${realmmesh_pid}" 2>/dev/null; then
                printf 'process %s survived stop\n' "${realmmesh_pid}" >&2
                exit 1
            fi
        done
        [[ ! -f "${realmmesh_test_root}/.runtime/supervisor.state" ]]
        [[ ! -f "${realmmesh_test_root}/.runtime/supervisor.shutdown" ]]
        [[ ! -f "${realmmesh_test_root}/.runtime/pids/supervisor.pid" ]]
        [[ ! -f "${realmmesh_test_root}/.runtime/pids/gateway.pid" ]]
        [[ ! -f "${realmmesh_test_root}/.runtime/pids/realm.pid" ]]
        ;;
    commands_manage_service_group)
        bash "${realmmesh_script}" start
        realmmesh_status_output="$(bash "${realmmesh_script}" status)"
        grep -Eq '^manager +running' <<< "${realmmesh_status_output}"
        grep -Eq '^gateway +running' <<< "${realmmesh_status_output}"
        grep -Eq '^realm +running' <<< "${realmmesh_status_output}"

        realmmesh_old_supervisor="$(<"${realmmesh_test_root}/.runtime/pids/supervisor.pid")"
        bash "${realmmesh_script}" restart >/dev/null
        realmmesh_new_supervisor="$(<"${realmmesh_test_root}/.runtime/pids/supervisor.pid")"
        [[ "${realmmesh_new_supervisor}" != "${realmmesh_old_supervisor}" ]]
        bash "${realmmesh_script}" status >/dev/null

        bash "${realmmesh_script}" stop >/dev/null
        if bash "${realmmesh_script}" status >/dev/null; then
            printf 'status unexpectedly succeeded after stop\n' >&2
            exit 1
        fi
        ;;
    new_chain_flow_uses_service_group)
        [[ -x "${realmmesh_new_chain_test}" ]]
        bash "${realmmesh_script}" start
        REALMMESH_NEW_CHAIN_EXTERNAL=1 \
        REALMMESH_NEW_CHAIN_CONFIG_ROOT="${realmmesh_test_root}/configs" \
        REALMMESH_NEW_CHAIN_REALM_PORT="${realmmesh_realm_port}" \
        REALMMESH_NEW_CHAIN_GATEWAY_PORT="${realmmesh_gateway_port}" \
            "${realmmesh_new_chain_test}" \
            --gtest_filter=NewChainFlowTest.AttachesToGatewayAndEntersRealm
        bash "${realmmesh_script}" stop >/dev/null
        ;;
    four_process_release_step|four_process_release_gateway|four_process_release_realm)
        realmmesh_robots=10
        write_acceptance_accounts "${realmmesh_robots}"
        case "${realmmesh_case}" in
            four_process_release_step)
                rewrite_config "${realmmesh_test_root}/configs/services/queue.lua" \
                    -e 's/release_step = 3000/release_step = 3/'
                realmmesh_batch=3
                ;;
            four_process_release_gateway)
                rewrite_config "${realmmesh_test_root}/configs/services/gateway.lua" \
                    -e 's/pipeline_fetch_capacity = 1000/pipeline_fetch_capacity = 4/'
                realmmesh_batch=4
                ;;
            four_process_release_realm)
                rewrite_config "${realmmesh_test_root}/configs/services/realm.lua" \
                    -e 's/max_sessions = 10000/max_sessions = 5/'
                realmmesh_batch=5
                ;;
        esac
        for realmmesh_service in login_verify queue realm; do
            start_standalone_service "${realmmesh_service}"
            wait_for_standalone_ready "${realmmesh_service}"
        done
        wait_for_etcd_key_state "${realmmesh_realm_budget_range_body}" present
        "${realmmesh_full_login[@]}" --robots "${realmmesh_robots}" \
            --concurrency "${realmmesh_robots}" --duration 40 \
            > "${realmmesh_scratch}/loadgen.log" 2>&1 &
        realmmesh_loadgen_pid=$!
        realmmesh_probe=(python3 "${realmmesh_source_root}/tests/scripts/login_release.py"
            "${realmmesh_queue_metrics_port}" "${realmmesh_robots}")
        "${realmmesh_probe[@]}" 0
        start_standalone_service gateway
        "${realmmesh_probe[@]}" "${realmmesh_batch}"
        wait "${realmmesh_loadgen_pid}"
        realmmesh_loadgen_pid=""
        cat "${realmmesh_scratch}/loadgen.log"
        grep -q "^robots: ${realmmesh_robots}  completed: ${realmmesh_robots}$" \
            "${realmmesh_scratch}/loadgen.log"
        for realmmesh_phase in verify tickets attach handoff realm; do
            grep -q "^${realmmesh_phase}: attempts=${realmmesh_robots} failures=0 " \
                "${realmmesh_scratch}/loadgen.log"
        done
        grep -Eq '^poll: attempts=[1-9][0-9]* failures=0 ' "${realmmesh_scratch}/loadgen.log"
        ;;
    four_process_full_repeats)
        [[ -x "${realmmesh_loadgen_binary}" ]]
        start_four_services
        print_acceptance_runtime
        realmmesh_repeat_count="${REALMMESH_ACCEPTANCE_REPEATS:-3}"
        [[ "${realmmesh_repeat_count}" =~ ^[1-9][0-9]*$ ]]
        for ((realmmesh_repeat = 0;
             realmmesh_repeat < realmmesh_repeat_count;
             ++realmmesh_repeat)); do
            run_full_login
        done
        ;;
    four_process_failure_recovery)
        [[ -x "${realmmesh_loadgen_binary}" ]]
        start_four_services

        wait_for_etcd_key_state \
            "${realmmesh_gateway_budget_range_body}" present
        realmmesh_recovery_started="${SECONDS}"
        crash_standalone_service gateway
        wait_for_etcd_key_state \
            "${realmmesh_gateway_budget_range_body}" absent
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault gateway_budget_removal elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"
        expect_full_login_failure
        realmmesh_recovery_started="${SECONDS}"
        start_standalone_service gateway
        wait_for_standalone_ready gateway
        wait_for_etcd_key_state \
            "${realmmesh_gateway_budget_range_body}" present
        run_full_login
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault gateway_budget_restore elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"

        wait_for_etcd_key_state \
            "${realmmesh_realm_budget_range_body}" present
        realmmesh_recovery_started="${SECONDS}"
        stop_standalone_service realm
        wait_for_etcd_key_state \
            "${realmmesh_realm_budget_range_body}" absent
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault realm_budget_removal elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"
        expect_full_login_failure
        realmmesh_recovery_started="${SECONDS}"
        start_standalone_service realm
        wait_for_standalone_ready realm
        wait_for_etcd_key_state \
            "${realmmesh_realm_budget_range_body}" present
        wait_for_standalone_ready gateway
        run_full_login
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault realm_budget_restore elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"

        crash_standalone_service login_verify
        wait_for_etcd_key_state \
            "${realmmesh_login_verify_registration_range_body}" absent
        start_standalone_service login_verify
        wait_for_standalone_ready login_verify
        run_full_login
        [[ "$(player_data_eval \
            'print(db.accounts.countDocuments({account_name: "robot-0"}))')" == 1 ]]
        printf 'acceptance_data player_data_restart source=mongodb database=%s restarted=gateway,realm,login_verify result=PASS\n' \
            "${realmmesh_mongodb_database}"

        realmmesh_released_before="$(queue_released_number)"
        [[ "${realmmesh_released_before}" =~ ^[0-9]+$ ]]
        [[ "${realmmesh_released_before}" -gt 0 ]]
        realmmesh_recovery_started="${SECONDS}"
        crash_standalone_service queue
        wait_for_etcd_key_state \
            "${realmmesh_queue_registration_range_body}" absent
        start_standalone_service queue
        wait_for_standalone_ready queue
        realmmesh_released_after="$(queue_released_number)"
        [[ "${realmmesh_released_after}" =~ ^[0-9]+$ ]]
        [[ "${realmmesh_released_after}" -ge "${realmmesh_released_before}" ]]
        printf 'acceptance_fault queue_released_number before=%s after=%s result=PASS\n' \
            "${realmmesh_released_before}" "${realmmesh_released_after}"
        run_full_login
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 30 ]]
        printf 'acceptance_fault queue_cold_restart elapsed_s=%s threshold_s=30 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"

        realmmesh_recovery_started="${SECONDS}"
        kill -STOP "${realmmesh_etcd_pid}"
        wait_for_standalone_unready gateway
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault etcd_outage_unready elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"
        expect_full_login_failure
        realmmesh_recovery_started="${SECONDS}"
        kill -CONT "${realmmesh_etcd_pid}"
        realmmesh_etcd_ready=0
        for _ in {1..40}; do
            if curl --silent --fail --connect-timeout 0.3 --max-time 0.5 \
                --header 'Content-Type: application/json' \
                --request POST --data "${realmmesh_etcd_probe_body}" \
                "${realmmesh_etcd_endpoint}/v3/kv/put" >/dev/null; then
                realmmesh_etcd_ready=1
                break
            fi
            sleep 0.25
        done
        [[ "${realmmesh_etcd_ready}" -eq 1 ]]
        wait_for_standalone_ready gateway
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 10 ]]
        printf 'acceptance_fault etcd_recovery elapsed_s=%s threshold_s=10 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"
        realmmesh_recovery_started="${SECONDS}"
        stop_standalone_service queue
        start_standalone_service queue
        wait_for_standalone_ready queue
        run_full_login
        realmmesh_recovery_elapsed="$((SECONDS - realmmesh_recovery_started))"
        [[ "${realmmesh_recovery_elapsed}" -le 30 ]]
        printf 'acceptance_fault queue_authoritative_recovery elapsed_s=%s threshold_s=30 result=PASS\n' \
            "${realmmesh_recovery_elapsed}"
        ;;
    *)
        printf 'Unknown test case: %s\n' "${realmmesh_case}" >&2
        exit 2
        ;;
esac
