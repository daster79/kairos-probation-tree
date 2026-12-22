# Tests, Adversarial Findings, and 7-Language Parity Evidence

**Package:** `kairos-probation-tree` v1.0.0  
**License:** MIT (`SPDX-License-Identifier: MIT`)  
**Conformance Harness:** `scripts/verify_all.sh`  
**Canonical JSON SHA-256:** `90bc96725d2d17bdcfff891ad752dd6f295f507b9c06c389db6e78e57a429aa3` (`880` bytes)

---

## 1. Adversarial Scenarios & Verified Security Findings

### Finding F1 — Day-420 Sleeper-Cell Defection Resistance
- **Scenario:** `peer-gamma-03` invites `sleeper-cell-05` at Day `20` with `stake = 15`. The invitee behaves benignly past Day `365` and defects at Day `420` (`elapsed = 400 >= 365`).
- **Expected & Verified:**
  - First slash at Day `420` burns `floor(15 * 2000 / 10000) = 3` (`sleeper_first_slash == 3`), proving permanent sponsor liability past the 1-year horizon.
  - Second slash at Day `421` burns `0` (`sleeper_second_slash == 0`), proving single-slash idempotence.

### Finding F2 — Audit C3: Anti-Rehypothecation Collateral Locking & Sibling Lock Isolation
- **Scenario:** `inviter-1` starts at Day `0` with `reputation = 100, stakedRepLocked = 0`.
  1. Stakes `70` on `worker-a` at Day `10` -> succeeds (`locked = 70, available = 30`).
  2. Attempts to stake `40` on `worker-b` at Day `10` -> **blocked** (`c3_rehypothecation_blocked == true`, `40 > 30`).
  3. Stakes `30` on `worker-c` at Day `10` -> succeeds (`c3_sibling_allowed == true`, `locked = 100, available = 0`).
  4. Slashes `worker-a` at Day `420` -> `14` burned (`c3_slash_a_burned == 14`), `inviter-1.reputation` becomes `86` (`c3_inviter_rep_after == 86`), and **only** `worker-a`'s `70` stake unlocks, preserving `worker-c`'s `30` lock (`c3_inviter_locked_after == 30`).
  5. Second slash of `worker-a` at Day `421` -> `0` burned (`c3_reslash_a_burned == 0`), `locked` remains `30` (`c3_reslash_locked_after == 30`).
  6. Available reputation is now `86 - 30 = 56`: staking `57` on `worker-d` at Day `422` is **blocked** (`c3_post_slash_overcommit_blocked == true`), while staking `56` succeeds (`c3_post_slash_valid_stake_ok == true`, `locked = 86, available = 0`).
  7. Global conservation invariant `sum(unslashed outgoing stakes) == stakedRepLocked <= reputation` holds across all accounts (`c3_invariant_holds == true`).

### Finding F3 — Atomic Chronological Backdate Rejection
- **Scenario:** Attempting to evaluate or slash a bond at `currentDay = 19 < createdDay = 20`, or invite a child at `day = 9 < inviter.joinedDay = 10`.
- **Expected & Verified:**
  - Pure bond function rejects (`bond_backdate_rejected == true`).
  - Tree/registry slash rejects **atomically** without flipping `active` or `slashed` and without modifying sponsor reputation or locked collateral (`sleeper_backdate_atomic_ok == true`).

### Finding F4 — Round-4 H6: Negative Created Day & Negative Taper Bounds
- **Scenario:**
  - `createdDay = -5, currentDay = 10` -> strictly rejected (`bond_h6_neg_created_rejected == true`).
  - `stake = 100, createdDay = 0, currentDay = 10, fullBondDays = -10, taperEndDays = -5, residualBondBps = 2000` -> clamps `fullDays` to `0`, detects `taperEndDays <= 0`, and safely returns permanent residual floor `20` (`bond_h6_neg_taper == 20`) instead of dividing by a negative span or returning full stake.

### Finding F5 — 64-Bit Overflow Elimination up to `INT64_MAX`
- **Scenario:** `stake = 9,223,372,036,854,775,807` (`INT64_MAX`), `createdDay = 0`, `fullBondDays = 90`, `taperEndDays = 365`, `residualBondBps = 2000`.
- **Expected & Verified across all 7 languages:**
  - Day `90` (full bond): `9223372036854775807` (`bond_i64max_d90`)
  - Day `227` (mid-taper, intermediate product `1,018,260,272,868,767,249,148 > 2^64`): `5547439035984654248` (`bond_i64max_mid_taper_d227`), computed via portable 64x64->128 shift-subtract division in ISO C11/C++20, `math/bits.Mul64`+`Div64` in Go, `u128` in Rust, `BigInteger` in Java 21, `BigInt` in JS/TS, and arbitrary-precision `int` in Python 3.
  - Day `420` (permanent residual floor): `1844674407370955161` (`bond_i64max_floor`).

