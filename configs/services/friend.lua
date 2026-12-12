return {
    friend = {
        realm_ids = { ["realm-dev-01.realm.service"] = 1 },
        max_friends = 200, max_requests = 100, max_blocklist = 200,
        requests_per_round = 64,
        request_lifetime_seconds = 604800,
        idempotency_lifetime_seconds = 86400,
        future_tolerance_seconds = 30,
    },
    logging = { service_name = "friend", metrics_listen_address = "127.0.0.1", metrics_port = 9108 },
    service_discovery = {
        instance_id = "friend-dev-01", node_id = "development-node", zone = "development",
        advertise_address = "127.0.0.1",
    },
    tick_rate = 100,
    runtime = { inbound_capacity = 256, outbound_capacity = 256,
        max_commands_per_cycle = 256, io_poll_interval_ms = 2 },
    transports = {{
        name = "friend_internal", protocol = "tls_tcp", enabled = true,
        listen_address = "127.0.0.1", listen_port = 7400,
        max_sessions = 64, max_payload_size = 32768, max_pending_output_bytes = 131072,
        handshake_timeout_ms = 3000, idle_timeout_ms = 10000,
        alpn = "realmmesh-friend/1",
        certificate_chain_file_environment = "REALMMESH_FRIEND_CERTIFICATE_FILE",
        private_key_file_environment = "REALMMESH_FRIEND_PRIVATE_KEY_FILE",
        client_ca_file_environment = "REALMMESH_SERVICE_CA_FILE",
        allowed_client_identities = { "realm-dev-01.realm.service" },
    }},
}
