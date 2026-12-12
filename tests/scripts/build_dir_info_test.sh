#!/usr/bin/env bash

set -euo pipefail

source_root="$1"
cmake_bin="$2"

PATH="$(dirname "${cmake_bin}"):${PATH}"
export PATH

work_root="$(mktemp -d)"
fixture="$(cd "${work_root}" && pwd -P)/fixture"
cleanup() {
    rm -rf -- "${work_root}"
}
trap cleanup EXIT

fail() {
    printf 'FAIL: %s\n' "$*" >&2
    exit 1
}

expect_contains() {
    local haystack="$1"
    local needle="$2"
    local context="$3"
    local flat
    flat="$(printf '%s' "${haystack}" | tr -s '[:space:]' ' ')"
    if [[ "${haystack}" != *"${needle}"* && "${flat}" != *"${needle}"* ]]; then
        printf '%s\n' "${haystack}" >&2
        fail "${context}: expected output to contain '${needle}'"
    fi
}

expect_failure() {
    local context="$1"
    shift
    if last_output="$("$@" 2>&1)"; then
        printf '%s\n' "${last_output}" >&2
        fail "${context}: expected a non-zero exit"
    fi
}

expect_success() {
    local context="$1"
    shift
    if ! last_output="$("$@" 2>&1)"; then
        printf '%s\n' "${last_output}" >&2
        fail "${context}: expected success"
    fi
}

mkdir -p "${fixture}/cmake" "${fixture}/scripts/lib"
cp "${source_root}/CMakePresets.json" "${fixture}/"
cp "${source_root}/cmake/RealmMeshBuildDirInfo.cmake" \
    "${source_root}/cmake/RealmMeshNinja.cmake" "${fixture}/cmake/"
for script in build.sh build-dir.sh dev-services.sh \
    dev-all-in-one.sh lib/build-dir.sh lib/build-jobs.sh lib/dev-process.sh; do
    cp "${source_root}/scripts/${script}" "${fixture}/scripts/${script}"
done

cat >"${fixture}/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.20)
include("${CMAKE_SOURCE_DIR}/cmake/RealmMeshNinja.cmake")
realmmesh_require_ninja()
project(BuildDirInfoFixture LANGUAGES C)
include("${PROJECT_SOURCE_DIR}/cmake/RealmMeshBuildDirInfo.cmake")
realmmesh_write_build_dir_info()
realmmesh_use_ninja_link_pool()
add_library(fixture STATIC fixture.c)
enable_testing()
add_test(NAME FixtureUnit COMMAND "${CMAKE_COMMAND}" -E true)
set_tests_properties(FixtureUnit PROPERTIES LABELS unit)
EOF
printf 'int fixture_value(void) { return 1; }\n' >"${fixture}/fixture.c"

cat >"${fixture}/CMakeUserPresets.json" <<'EOF'
{
  "version": 2,
  "configurePresets": [
    {
      "name": "dev-local",
      "inherits": "dev",
      "binaryDir": "${sourceDir}/build/dev-local"
    },
    {
      "name": "dev-shared",
      "inherits": "dev",
      "binaryDir": "${sourceDir}/build/dev-ninja"
    },
    {
      "name": "dev-no-ninja",
      "inherits": "dev",
      "binaryDir": "${sourceDir}/build/dev-no-ninja",
      "cacheVariables": {
        "CMAKE_MAKE_PROGRAM": "${sourceDir}/missing/ninja"
      }
    }
  ],
  "buildPresets": [
    {
      "name": "dev-local",
      "configurePreset": "dev-local"
    }
  ],
  "testPresets": [
    {
      "name": "dev-local",
      "inherits": "dev",
      "configurePreset": "dev-local"
    }
  ]
}
EOF

cd "${fixture}"

expect_failure "unconfigured build-dir" ./scripts/build-dir.sh
expect_contains "${last_output}" "./scripts/build.sh --preset dev" \
    "unconfigured build-dir"
expect_failure "unconfigured dev-make" ./scripts/build-dir.sh --preset dev-make
expect_contains "${last_output}" "./scripts/build.sh --preset dev-make" \
    "unconfigured dev-make"
expect_failure "invalid preset name" ./scripts/build-dir.sh --preset ../dev
expect_contains "${last_output}" "Invalid preset name" "invalid preset name"
expect_failure "unknown option" ./scripts/build-dir.sh --bogus
expect_failure "unconfigured dev-services start" \
    ./scripts/dev-services.sh --preset dev-make start
expect_contains "${last_output}" "./scripts/build.sh --preset dev-make" \
    "unconfigured dev-services start"
expect_failure "unconfigured dev-all-in-one start" \
    ./scripts/dev-all-in-one.sh start --preset dev-make
expect_contains "${last_output}" "./scripts/build.sh --preset dev-make" \
    "unconfigured dev-all-in-one start"
[[ ! -e .runtime/pids/supervisor.pid && ! -e .runtime/pids/all-in-one.pid ]] ||
    fail "start must not spawn anything for an unconfigured preset"
last_output="$(./scripts/dev-services.sh status 2>&1 || true)"
expect_contains "${last_output}" "manager stopped" "dev-services status"
[[ "${last_output}" != *"--preset"* ]] ||
    fail "dev-services status must not require a build directory"
expect_success "build.sh --help" ./scripts/build.sh --help
expect_contains "${last_output}" "--preset" "build.sh --help"

