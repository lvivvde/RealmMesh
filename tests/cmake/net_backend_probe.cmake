cmake_minimum_required(VERSION 3.20)

include("${REALM_MESH_PROBE_MODULE}")

realm_mesh_select_net_backend(
    "${REALM_MESH_PROBE_SYSTEM}"
    "${REALM_MESH_PROBE_REQUESTED}"
    REALM_MESH_PROBE_BACKEND
)

file(WRITE "${REALM_MESH_PROBE_RESULT}" "${REALM_MESH_PROBE_BACKEND}\n")
