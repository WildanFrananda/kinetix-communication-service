# CLAUDE.md

Architectural contract and operational rules for `kinetix-communication-service`. Follow these rules strictly.

## Overview

Real-time chat communication microservice in the Kinetix ecosystem:
- **Chat writes (send message & mark-as-read)** flow over **MQTT 5 (binary Protobuf)** through a dedicated single-node **EMQX 5.9+** broker (`mqtts` `:8883` for mobile, TLS WebSocket `:8084` for browsers).
- **Chat queries** (open/find conversation, list conversations with unread count & presence, paginate message history) flow over **HTTP (ProtoJSON `camelCase`)** via Drogon behind `kinetix-api-gateway` (Envoy).
- **Principal existence checks** call `kinetix-identity-service` over **mTLS gRPC** (`GetPrincipal` only).
- **HTTP authentication** verifies identity access tokens locally against identity's **JWKS (RS256)** via OpenSSL 3 (`503` on JWKS outage, never `401`).
- **Persistence** lives in this service's own PostgreSQL database (conversations, append-only idempotent messages, monotonic read cursors), with **Redis (`R4`)** caching multi-device presence and unread counters.

## Stack

| Layer | Tools |
| --- | --- |
| Language | C++23 (`std::expected` for every fallible operation) |
| Compilers | Apple Clang + libc++ (macOS dev), GCC 13+ / Clang 18 (Linux CI & Docker) |
| Build system | CMake 3.25+ / Ninja (`CMakePresets.json`) |
| HTTP server | Drogon (`ADD_METHOD_TO` explicit routes under `/api/v1/conversations`) |
| MQTT 5 | `mqtt_cpp` (Boost.Asio + OpenSSL mTLS, manual PUBACK) |
| Wire contracts | `kinetix-contracts` (`common/v1`, `identity/v1`, `communication/v1/chat.proto`) |
| RPC client | `grpc++` (outbound client to `identity.v1.IdentityService/GetPrincipal` only) |
| Persistence | TinyORM over Qt6 `QPSQL` with per-thread connections (`DatabasePool`) + `SqlMigrator` (`--migrate`) |
| Cache (R4) | Boost.Asio + OpenSSL RESP2 client (`RedisPresenceAndUnreadStore`) |
| Testing | GoogleTest + GoogleMock (`communication_unit_tests`, `communication_adapter_tests`, `communication_integration_tests`) |

## Hexagonal Architecture (Ports & Adapters)

```text
include/
  domain/     -> Pure value objects & entities (STL only, zero external dependencies)
  ports/      -> Pure abstract interfaces (prefixed with I)
src/
  adapters/
    auth/          -> JwksPrincipalAuthenticator (OpenSSL 3 RS256 + JWKS refresh)
    cache/         -> RedisPresenceAndUnreadStore (Redis R4 presence & unread cache)
    grpc/          -> GrpcPrincipalDirectory (identity GetPrincipal client)
    http/          -> Thin Drogon controllers (CommunicationController, HealthController, RequestWorkers)
    mqtt/          -> MqttMessageBroadcaster, MqttOutboxConsumer, MqttCommandDispatcher, MqttTopics
    observability/ -> Metrics (Prometheus counters & gauges)
    persistence/   -> DatabasePool, Postgres{Conversation,Message,ReadState}Repository, SqlMigrator
    system/        -> Fail-fast Settings, SystemClock, UuidIdentifierSource
    wire/          -> ChatWire (binary Protobuf for MQTT, ProtoJSON camelCase for HTTP)
  app/        -> Use cases (OpenConversation, SendMessage, MarkConversationRead, ListConversations, ListMessages)
  main.cpp    -> Composition root & --migrate CLI entry point
```

### Strict Rules

1. **`domain/` depends on nothing outside the C++ standard library.** Enforced by CMake (`communication_domain` is a header-only `INTERFACE` library). Never put `using namespace std;` in headers.
2. **`app/` depends only on `domain/` and `ports/`.** `communication_app` links `communication_domain` and nothing else; `#include "adapters/..."` does not compile.
3. **`adapters/` implement `ports/`** and must never leak third-party types across port boundaries.
4. **Manual constructor injection only** (no service locator, no global singletons, no runtime DI containers). All wiring happens in `src/main.cpp`.
5. **Thin HTTP & MQTT adapters:** No business logic in controllers or dispatchers; all validation, authorization, idempotency, and state rules live in `domain/` and `app/`.
6. **Fail-fast configuration:** No default fallbacks for database, identity, JWKS, JWT issuer/audience, MQTT host/port/client ID/prefix, Redis URL, or PKI directory.
7. **Build cleanliness:** All targets must compile cleanly with `-DCOMMUNICATION_WERROR=ON`.

## Chat over MQTT & Read State Design

### Broker (EMQX 5.9+, Decision D10)

