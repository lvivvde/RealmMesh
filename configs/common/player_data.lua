return {
    player_data = {
        uri = "mongodb://127.0.0.1:27017/?replicaSet=rs0",
        uri_environment = "REALMMESH_MONGODB_URI",
        database = "realmmesh",
        -- 找不到可写 primary、单次读写或写关注等待超过下列上限，即按数据源
        -- 不可用失败。
        server_selection_timeout_ms = 2000,
        socket_timeout_ms = 2000,
        -- majority + journal 写关注的等待上限(wtimeout),与套接字超时分开配置。
        write_concern_timeout_ms = 2000,
        -- 事务操作之间检查的执行/重试预算；在途同步调用仍由上述超时收尾。
        transaction_timeout_ms = 5000,
        -- 连接池耗尽时的等待上限；到期返回不可用，不转入后台继续排队。
        pool_wait_timeout_ms = 2000,
        bootstrap_accounts_file = "common/accounts.lua",
        credential_hash_cost = "interactive",
    },
}
