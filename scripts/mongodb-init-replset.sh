#!/usr/bin/env bash

set -euo pipefail

mongosh_bin="$1"
member="$2"

for _ in $(seq 1 100); do
    if "${mongosh_bin}" --quiet --norc "mongodb://${member}/?directConnection=true" \
        --eval 'db.adminCommand({ping: 1}).ok' >/dev/null 2>&1; then
        break
    fi
    sleep 0.1
done

"${mongosh_bin}" --quiet --norc "mongodb://${member}/?directConnection=true" --eval "
    try {
        rs.status();
    } catch (error) {
        if (error.codeName !== 'NotYetInitialized') throw error;
        rs.initiate({_id: 'rs0', members: [{_id: 0, host: '${member}'}]});
    }
    for (let i = 0; i < 200 && !db.hello().isWritablePrimary; ++i) sleep(100);
    if (!db.hello().isWritablePrimary) throw new Error('rs0 did not elect a primary');
" >/dev/null
