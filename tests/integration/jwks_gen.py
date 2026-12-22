#!/usr/bin/env python3
"""Generate an ephemeral RS256 JWKS document and signed CI test tokens using stdlib + openssl."""

import base64
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path


def b64url(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def int_to_b64url(value: int) -> str:
    length = (value.bit_length() + 7) // 8
    return b64url(value.to_bytes(length, "big"))


def parse_rsa_pub_components(pem_path: Path) -> tuple[int, int]:
    out = subprocess.check_output(
        ["openssl", "rsa", "-in", str(pem_path), "-text", "-noout"],
        text=True,
    )
    mod_match = re.search(
        r"modulus:\s*\n((?:\s+[0-9a-fA-F:]+\s*\n)+)",
        out,
    )
    exp_match = re.search(r"publicExponent:\s*(\d+)", out)
    if not mod_match or not exp_match:
        raise RuntimeError("failed to parse RSA modulus/exponent from openssl output")

    hex_bytes = re.sub(r"[^0-9a-fA-F]", "", mod_match.group(1))
    modulus = int(hex_bytes, 16)
    exponent = int(exp_match.group(1))
    return modulus, exponent


def sign_jwt(private_key: Path, kid: str, claims: dict) -> str:
    header = {"alg": "RS256", "typ": "JWT", "kid": kid}
    signing_input = (
        f"{b64url(json.dumps(header, separators=(',', ':')).encode('utf-8'))}."
        f"{b64url(json.dumps(claims, separators=(',', ':')).encode('utf-8'))}"
    )
    signature = subprocess.check_output(
        ["openssl", "dgst", "-sha256", "-sign", str(private_key)],
        input=signing_input.encode("ascii"),
    )
    return f"{signing_input}.{b64url(signature)}"


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: jwks_gen.py <output_dir>", file=sys.stderr)
        return 2

    out_dir = Path(sys.argv[1])
    well_known = out_dir / ".well-known"
    well_known.mkdir(parents=True, exist_ok=True)

    key_path = out_dir / "ephemeral-ci.key"
    subprocess.check_call(
        ["openssl", "genrsa", "-out", str(key_path), "2048"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )

    kid = "ci-e2e-k1"
    modulus, exponent = parse_rsa_pub_components(key_path)
    jwks = {
        "keys": [
            {
                "kty": "RSA",
                "use": "sig",
                "alg": "RS256",
                "kid": kid,
                "n": int_to_b64url(modulus),
                "e": int_to_b64url(exponent),
            }
        ]
    }
    jwks_path = well_known / "jwks.json"
    jwks_path.write_text(json.dumps(jwks), encoding="utf-8")
    os.chmod(jwks_path, 0o644)

    now = int(time.time())
    base_claims = {
        "iss": "https://identity.ci.invalid",
        "aud": "kinetix",
        "iat": now,
        "exp": now + 600,
    }

    tokens = {
        "INTEGRATION_BUYER_ID": "buyer-e2e",
        "INTEGRATION_BUYER_JWT": sign_jwt(
            key_path, kid, {**base_claims, "sub": "buyer-e2e", "token_use": "access"}
        ),
        "INTEGRATION_MERCHANT_ID": "merchant-e2e",
        "INTEGRATION_MERCHANT_JWT": sign_jwt(
            key_path, kid, {**base_claims, "sub": "merchant-e2e", "token_use": "access"}
        ),
        "INTEGRATION_STRANGER_ID": "stranger-e2e",
        "INTEGRATION_STRANGER_JWT": sign_jwt(
            key_path, kid, {**base_claims, "sub": "stranger-e2e", "token_use": "access"}
        ),
        "INTEGRATION_REFRESH_JWT": sign_jwt(
            key_path, kid, {**base_claims, "sub": "buyer-e2e", "token_use": "refresh"}
        ),
    }

    env_path = out_dir / "tokens.env"
    env_lines = [f"{k}={v}" for k, v in tokens.items()]
    env_path.write_text("\n".join(env_lines) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
