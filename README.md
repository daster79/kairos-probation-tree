# `kairos-probation-tree` (v1.0.0)

**Sleeper-Cell-Resistant Staked Probation Bond Tree** — zero-dependency MIT open-source specification and **7-language bit-for-bit conformant** reference implementations (**JavaScript/TypeScript ESM**, **Java 21**, **ISO C11**, **ISO C++20**, **Go 1.22+**, **Rust**, and **Python 3**).

[![CI](https://github.com/daster79/kairos-probation-tree/actions/workflows/ci.yml/badge.svg)](https://github.com/daster79/kairos-probation-tree/actions/workflows/ci.yml)
[![npm](https://img.shields.io/npm/v/kairos-probation-tree)](https://www.npmjs.com/package/kairos-probation-tree)
[![Release v1.0.0](https://img.shields.io/badge/release-v1.0.0-blue)](https://github.com/daster79/kairos-probation-tree/releases/tag/v1.0.0)
[![Go Reference](https://pkg.go.dev/badge/github.com/daster79/kairos-probation-tree/go.svg)](https://pkg.go.dev/github.com/daster79/kairos-probation-tree/go)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

- **npm package (Node.js / TypeScript ESM + `.d.ts`):** https://www.npmjs.com/package/kairos-probation-tree (`npm install kairos-probation-tree`)
- **GitHub release & `SHA256SUMS.txt`:** https://github.com/daster79/kairos-probation-tree/releases/tag/v1.0.0
- **Go module (`go/v1.0.0`):** `go get github.com/daster79/kairos-probation-tree/go@v1.0.0`
- **Formal whitepaper & proofs:** [`WHITEPAPER.md`](./WHITEPAPER.md) | **Tests & findings:** [`TESTS_AND_FINDINGS.md`](./TESTS_AND_FINDINGS.md)

---

## Why `kairos-probation-tree`?

Naive staked-invitation Sybil defenses decay a sponsor's bond to `0%` after 365 days, enabling **Day-420 sleeper-cell attacks** where an adversary incubates Sybils for a year and defects at zero sponsor penalty. Naive registries also suffer from **collateral rehypothecation** (pledging the same reputation across multiple invitees), **sibling lock erosion** on repeated slashes, **chronological backdating**, and **64-bit integer overflow** at large ledger scales.

`kairos-probation-tree` solves all five by construction:

| Guarantee | Mechanism | Verified Vector |
| --- | --- | --- |
| **Sleeper-Cell Resistance** | Permanent `20%` (`2,000 bps`) residual bond floor past Day 365 | `stake=15, d0=20, d=420 -> 3` |
| **Linear Taper Precision** | Exact floor-preserving integer taper across Days `90..365` | `stake=100, d0=0, d=227 -> 60` |
| **Overflow-Free to `INT64_MAX`** | Quotient-remainder BPS + 128-bit / `BigInt` exact division | `INT64_MAX` mid-taper `-> 5547439035984654248`, floor `-> 1844674407370955161` |
| **Anti-Rehypothecation Locking** | Strict `available = reputation - stakedRepLocked` enforcement | `rep=100`, stake `70` OK, stake `40` rejected, stake `30` OK |
| **Single-Slash & Sibling Isolation** | One-time bond burn; only slashed child's `originalStake` unlocks | Slash `worker-a` (`14` burned, `rep=86, locked=30`); 2nd slash -> `0`, `locked=30` |
| **Atomic Backdate Rejection** | Pre-mutation guard `currentDay >= createdDay >= 0` | Slash at `d=19 < createdDay=20` fails with zero state change |
| **3-Hop Bidirectional Elevation** | Undirected BFS across parents & children (`50% / 25% / 12.5%`) | 7-edge chain from `n3`, `2500 bps` -> `6` targets (`1250 / 625 / 312 / 0`) |

---

## Quick Start (Node.js 20+ / TypeScript ESM)

```bash
npm install kairos-probation-tree
```

Zero runtime dependencies. Includes bundled strict TypeScript declarations (`src/index.d.ts`).

```ts
import {
  CollateralBondRegistry,
  StakedProbationTree,
  effectiveStakeWithResidualFloor,
  effectiveStakeWithResidualFloorBigInt,
} from "kairos-probation-tree";

// 1. Exact taper & permanent 20% residual floor (including INT64_MAX via BigInt)
const midTaper = effectiveStakeWithResidualFloor(
  { stakedReputation: 100, createdDay: 0, active: true, slashed: false },
  227,
); // 60

const maxFloor = effectiveStakeWithResidualFloorBigInt(
  9223372036854775807n,
  0n,
  420n,
  true,
  false,
); // 1844674407370955161n

// 2. Anti-rehypothecation collateral locking + sibling lock isolation
const registry = new CollateralBondRegistry();
registry.registerFounder("inviter-1", 0, 100);
registry.invitePeer("inviter-1", "worker-a", 10, 70); // locked=70, available=30
// registry.invitePeer("inviter-1", "worker-b", 10, 40); // throws: available=30 < 40
registry.invitePeer("inviter-1", "worker-c", 10, 30); // locked=100, available=0

// Sleeper defection by worker-a at Day 420: burns 20% floor (14), releases only worker-a's 70 lock
const slash1 = registry.slashInviteeBond("worker-a", 420);
// { bondSlashed: 14, inviterReputationAfter: 86, inviterLockedAfter: 30, inviterAvailableAfter: 56 }

// Repeated slash is idempotent and preserves worker-c's locked collateral (30)
const slash2 = registry.slashInviteeBond("worker-a", 421);
// { bondSlashed: 0, alreadySlashed: true, inviterReputationAfter: 86, inviterLockedAfter: 30 }

// 3. Standalone probation tree (sleeper-cell slash + 3-hop bidirectional audit elevation)
const tree = new StakedProbationTree();
tree.recordInvite("peer-gamma-03", "sleeper-cell-05", 20, 15);
const outcome = tree.slashBond("sleeper-cell-05", 420); // { effectiveSlashed: 3, originalStake: 15 }
```

---

## Exported JS/TS API

- **Constants:** `BPS_DENOMINATOR` (`10000`), `DEFAULT_RESIDUAL_BOND_BPS` (`2000`), `DEFAULT_FULL_BOND_DAYS` (`90`), `DEFAULT_TAPER_END_DAYS` (`365`), `DEFAULT_MAX_FLAG_DEPTH` (`3`), `DEFAULT_INVITEE_INITIAL_REP` (`20`), `MAX_PEER_ID_LEN` (`128`)
- **Pure Functions:**
  - `effectiveStakeWithResidualFloorBigInt(stakedReputation, createdDay, currentDay, active, slashed, fullBondDays?, taperEndDays?, residualBondBps?)`
  - `effectiveStakeWithResidualFloor(bond, currentDay, fullBondDays?, taperEndDays?, residualBondBps?)`
- **Classes:**
  - `StakedProbationTree` — `recordInvite`, `getBond`, `getInviter`, `getChildren`, `bondCount`, `effectiveBondStake`, `slashBond`, `computeBidirectionalElevation`
  - `CollateralBondRegistry` — `registerFounder`, `invitePeer`, `slashInviteeBond`, `creditReputation`, `getPeer`, `getBond`, `getChildren`, `availableReputation`, `effectiveBondStake`, `computeBidirectionalElevation`, `peerCount`, `bondCount`, `verifyCollateralInvariant`

---

## 7-Language Implementations (Zero External Dependencies)

Every language target is completely self-contained and emits byte-for-byte identical canonical JSON:

| Language | Source Path | Verification Command |
| --- | --- | --- |
| **JavaScript / TypeScript ESM** | `src/index.mjs`, `src/index.d.ts` | `npm test && node test/emit_conformance.mjs` |
| **Java 21** | `java21/src/main/java/org/kairos/probation/KairosProbationTree.java` | `javac --release 21 -Xlint:all -Werror ... && java org.kairos.probation.KairosProbationTree` |
| **ISO C11** | `c11/kairos_probation_tree.c` | `cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined ...` |
| **ISO C++20** | `cpp20/kairos_probation_tree.cpp` | `c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined ...` |
| **Go 1.22+** | `go/probation.go`, `go/cmd/emit/main.go` | `cd go && go vet ./... && go test -race -count=1 ./... && go run ./cmd/emit` |
| **Rust** | `rust/kairos_probation_tree.rs` | `rustc --test -D warnings ... && rustc -O -D warnings ...` |
| **Python 3** | `python/kairos_probation_tree.py` | `PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s python -p 'test_*.py' -v` |

---

## Reproducible Verification

Run the complete 9-gate verification suite (MIT hygiene + all 7 languages + 7-way `0`-byte `diff -u` parity + 34/34 vector validation + `npm pack --dry-run`):

```bash
bash scripts/verify_all.sh
# or:
make verify
```

**Canonical Conformance JSON Digest (all 7 languages):**
- **SHA-256:** `90bc96725d2d17bdcfff891ad752dd6f295f507b9c06c389db6e78e57a429aa3` (`880` bytes)
- **Vectors:** `vectors/probation_tree_vectors.json` (`34 / 34` exact matches)

---

## Documentation

- [WHITEPAPER.md](WHITEPAPER.md) — Formal specification, threat model, and proofs (Residual Floor, Collateral Conservation & Solvency, Single-Slash Sibling Isolation, Atomic Backdate Rejection, `INT64_MAX` Overflow Freedom).
- [TESTS_AND_FINDINGS.md](TESTS_AND_FINDINGS.md) — Complete 34-vector conformance ledger, adversarial test findings, and cross-language verification evidence.
- [SECURITY.md](SECURITY.md) — Security invariants and vulnerability disclosure policy.
- [CITATION.cff](CITATION.cff) — Academic citation metadata.

---

## License

Licensed under the [MIT License](LICENSE). Copyright (c) 2026 Kairos Rails Contributors.