- Dedicated single-node **EMQX 5.9+** (BSL 1.1; one production node is free, clustering requires a commercial licence; never run 5.8.x).
- Public listeners (`mqtts` `:8883`, `wss` `:8084`): TLS only, JWKS RS256 authentication pinning `sub = "${username}"`, `token_use = "access"`, `disconnect_after_expire = true`, payload size limits, and per-client rate limits.
- Internal listener (`:8884`): mTLS only with `peer_cert_as_username = cn` (`communication` PKI leaf). Never published outside the cluster.
- Deny-by-default ACL (`acl.conf`):
  - Clients publish only to `principals/${username}/outbox` and `principals/${username}/read`.
  - Clients subscribe only to `principals/${username}/messages`, `principals/${username}/replies`, and `principals/${username}/receipts`.
  - Only `communication` subscribes to the `$share/communication/...` outbox, read, and `$SYS` presence topics, and publishes to `messages`, `replies`, and `receipts`.

### Topics (Prefix `kinetix/communication`)

| Topic | Direction | Wire Payload (Binary Protobuf) |
| --- | --- | --- |
| `principals/{me}/outbox` | client -> service | `SendMessageCommand` |
| `principals/{me}/read` | client -> service | `MarkReadCommand` |
| `principals/{me}/replies` | service -> client | `CommandReply` (`SendMessageReply` or `MarkReadReply`, matched via MQTT 5 `correlation_data`) |
| `principals/{me}/messages` | service -> client | `ChatMessage` (fan-out to both participants and all devices) |
| `principals/{me}/receipts` | service -> client | `ReadReceiptEvent` (fan-out on forward cursor advance) |

### Operational Guarantees

- **Store first, broadcast second:** Messages are persisted transactionally (`INSERT ... ON CONFLICT (sender, client_msg_id) DO NOTHING`) before fan-out. Duplicate `client_msg_id` returns the stored message without re-incrementing unread counters, and cross-conversation `client_msg_id` reuse is rejected.
- **Hardened `principals/{me}/read`:**
  - Sender identity is taken strictly from the ACL-protected topic segment, never from payload fields.
  - Backend validates conversation membership (`Conversation::Includes`) and verifies `last_read_message_id` belongs to that conversation (`FindInConversation`).
  - Cursor advances monotonically in PostgreSQL (`WHERE (EXCLUDED.last_read_sent_at, EXCLUDED.last_read_message_id) > (...)`) so reordered or retried packets never roll back read state.
  - Exact remaining unread count is computed from PostgreSQL truth and written to Redis (`communication:unread:{principal}:{conversation}`), avoiding races with concurrent sends.
  - Explicit correlated feedback (`CommandReply.mark_read`) is always sent on `principals/{me}/replies` (collapsing `kNotAParticipant` to `conversation_not_found`).
  - Hard payload limits (`16 KiB` outbox, `512 B` read) are enforced before protobuf decoding.
  - Shared subscriptions (`$share/communication/...`) prevent duplicate processing across replicas.
- **Manual PUBACK (`set_auto_pub_response(false)`):** Sent only after PostgreSQL commit or definite domain refusal. Withheld on `kDependencyUnavailable` or worker saturation so EMQX redelivers.
- **Multi-device Presence (`R4`):** Tracked from EMQX `$SYS/brokers/+/clients/+/connected|disconnected` using a per-principal active session set (`communication:presence:sessions:{principal}`) and presence key (`communication:presence:{principal}`) with TTL.

## Running & Testing

```sh
# Fast build (domain + use cases + unit tests, no external libs; works on Linux and macOS)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCOMMUNICATION_BUILD_ADAPTERS=OFF -DCOMMUNICATION_BUILD_TESTS=ON -DCOMMUNICATION_WERROR=ON
cmake --build build --parallel
./build/tests/communication_unit_tests

# Full build (adapters, binary, adapter tests, persistence & EMQX integration test binaries)
./bin/sync-contracts
cmake -S . -B build-full -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCOMMUNICATION_BUILD_ADAPTERS=ON -DCOMMUNICATION_BUILD_TESTS=ON -DCOMMUNICATION_WERROR=ON
cmake --build build-full --parallel
./build-full/tests/communication_unit_tests
./build-full/tests/communication_adapter_tests

# Apply SQL migrations
COMMUNICATION_DATABASE_URL=... COMMUNICATION_MIGRATIONS_DIR=./migrations \
  ./build-full/src/adapters/kinetix-communication-service --migrate

# Run PostgreSQL 16 + Valkey 8 persistence/cache integration suite (Linux with libqt6sql6-psql)
COMMUNICATION_TEST_DATABASE_URL=... COMMUNICATION_TEST_REDIS_URL=... \
  COMMUNICATION_TEST_MIGRATIONS_DIR=./migrations \
  ./build-full/tests/communication_persistence_integration_tests

# Run full E2E EMQX 5.9+ mTLS + RS256 JWKS + ACL suite (spawns ephemeral PKI, JWKS, and EMQX 5.9)
COMMUNICATION_TEST_DATABASE_URL=... COMMUNICATION_TEST_REDIS_URL=... \
  bash tests/integration/run-e2e-ci.sh ./build-full/tests/communication_integration_tests
```

**Platform note:** macOS developers can alternatively pass `--preset dev` or `--preset full` from `CMakePresets.json` (which configure Homebrew prefixes for Darwin). Homebrew's Qt package does not ship the `QPSQL` driver, so `communication_persistence_integration_tests` and `communication_integration_tests` execute automatically on Linux in GitHub Actions CI (`adapters-and-integration` job) with PostgreSQL 16, Valkey 8, and EMQX 5.9.0.
