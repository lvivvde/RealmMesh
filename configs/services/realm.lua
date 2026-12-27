local enable_friends = false

return {
    logging = {
        service_name = "realm",
        metrics_listen_address = "127.0.0.1",
        metrics_port = 9102,
    },
    service_discovery = {
        instance_id = "realm-dev-01",
        node_id = "development-node",
        zone = "development",
        advertise_address = "127.0.0.1",
    },
    realm = {
        training_rule_file = "services/realm/training.lua",
        scene = {
            enabled = false,
            dynamic = false,
            host = "127.0.0.1", port = 7200,
            instance_id = "scene-dev-01", server_identity = "scene-dev-01.scene.service",
            ca_file_environment = "REALMMESH_SERVICE_CA_FILE",
            certificate_file_environment = "REALMMESH_REALM_CERTIFICATE_FILE",
            private_key_file_environment = "REALMMESH_REALM_PRIVATE_KEY_FILE",
            -- 显式启用第二分片；服务端决定转场落点。
            targets = {}, -- { { shard_id = 2, host = "127.0.0.1", port = 7201,
            -- instance_id = "scene-dev-02", server_identity = "scene-dev-02.scene.service", entry_x = 0, entry_y = 0 } }
        },
        -- Chat 独立 IO；默认拓扑不依赖 Chat。
        chat = {
            enabled = false,
            ca_file_environment = "REALMMESH_SERVICE_CA_FILE",
            certificate_file_environment = "REALMMESH_REALM_CERTIFICATE_FILE",
            private_key_file_environment = "REALMMESH_REALM_PRIVATE_KEY_FILE",
            targets = { { instance_id = "chat-dev-01",
                server_identity = "chat-dev-01.chat.service",
                host = "127.0.0.1", port = 7300, channels = {0, 1, 2} } },
        },
        friends = {
            enabled = enable_friends,
            ca_file_environment = "REALMMESH_SERVICE_CA_FILE",
            certificate_file_environment = "REALMMESH_REALM_CERTIFICATE_FILE",
            private_key_file_environment = "REALMMESH_REALM_PRIVATE_KEY_FILE",
            server_identities = { ["friend-dev-01"] = "friend-dev-01.friend.service" },
        },
        data_workers = 4,
        data_request_timeout_ms = 6000,
        data_cleanup_reserve_ms = 1000,
        data_capacity = 256,
        max_pending_per_session = 16,
        retry_after_seconds = 1,
    },
    max_events_per_frame = 4096,
    runtime = {
        inbound_capacity = 16384,
        outbound_capacity = 16384,
        max_commands_per_cycle = 4096,
        io_poll_interval_ms = 2,
    },
    transports = {
        {
            name = "realm_tls_tcp",
            protocol = "tls_tcp",
            enabled = true,
            listen_address = "0.0.0.0",
            listen_port = 7100,
            max_sessions = 10000,
            max_payload_size = enable_friends and 32768 or 4096,
            max_pending_output_bytes = 1048576,
            handshake_timeout_ms = 3000,
            idle_timeout_ms = 30000,
            alpn = "realmmesh-edge/1",
            certificate_chain_file_environment = "REALMMESH_TLS_CERTIFICATE_FILE",
            private_key_file_environment = "REALMMESH_TLS_PRIVATE_KEY_FILE",
        },
    },
}
