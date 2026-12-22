# kinetix-communication-service

Real-time chat service for the Kinetix e-commerce & fulfillment ecosystem (C++23, Drogon, TinyORM/PostgreSQL, MQTT 5 over EMQX mTLS, Redis R4 presence/unread cache, local JWKS RS256 authentication).

## Endpoints

### HTTP Queries (via `kinetix-api-gateway`, ProtoJSON `camelCase`)
- `POST /api/v1/conversations` — Open or return an existing two-party conversation (optionally scoped to an order).
- `GET /api/v1/conversations` — List caller's conversations with `unreadCount`, `lastReadMessageId`, and `counterpartOnline`.
- `GET /api/v1/conversations/{id}/messages` — Paginate message history (`before`, `limit`).

### Observability (internal)
- `GET /health` — Liveness probe.
- `GET /health/ready` — Readiness probe (PostgreSQL, JWKS, MQTT broadcaster, MQTT consumer, Redis status).
- `GET /metrics` — Prometheus metrics (`communication_outbox_messages_total`, `communication_read_commands_total`, `communication_presence_events_total`, `communication_mqtt_connected`, etc.).

### MQTT 5 Topics (direct to EMQX over TLS/WSS, binary Protobuf from `communication/v1/chat.proto`)
- Publish: `kinetix/communication/principals/{me}/outbox` (`SendMessageCommand`)
- Publish: `kinetix/communication/principals/{me}/read` (`MarkReadCommand`)
- Subscribe: `kinetix/communication/principals/{me}/replies` (`CommandReply` with MQTT 5 `correlation_data`)
- Subscribe: `kinetix/communication/principals/{me}/messages` (`ChatMessage`)
- Subscribe: `kinetix/communication/principals/{me}/receipts` (`ReadReceiptEvent`)

See [CLAUDE.md](CLAUDE.md) for architecture, build instructions, and operational guarantees.
