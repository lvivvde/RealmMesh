return {
    service_discovery = {
        enabled = false,
        required = false,
        endpoint = "http://127.0.0.1:2379",
        key_prefix = "/realmmesh/services",
        lease_ttl_seconds = 5,
        request_timeout_ms = 500,
        watch_interval_ms = 500,
        startup_timeout_ms = 5000,
    },
}
