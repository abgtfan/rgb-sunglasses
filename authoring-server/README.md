# RGBScript authoring server

This small Rust service turns a bounded natural-language prompt into RGBScript source. It calls the OpenAI Responses API with `gpt-5.6-luna` and a strict Structured Outputs schema, then compiles the returned source with an independent Rust implementation of the RGBScript v0 compiler before returning it. The phone recompiles the source independently and remains the authority for preview, packaging, and explicit installation. The server never executes, packages, or installs model output.

The service is deployment-neutral. Keep hostnames, proxy configuration, service units, credentials, and other private infrastructure outside this public repository.

## Configuration

- `OPENAI_API_KEY_FILE` (preferred) or `OPENAI_API_KEY`: dedicated server-side OpenAI project key. Never ship it in the app.
- `RGBSCRIPT_AUTHORING_TOKEN_SHA256_FILE` (preferred) or `RGBSCRIPT_AUTHORING_TOKEN_SHA256`: lowercase or uppercase SHA-256 hex of the independently generated phone authoring token.
- `RGBSCRIPT_BIND_ADDR`: optional listen address; defaults to `127.0.0.1:8787`.
- `RGBSCRIPT_ALLOW_NON_LOOPBACK=true`: explicit acknowledgement required before a non-loopback bind. Prefer a loopback listener behind a hardened TLS proxy.
- `RGBSCRIPT_TLS_CERT_FILE` and `RGBSCRIPT_TLS_KEY_FILE`: PEM identity required
  together for any non-loopback bind. Native TLS is HTTP/1.1 only, disables
  keep-alive, caps 32 live connections, and applies five-second handshake and
  header deadlines plus a 16 KiB header buffer.

Set exactly one source for each secret; providing both the direct value and file is an error. Production service managers should mount private credential files and pass only their paths. The service fails closed when either secret is absent or malformed. Requests require `Authorization: Bearer <authoring-token>` and `Content-Type: application/json`. Plain HTTP remains available only on a loopback bind for local tests or a separate TLS proxy.

## Local verification

```sh
cargo fmt --check --manifest-path authoring-server/Cargo.toml
cargo clippy --locked --manifest-path authoring-server/Cargo.toml --all-targets -- -D warnings
cargo test --locked --manifest-path authoring-server/Cargo.toml
```

Use a fake `Generator` in tests. A real API key is not required for the test suite and must not be added to fixtures.
