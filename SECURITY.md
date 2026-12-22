# Security Policy

## Scope

`kairos-probation-tree` provides deterministic economic-security primitives for staked probation bond trees across 7 languages (JavaScript/TypeScript ESM, Java 21, ISO C11, ISO C++20, Go, Rust, and Python 3) with zero external runtime dependencies.

Security-sensitive properties covered by this repository include:

1. **Permanent Residual Floor Enforcement** — An unslashed bond must never decay below `floor(stake * residualBondBps / 10_000)` (default `20%` / `2,000 bps`), regardless of elapsed days or inactive status.
2. **Anti-Rehypothecation Collateral Locking** — `available = reputation - stakedRepLocked` must prevent backing multiple invitees with overlapping collateral.
3. **Single-Slash Idempotence & Sibling Lock Isolation** — Re-slashing an already-slashed bond must burn `0` and release `0` locked collateral so sibling locks cannot be eroded or unlocked prematurely.
4. **Atomic Chronological Backdate Rejection** — Any operation where `currentDay < createdDay`, `day < inviter.joinedDay`, or any day is negative must fail without mutating bond or collateral state.
5. **Overflow-Free Arithmetic up to `INT64_MAX`** — Floor and linear taper calculations must never wrap, truncate silently, or trigger signed-integer undefined behavior across `[0, 2^63 - 1]`.
6. **Identifier Sanitization** — Identifiers containing `|` or NUL bytes, empty/whitespace-only strings, or payloads exceeding `128` UTF-8 bytes are rejected consistently across all 7 languages.

## Supported Versions

| Version | Supported |
| ------- | --------- |
| `1.0.x` | Yes       |

## Reporting a Vulnerability

Please report suspected security vulnerabilities privately via GitHub Security Advisories at:

- https://github.com/daster79/kairos-probation-tree/security/advisories/new

Please include:
- The affected language target(s) (or whether the issue is specification-level)
- Minimal reproduction inputs (stake, days, sequence of invite/slash operations)
- Observed vs. expected state transition

We aim to acknowledge reports within 48 hours and provide a verified fix accompanied by a cross-language regression vector in `vectors/probation_tree_vectors.json`.
