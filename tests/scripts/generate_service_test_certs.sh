#!/usr/bin/env bash
set -euo pipefail
out="$1"
openssl_bin="$2"
mkdir -p "$out"
umask 077
"$openssl_bin" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
    -keyout "$out/ca.key" -out "$out/ca.pem" -days 3650 -subj /CN=RealmMesh-Test-Service-CA \
    -addext basicConstraints=critical,CA:TRUE >/dev/null 2>&1
for role in realm realm2 scene scene2 chat chat2 friend friend2 other; do
    identity="$role-dev-01.$role.service"
    if [[ "$role" == realm2 ]]; then identity="realm-dev-02.realm.service"; fi
    if [[ "$role" == scene2 ]]; then identity="scene-dev-02.scene.service"; fi
    if [[ "$role" == chat2 ]]; then identity="chat-dev-02.chat.service"; fi
    if [[ "$role" == friend2 ]]; then identity="friend-dev-02.friend.service"; fi
    "$openssl_bin" req -new -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
        -keyout "$out/$role.key" -out "$out/$role.csr" -subj "/CN=$role-test" >/dev/null 2>&1
    printf '%s\n' 'basicConstraints=critical,CA:FALSE' 'keyUsage=critical,digitalSignature' \
        'extendedKeyUsage=serverAuth,clientAuth' "subjectAltName=DNS:$identity" > "$out/$role.ext"
    "$openssl_bin" x509 -req -in "$out/$role.csr" -CA "$out/ca.pem" -CAkey "$out/ca.key" \
        -CAcreateserial -out "$out/$role.pem" -days 3650 -extfile "$out/$role.ext" >/dev/null 2>&1
done
rm -f "$out/ca.key" "$out/ca.srl" "$out/"*.csr "$out/"*.ext
