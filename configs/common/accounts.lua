return {
    accounts = {
        { account = "player",   credential = "dev", whitelisted = true },
        { account = "pinned",   credential = "dev", whitelisted = true, account_id = 4242 },
        { account = "chain-test", credential = "dev", whitelisted = true, account_id = 42 },
        { account = "banned",   credential = "dev", whitelisted = true, banned = true },
        { account = "outsider", credential = "dev" },
    },
}
