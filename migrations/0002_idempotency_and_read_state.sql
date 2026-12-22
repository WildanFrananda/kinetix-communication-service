ALTER TABLE messages
    ADD COLUMN client_msg_id TEXT;

UPDATE messages
    SET client_msg_id = 'legacy-' || id
    WHERE client_msg_id IS NULL;

ALTER TABLE messages
    ALTER COLUMN client_msg_id SET NOT NULL;

CREATE UNIQUE INDEX messages_idempotent_per_sender
    ON messages (sender, client_msg_id);

CREATE INDEX messages_unread_scan
    ON messages (conversation_id, sent_at, id, sender);

CREATE TABLE conversation_read_states (
    conversation_id      TEXT        NOT NULL REFERENCES conversations (id),
    principal_id         TEXT        NOT NULL,
    last_read_message_id TEXT        NOT NULL REFERENCES messages (id),
    last_read_sent_at    TIMESTAMPTZ NOT NULL,
    updated_at           TIMESTAMPTZ NOT NULL,
    receipt_pending      BOOLEAN     NOT NULL DEFAULT TRUE,

    PRIMARY KEY (conversation_id, principal_id)
);

CREATE INDEX conversation_read_states_by_principal
    ON conversation_read_states (principal_id, conversation_id);
