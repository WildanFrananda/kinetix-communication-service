# AGENTS.md — Kinetix Communication Service

Follow the workspace-wide rules in [../AGENTS.md](../AGENTS.md) and the service-specific architectural contract in [CLAUDE.md](CLAUDE.md).

## Key Reminders
- **100% English only** in code, docs, comments, logs, and tests.
- **Hexagonal boundaries:** `include/domain/` has zero external dependencies; `src/app/` depends only on `domain/` and `ports/`.
- **Chat over MQTT:** Message sends (`outbox`) and read receipts (`read`) use binary Protobuf over MQTT 5 (EMQX) with manual PUBACK and correlated `CommandReply` responses. HTTP behind Envoy serves query endpoints only (`/api/v1/conversations`, `/api/v1/conversations/{id}/messages`) using ProtoJSON (`camelCase`).
- **Verification commands:**
  - `cmake --build build && ./build/tests/communication_unit_tests`
  - `cmake --build build-full && ./build-full/tests/communication_unit_tests && ./build-full/tests/communication_adapter_tests`
- **Branch policy:** Work on `development` or a feature branch and open a PR to `main`; cut release tags (`vX.Y.Z`) from `main` only after CI builds succeed.
