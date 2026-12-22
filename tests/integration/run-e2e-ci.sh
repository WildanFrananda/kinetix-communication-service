#!/usr/bin/env bash
set -euo pipefail

script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
repo_root="$(CDPATH= cd -- "$script_dir/../.." && pwd)"

test_bin="${1:-$repo_root/build-ci/tests/communication_integration_tests}"
shift || true

: "${COMMUNICATION_TEST_DATABASE_URL:?COMMUNICATION_TEST_DATABASE_URL must be set}"
: "${COMMUNICATION_TEST_REDIS_URL:?COMMUNICATION_TEST_REDIS_URL must be set}"
migrations_dir="${COMMUNICATION_TEST_MIGRATIONS_DIR:-$repo_root/migrations}"

if [ ! -x "$test_bin" ]; then
  echo "error: integration test binary not executable: $test_bin" >&2
  exit 1
fi

work_dir="$(mktemp -d)"
net_name="comm-e2e-$$"
jwks_container="comm-e2e-jwks-$$"
emqx_container="comm-e2e-emqx-$$"

cleanup() {
  docker rm -f "$emqx_container" "$jwks_container" >/dev/null 2>&1 || true
  docker network rm "$net_name" >/dev/null 2>&1 || true
  rm -rf "$work_dir"
}
trap cleanup EXIT

mkdir -p "$work_dir/pki-emqx" "$work_dir/pki-comm" "$work_dir/tls" "$work_dir/jwks"

# Ephemeral internal CA and leaf certificates for EMQX (mTLS + public TLS) and communication client (CN=communication).
openssl req -x509 -newkey rsa:2048 -nodes -days 1 \
  -keyout "$work_dir/ca.key" \
  -out "$work_dir/ca.pem" \
  -subj "/CN=kinetix-ci-ca" >/dev/null 2>&1

cat > "$work_dir/server.ext" <<'EOF'
subjectAltName=DNS:localhost,DNS:emqx,IP:127.0.0.1
extendedKeyUsage=serverAuth
EOF

cat > "$work_dir/client.ext" <<'EOF'
extendedKeyUsage=clientAuth
EOF

openssl req -newkey rsa:2048 -nodes \
  -keyout "$work_dir/pki-emqx/tls.key" \
  -out "$work_dir/emqx.csr" \
  -subj "/CN=emqx" >/dev/null 2>&1
openssl x509 -req -in "$work_dir/emqx.csr" \
  -CA "$work_dir/ca.pem" -CAkey "$work_dir/ca.key" -CAcreateserial \
  -out "$work_dir/pki-emqx/tls.crt" -days 1 -extfile "$work_dir/server.ext" >/dev/null 2>&1
cp "$work_dir/ca.pem" "$work_dir/pki-emqx/ca.pem"

cp "$work_dir/pki-emqx/tls.crt" "$work_dir/tls/fullchain.pem"
cp "$work_dir/pki-emqx/tls.key" "$work_dir/tls/privkey.pem"

openssl req -newkey rsa:2048 -nodes \
  -keyout "$work_dir/pki-comm/tls.key" \
  -out "$work_dir/comm.csr" \
  -subj "/CN=communication" >/dev/null 2>&1
openssl x509 -req -in "$work_dir/comm.csr" \
  -CA "$work_dir/ca.pem" -CAkey "$work_dir/ca.key" -CAcreateserial \
  -out "$work_dir/pki-comm/tls.crt" -days 1 -extfile "$work_dir/client.ext" >/dev/null 2>&1
cp "$work_dir/ca.pem" "$work_dir/pki-comm/ca.pem"

chmod 644 \
  "$work_dir/pki-emqx/ca.pem" "$work_dir/pki-emqx/tls.crt" "$work_dir/pki-emqx/tls.key" \
  "$work_dir/tls/fullchain.pem" "$work_dir/tls/privkey.pem" \
  "$work_dir/pki-comm/ca.pem" "$work_dir/pki-comm/tls.crt" "$work_dir/pki-comm/tls.key"

python3 "$script_dir/jwks_gen.py" "$work_dir/jwks"

docker network create "$net_name" >/dev/null

docker run -d --name "$jwks_container" --network "$net_name" --network-alias jwks \
  -p 127.0.0.1:18080:8080 \
  -v "$work_dir/jwks:/srv:ro" \
  python:3.12-alpine \
  python3 -m http.server 8080 --directory /srv --bind 0.0.0.0 >/dev/null

for i in $(seq 1 30); do
  if curl -fsS http://127.0.0.1:18080/.well-known/jwks.json >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 30 ]; then
    echo "error: ephemeral JWKS server did not become ready" >&2
    docker logs "$jwks_container" >&2 || true
    exit 1
  fi
  sleep 1
done

docker run -d --name "$emqx_container" --network "$net_name" --network-alias emqx \
  -p 127.0.0.1:18883:8883 \
  -p 127.0.0.1:18884:8884 \
  -v "$script_dir/emqx.ci.conf:/opt/emqx/etc/emqx.conf:ro" \
  -v "$script_dir/acl.ci.conf:/etc/emqx-kinetix/acl.conf:ro" \
  -v "$work_dir/pki-emqx:/pki:ro" \
  -v "$work_dir/tls:/tls:ro" \
  emqx/emqx:5.9.0 >/dev/null

for i in $(seq 1 60); do
  if [ "$(docker inspect -f '{{.State.Running}}' "$emqx_container" 2>/dev/null || echo false)" != "true" ]; then
    echo "error: EMQX 5.9 container exited unexpectedly" >&2
    docker logs "$emqx_container" >&2 || true
    exit 1
  fi
  if docker exec "$emqx_container" /opt/emqx/bin/emqx ctl status >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 60 ]; then
    echo "error: EMQX 5.9 did not become ready within 60s" >&2
    docker logs "$emqx_container" >&2 || true
    exit 1
  fi
  sleep 1
done

# Give listeners and JWKS bootstrap a brief settle window and confirm listeners are up.
docker exec "$emqx_container" /opt/emqx/bin/emqx ctl listeners

set -a
# shellcheck disable=SC1090
. "$work_dir/jwks/tokens.env"
set +a

export INTEGRATION_DATABASE_URL="$COMMUNICATION_TEST_DATABASE_URL"
export INTEGRATION_MIGRATIONS_DIR="$migrations_dir"
export INTEGRATION_REDIS_URL="$COMMUNICATION_TEST_REDIS_URL"
export INTEGRATION_MQTT_HOST="127.0.0.1"
export INTEGRATION_MQTT_CLIENT_PORT="18883"
export INTEGRATION_MQTT_MTLS_PORT="18884"
export INTEGRATION_PKI_DIR="$work_dir/pki-comm"
export INTEGRATION_MQTT_TOPIC_PREFIX="kinetix/communication"
export INTEGRATION_JWKS_URL="http://127.0.0.1:18080/.well-known/jwks.json"

if ! "$test_bin" "$@"; then
  echo "--- EMQX 5.9 logs on failure ---" >&2
  docker logs "$emqx_container" >&2 || true
  exit 1
fi
