CREATE TABLE calls (
    id                TEXT        PRIMARY KEY,
    conversation_id   TEXT        NOT NULL REFERENCES conversations (id),
    order_number      TEXT        NOT NULL,
    caller            TEXT        NOT NULL,
    callee            TEXT        NOT NULL,
    state             TEXT        NOT NULL,
    end_reason        TEXT        NOT NULL DEFAULT '',
    client_call_id    TEXT        NOT NULL,
    caller_session_id TEXT        NOT NULL,
    callee_session_id TEXT,
    started_at        TIMESTAMPTZ NOT NULL,
    answered_at       TIMESTAMPTZ,
    ended_at          TIMESTAMPTZ,
    duration_seconds  INTEGER     NOT NULL DEFAULT 0,

    CONSTRAINT call_has_two_parties CHECK (caller <> callee),
    CONSTRAINT call_duration_non_negative CHECK (duration_seconds >= 0),
    CONSTRAINT call_state_known CHECK (
        state IN (
            'initiated',
            'ringing',
            'active',
            'ended',
            'rejected',
            'cancelled',
            'missed',
            'busy',
            'failed'
        )
    )
);

CREATE UNIQUE INDEX calls_idempotent_per_caller
    ON calls (caller, client_call_id);

CREATE INDEX calls_in_conversation_newest_first
    ON calls (conversation_id, started_at DESC, id DESC);

CREATE INDEX calls_ringing_sweep
    ON calls (state, started_at)
    WHERE state IN ('initiated', 'ringing');

CREATE INDEX calls_active_sweep
    ON calls (state, answered_at)
    WHERE state = 'active';