expect_failure "configure without ninja" "${cmake_bin}" --preset dev-no-ninja
expect_contains "${last_output}" "--preset dev-make" "configure without ninja"
[[ ! -e build/.build-dirs/dev-no-ninja.txt ]] ||
    fail "a configure stopped for missing ninja must not record a build directory"
if grep -q '^CMAKE_GENERATOR:INTERNAL=Unix Makefiles$' build/dev-no-ninja/CMakeCache.txt 2>/dev/null; then
    fail "a missing ninja must not switch the generator to Make"
fi

mkdir -p build/dev
printf 'legacy\n' >build/dev/CMakeCache.txt
expect_success "configure dev" "${cmake_bin}" --preset dev
expect_contains "${last_output}" "realm_build_dir: preset dev -> ${fixture}/build/dev-ninja" \
    "configure dev"
[[ "$(cat build/dev/CMakeCache.txt)" == "legacy" ]] ||
    fail "configuring dev must leave the legacy build/dev untouched"
expect_contains "$(cat build/dev-ninja/realmmesh-build-dir.txt)" "generator=Ninja" "dev identity"
expect_success "configure dev-make" "${cmake_bin}" --preset dev-make
[[ "$(./scripts/build-dir.sh)" == "${fixture}/build/dev-ninja" ]] ||
    fail "default preset must resolve to build/dev-ninja"
[[ "$(./scripts/build-dir.sh --preset dev-make)" == "${fixture}/build/dev-make" ]] ||
    fail "dev-make must resolve to build/dev-make"
[[ "$(./scripts/build-dir.sh --preset=dev-make)" == "${fixture}/build/dev-make" ]] ||
    fail "--preset=NAME form must be accepted"
identity="$(cat build/dev-make/realmmesh-build-dir.txt)"
expect_contains "${identity}" "preset=dev-make" "dev-make identity"
expect_contains "${identity}" "source_dir=${fixture}" "dev-make identity"
expect_contains "${identity}" "generator=Unix Makefiles" "dev-make identity"

registry="build/.build-dirs/dev-make.txt"
touch -t 200001010000 "${registry}" build/dev-make/realmmesh-build-dir.txt
touch -t 200001010000 "${work_root}/reference"
expect_success "reconfigure dev-make" "${cmake_bin}" --preset dev-make
if [[ "${registry}" -nt "${work_root}/reference" ||
    build/dev-make/realmmesh-build-dir.txt -nt "${work_root}/reference" ]]; then
    fail "an unchanged reconfigure must not rewrite the build directory info"
fi

cp build/dev-make/realmmesh-build-dir.txt "${work_root}/identity.saved"
sed -e 's/^preset=.*/preset=dev-other/' "${work_root}/identity.saved" \
    >build/dev-make/realmmesh-build-dir.txt
expect_failure "identity mismatch" ./scripts/build-dir.sh --preset dev-make
expect_contains "${last_output}" "does not belong to preset \"dev-make\"" \
    "identity mismatch"
sed -e "s|^source_dir=.*|source_dir=${work_root}/elsewhere|" \
    "${work_root}/identity.saved" >build/dev-make/realmmesh-build-dir.txt
expect_failure "source mismatch" ./scripts/build-dir.sh --preset dev-make
expect_contains "${last_output}" "another source tree" "source mismatch"
cp "${work_root}/identity.saved" build/dev-make/realmmesh-build-dir.txt
mv build/dev-make/CMakeCache.txt "${work_root}/cache.saved"
expect_failure "missing cache" ./scripts/build-dir.sh --preset dev-make
expect_contains "${last_output}" "is not configured" "missing cache"
mv "${work_root}/cache.saved" build/dev-make/CMakeCache.txt
./scripts/build-dir.sh --preset dev-make >/dev/null ||
    fail "restored dev-make must resolve again"

expect_success "build.sh dev-local" ./scripts/build.sh --preset dev-local
[[ "$(./scripts/build-dir.sh --preset dev-local)" == "${fixture}/build/dev-local" ]] ||
    fail "dev-local must resolve to build/dev-local"
[[ -L compile_commands.json &&
    "$(readlink compile_commands.json)" == "build/dev-local/compile_commands.json" ]] ||
    fail "compile_commands.json must link to the dev-local database"
expect_success "build.sh dev-make" ./scripts/build.sh --preset=dev-make
[[ "$(readlink compile_commands.json)" == "build/dev-make/compile_commands.json" ]] ||
    fail "compile_commands.json must follow the selected preset"
rm compile_commands.json
printf '[]\n' >compile_commands.json
expect_success "build.sh keeps a regular file" ./scripts/build.sh --preset dev
[[ ! -L compile_commands.json && "$(cat compile_commands.json)" == "[]" ]] ||
    fail "build.sh must not overwrite a regular compile_commands.json"
expect_contains "${last_output}" "not a symlink" "build.sh keeps a regular file"
rm compile_commands.json
expect_failure "build.sh unknown option" ./scripts/build.sh --bogus

expect_success "configure dev-shared" "${cmake_bin}" --preset dev-shared
expect_contains "${last_output}" "previously configured by preset \"dev\"" \
    "configure dev-shared"
expect_failure "dev after dev-shared" ./scripts/build-dir.sh --preset dev
expect_contains "${last_output}" "does not belong to preset \"dev\"" \
    "dev after dev-shared"

printf 'build directory info: all checks passed\n'