### Finding F6 — Bidirectional 3-Hop Collusion Elevation
- **Scenario:** Linear 7-edge invitation chain `n0 -> n1 -> n2 -> n3 -> n4 -> n5 -> n6 -> n7`, elevation originating at `n3` with `initialBoostBps = 2500`, `maxFlagDepth = 3`.
- **Expected & Verified:**
  - `6` peers propagated (`n2, n4, n1, n5, n0, n6`) (`chain_propagated == 6`).
  - Hop 1 (`n2`, `n4`): `1250` bps (`chain_hop1_boost == 1250`).
  - Hop 2 (`n1`, `n5`): `625` bps (`chain_hop2_boost == 625`).
  - Hop 3 (`n0`, `n6`): `312` bps (`chain_hop3_boost == 312`).
  - Hop 4 (`n7`): `0` bps (`chain_hop4_boost == 0`, strict hop-horizon cap).

---

## 2. Complete 34-Field Canonical Vector Ledger

All 7 implementations match `vectors/probation_tree_vectors.json` on every field:

| # | Field | Expected Exact Value | Category |
| - | --- | ---: | --- |
| 1 | `bond_d0` | `100` | Full bond window start |
| 2 | `bond_d90` | `100` | Full bond window inclusive end |
| 3 | `bond_d91` | `99` | First day of linear taper |
| 4 | `bond_mid_taper_d227` | `60` | Exact taper midpoint (`stake=100`) |
| 5 | `bond_d364` | `20` | Final taper day (`20 + floor(80/275)`) |
| 6 | `bond_d365` | `20` | Taper end / residual floor boundary |
| 7 | `bond_d420` | `20` | Post-year sleeper floor |
| 8 | `bond_d10000` | `20` | Multi-decade permanent floor |
| 9 | `bond_inactive_d10` | `20` | Inactive unslashed bond floor |
| 10 | `bond_slashed_d10` | `0` | Already-slashed bond returns `0` |
| 11 | `bond_h6_neg_taper` | `20` | Round-4 H6 negative taper bounds |
| 12 | `bond_h6_neg_created_rejected` | `true` | Round-4 H6 negative `createdDay` |
| 13 | `bond_backdate_rejected` | `true` | `currentDay < createdDay` rejection |
| 14 | `bond_i64max_d90` | `9223372036854775807` | `INT64_MAX` full bond |
| 15 | `bond_i64max_mid_taper_d227` | `5547439035984654248` | `INT64_MAX` 128-bit mid-taper |
| 16 | `bond_i64max_floor` | `1844674407370955161` | `INT64_MAX` 20% residual floor |
| 17 | `sleeper_first_slash` | `3` | Sleeper `stake=15` at Day `420` |
| 18 | `sleeper_second_slash` | `0` | Single-slash idempotence at Day `421` |
| 19 | `sleeper_backdate_atomic_ok` | `true` | Atomic backdate rejection at Day `19` |
| 20 | `c3_rehypothecation_blocked` | `true` | Reject `40` when available is `30` |
| 21 | `c3_sibling_allowed` | `true` | Allow exact remaining `30` on `worker-c` |
| 22 | `c3_slash_a_burned` | `14` | `20%` of `70` burned at Day `420` |
| 23 | `c3_inviter_rep_after` | `86` | `100 - 14 = 86` |
| 24 | `c3_inviter_locked_after` | `30` | `100 - 70 = 30` (sibling preserved) |
| 25 | `c3_reslash_a_burned` | `0` | Second slash burns `0` |
| 26 | `c3_reslash_locked_after` | `30` | Second slash keeps `locked == 30` |
| 27 | `c3_post_slash_overcommit_blocked` | `true` | Reject `57` when available is `56` |
| 28 | `c3_post_slash_valid_stake_ok` | `true` | Allow exact `56` (`locked == 86`) |
| 29 | `c3_invariant_holds` | `true` | Global collateral conservation verified |
| 30 | `chain_propagated` | `6` | 3-hop bidirectional BFS target count |
| 31 | `chain_hop1_boost` | `1250` | Hop-1 boost (`50%` of `2500`) |
| 32 | `chain_hop2_boost` | `625` | Hop-2 boost (`25%` of `2500`) |
| 33 | `chain_hop3_boost` | `312` | Hop-3 boost (`12.5%` of `2500`) |
| 34 | `chain_hop4_boost` | `0` | Hop-4 excluded (`> maxFlagDepth`) |

---

## 3. 7-Language Verification Summary

| Gate | Target | Sanitizers / Strict Flags | Result |
| --- | --- | --- | --- |
| 1 | MIT Clean-Room Hygiene | Zero local paths, zero secrets, zero non-MIT tags | PASS |
| 2 | JS / TypeScript ESM | `node --test` (7/7 tests) + `npm pack --dry-run` | PASS |
| 3 | Java 21 | `javac --release 21 -Xlint:all -Werror` | PASS |
| 4 | ISO C11 | `cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | PASS (0 ASan/UBSan findings) |
| 5 | ISO C++20 | `c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | PASS (0 ASan/UBSan findings) |
| 6 | Go 1.22+ | `go vet ./...` + `go test -race -count=1 ./...` | PASS (0 race findings) |
| 7 | Rust | `rustc --test -D warnings` + `rustc -O -D warnings` | PASS (0 warnings) |
| 8 | Python 3 | `PYTHONDONTWRITEBYTECODE=1` + `unittest` (6/6 tests) | PASS |
| 9 | 7-Way Parity & Vectors | `diff -u == 0 bytes` across all 7 languages + 34/34 vectors | PASS (`90bc96725d2d17bdcfff891ad752dd6f295f507b9c06c389db6e78e57a429aa3`, `880` bytes) |
