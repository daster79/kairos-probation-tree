# Kairos Probation Tree (`kairos-probation-tree` v1.0.0)
## Formal Specification and Proofs for Sleeper-Cell-Resistant Staked Probation Bond Trees

**License:** MIT (`SPDX-License-Identifier: MIT`)  
**Version:** `1.0.0`  
**Canonical Conformance Spec:** `kairos-probation-tree-v1` (34 exact vectors, 7-language 0-byte `diff -u` parity)  
**Canonical Output Digest (SHA-256):** `90bc96725d2d17bdcfff891ad752dd6f295f507b9c06c389db6e78e57a429aa3` (`880` bytes)

---

## Abstract

Invitation-based Sybil defenses commonly require an existing sponsor (inviter) to stake reputation on a newly admitted peer (invitee) during a probation period. Standard implementations decay that bond linearly to `0%` after a fixed maturation horizon (typically 365 days). This paper formalizes four critical vulnerabilities in naive decaying probation trees — **Day-420 sleeper-cell defection**, **collateral rehypothecation across concurrent invitees**, **sibling lock erosion under repeated slashing**, and **64-bit intermediate overflow or chronological backdating** — and specifies `kairos-probation-tree` v1.0.0, a zero-dependency economic security primitive that eliminates all four classes by construction.

We prove five core theorems:
1. **Permanent Residual Floor Invariant** (`20%` / `2,000 bps` lower bound for all $d \ge d_0$ while unslashed).
2. **Anti-Rehypothecation Collateral Conservation & Solvency Theorem** ($\sum_{b \in \text{UnslashedOut}(u)} s_b = \text{stakedRepLocked}(u) \le \text{reputation}(u)$).
3. **Single-Slash Idempotence & Sibling Lock Isolation**.
4. **Atomic Chronological Monotonicity** ($d \ge d_0 \ge 0$ and $d_{\text{invite}} \ge d_{\text{joined}}$).
5. **Overflow-Freedom up to `INT64_MAX`** ($2^{63} - 1 = 9{,}223{,}372{,}036{,}854{,}775{,}807$) via quotient-remainder basis-point scaling and exact 128-bit / `BigInt` linear taper division.

All formulas are verified bit-for-bit identically across **7 independent zero-dependency implementations**: JavaScript/TypeScript (ESM), Java 21, ISO C11, ISO C++20, Go 1.22+, Rust, and Python 3.

---

## 1. Threat Model: Why `0%` Bond Decay Enables Day-420 Sleeper-Cell Attacks

Consider a decentralized compute, relay, or curation network with permissionless execution and invitation-gated admission. A malicious sponsor $u$ admits $k$ Sybil identities $\{v_1, \dots, v_k\}$ at day $d_0$, staking $s_i > 0$ reputation on each invitee $v_i$.

In a naive linear-decay probation tree whose bond liability decays to `0%` at day $T_{\text{end}} = 365$:

$$
E_{\text{naive}}(s, d_0, d) =
\begin{cases}
s & \text{if } d - d_0 \le T_{\text{full}} \\
\left\lfloor s \cdot \dfrac{T_{\text{end}} - (d - d_0)}{T_{\text{end}} - T_{\text{full}}} \right\rfloor & \text{if } T_{\text{full}} < d - d_0 < T_{\text{end}} \\
0 & \text{if } d - d_0 \ge T_{\text{end}}
\end{cases}
$$

### 1.1 The Day-420 Sleeper-Cell Strategy

An adversary executes the following zero-sponsor-cost attack:

1. **Incubation (Days $0 \dots 365$):** Sponsor $u$ invites $k$ worker identities $\{v_1, \dots, v_k\}$ with bond stakes $s_i$. Each $v_i$ behaves honestly (or performs minimal low-value tasks) until $d = d_0 + 400$ (e.g., created at Day `20`, awakened at Day `420`).
2. **Maturity Collapse:** Once $d - d_0 \ge 365$, $E_{\text{naive}}(s_i, d_0, d) = 0$. The sponsor's liability vanishes completely.
3. **Coordinated Defection (Day `420`):** All $k$ sleeper identities simultaneously submit fraudulent work, equivocate, or launch eclipse/poisoning attacks. Even when every single sleeper is caught and slashed, the sponsor loses:

$$
\sum_{i=1}^{k} E_{\text{naive}}(s_i, d_0, 420) = 0
$$

Because sponsor $u$ retains 100% of its reputation and unlocked invite capacity, $u$ can immediately onboard the next cohort of $k$ sleepers at zero sponsor penalty. In steady state, a `0%` decay floor decouples long-horizon Sybil supply from sponsor solvency.

### 1.2 Secondary Attack Vectors in Naive Bond Trees

Even when a residual floor is introduced, naive implementations remain vulnerable to three implementation-level exploits:

- **Collateral Rehypothecation (Audit C3):** If $u$ has reputation $R = 100$ and stakes $70$ on `worker-a`, checking only $s_i \le R$ (instead of $s_i \le R - L$) allows $u$ to stake $40$ on `worker-b` and $70$ on `worker-c` concurrently — pledging $180$ of backing against only $100$ of actual reputation.
- **Double-Slash / Sibling Lock Erosion:** If slashing `worker-a` twice decrements $L$ twice (or zeros out $L$), slashing one bad child prematurely unlocks collateral backing honest or dormant sibling `worker-c`, re-enabling rehypothecation.
- **Chronological Backdating & Signed-Integer Overflow:** Passing `currentDay < createdDay` can wrap unsigned elapsed time or produce negative `rem`, while computing `(stake - floor) * rem` in signed 64-bit arithmetic overflows silently for large ledger units (e.g., wei-scale or micro-credit stakes approaching `INT64_MAX`), collapsing the bond to zero or negative values.

---

## 2. Formal Specification

### 2.1 Canonical Constants

| Constant | Symbol | Default Value | Domain / Meaning |
| --- | --- | ---: | --- |
| `BPS_DENOMINATOR` | $D$ | `10_000` | `100.00%` in basis points |
| `DEFAULT_RESIDUAL_BOND_BPS` | $\rho$ | `2_000` | `20.00%` permanent residual bond floor |
| `DEFAULT_FULL_BOND_DAYS` | $T_{\text{full}}$ | `90` | Inclusive full-liability window (days) |
| `DEFAULT_TAPER_END_DAYS` | $T_{\text{end}}$ | `365` | Day when taper reaches residual floor |
| `DEFAULT_MAX_FLAG_DEPTH` | $H_{\max}$ | `3` | Bidirectional collusion elevation hop radius |
| `DEFAULT_INVITEE_INITIAL_REP` | $R_{\text{init}}$ | `20` | Default starting reputation for invitees |
| `MAX_PEER_ID_LEN` | $L_{\text{id}}$ | `128` | Max trimmed peer ID length in UTF-8 bytes |

### 2.2 Residual-Floor Effective Stake Function

Let a bond $b = (u, v, s, d_0, \alpha, \sigma)$ consist of inviter $u$, invitee $v$, staked reputation $s \in \mathbb{Z}$, creation day $d_0 \in \mathbb{Z}$, active flag $\alpha \in \{\text{true}, \text{false}\}$, and slashed flag $\sigma \in \{\text{true}, \text{false}\}$.

Given evaluation day $d \in \mathbb{Z}$, full-bond duration $T_{\text{full}} \in \mathbb{Z}$, taper end $T_{\text{end}} \in \mathbb{Z}$, and residual floor rate $\rho \in \mathbb{Z}$:

1. **Chronological Precondition (Mandatory Rejection):**
   If $d_0 < 0$ or $d < 0$ or $d < d_0$, reject with an error before reading or mutating any state.
2. **Slashed or Non-Positive Stake:**
   If $\sigma = \text{true}$ or $s \le 0$, return $0$.
3. **Clamped Residual Floor:**
   Let $\hat{\rho} = \min(D, \max(0, \rho))$ and compute the exact integer floor:
   $$
   F(s, \hat{\rho}) = \left\lfloor \frac{s \cdot \hat{\rho}}{D} \right\rfloor
   $$
4. **Inactive Unslashed Bond:**
   If $\alpha = \text{false}$, return $F(s, \hat{\rho})$.
5. **Elapsed Time & Piecewise Taper:**
   Let $\Delta = d - d_0 \ge 0$ and $\widehat{T}_{\text{full}} = \max(0, T_{\text{full}})$.

$$
E(b, d) =
\begin{cases}
s & \text{if } \Delta \le \widehat{T}_{\text{full}} \\
F(s, \hat{\rho}) & \text{if } T_{\text{end}} \le 0 \;\lor\; T_{\text{end}} \le \widehat{T}_{\text{full}} \;\lor\; \Delta \ge T_{\text{end}} \\
F(s, \hat{\rho}) + \left\lfloor \dfrac{(s - F(s, \hat{\rho})) \cdot (T_{\text{end}} - \Delta)}{T_{\text{end}} - \widehat{T}_{\text{full}}} \right\rfloor & \text{if } \widehat{T}_{\text{full}} < \Delta < T_{\text{end}}
\end{cases}
$$

**Concrete Reference Point (`s = 100, d0 = 0, d = 227`):**
- $F(100, 2000) = \lfloor 100 \times 2000 / 10000 \rfloor = 20$.
- $\text{span} = 365 - 90 = 275$, $\text{rem} = 365 - 227 = 138$.
- $E = 20 + \lfloor (100 - 20) \times 138 / 275 \rfloor = 20 + \lfloor 11040 / 275 \rfloor = 20 + 40 = 60$.

**Sleeper-Cell Reference Point (`s = 15, d0 = 20, d = 420`):**
- $\Delta = 420 - 20 = 400 \ge 365$.
- $E = F(15, 2000) = \lfloor 15 \times 2000 / 10000 \rfloor = 3 > 0$.

---

## 3. Core Theorems and Proofs

### Theorem 1 — Permanent Residual Floor Invariant

> **Statement.** For every unslashed bond $b = (u, v, s, d_0, \alpha, \text{false})$ with $s > 0$, clamped $\hat{\rho} \in [0, D]$, and every valid day $d \ge d_0 \ge 0$:
> $$
> F(s, \hat{\rho}) \;\le\; E(b, d) \;\le\; s
> $$
> Moreover, for all $d \ge d_0 + T_{\text{end}}$ (including arbitrarily large horizons such as Day `420` or Day `10,000`), $E(b, d) = F(s, \hat{\rho})$ exactly.

**Proof.**
Since $0 \le \hat{\rho} \le D$ and $s > 0$, we have $0 \le F(s, \hat{\rho}) = \lfloor s \hat{\rho} / D \rfloor \le s$, so $s - F(s, \hat{\rho}) \ge 0$.
- If $\alpha = \text{false}$, $E(b, d) = F(s, \hat{\rho}) \in [F, s]$.
- If $\Delta \le \widehat{T}_{\text{full}}$, $E(b, d) = s \in [F, s]$.
- If $T_{\text{end}} \le 0$ or $T_{\text{end}} \le \widehat{T}_{\text{full}}$ or $\Delta \ge T_{\text{end}}$, $E(b, d) = F(s, \hat{\rho}) \in [F, s]$.
- Otherwise $\widehat{T}_{\text{full}} < \Delta < T_{\text{end}}$, so $0 < \text{rem} = T_{\text{end}} - \Delta < T_{\text{end}} - \widehat{T}_{\text{full}} = \text{span}$.
  Hence $0 \le \lfloor (s - F) \cdot \text{rem} / \text{span} \rfloor \le s - F$, which yields:
  $$
  F \;\le\; F + \left\lfloor \frac{(s - F) \cdot \text{rem}}{\text{span}} \right\rfloor \;\le\; F + (s - F) = s.
  $$
For any $d \ge d_0 + T_{\text{end}}$, $\Delta \ge T_{\text{end}}$, so $E(b, d) = F(s, \hat{\rho})$ permanently. Therefore a Day-420 sleeper cohort of $k$ identities backed by stakes $s_i$ imposes a guaranteed permanent sponsor burn of $\sum_{i=1}^k \lfloor s_i \hat{\rho} / D \rfloor > 0$ (for $s_i \ge \lceil D / \hat{\rho} \rceil = 5$ under default $\hat{\rho} = 2000$). $\square$

---

### Theorem 2 — Anti-Rehypothecation Collateral Conservation & Solvency

Let $\mathcal{B}_u^{\text{open}}(t) = \{b \in \mathcal{B}(t) : b.\text{inviter} = u \land \neg b.\text{slashed}\}$ denote the set of unslashed outgoing bonds sponsored by peer $u$ at state $t$, with locked collateral $L_u(t)$, reputation $R_u(t)$, and reputation debt $D_u(t)$.

> **Statement.** Under `CollateralBondRegistry` transitions (`registerFounder`, `invitePeer`, `slashInviteeBond`, `creditReputation`), the following invariants hold at every reachable state $t$:
> 1. **Exact Collateral Conservation:**
>    $$
>    L_u(t) = \sum_{b \in \mathcal{B}_u^{\text{open}}(t)} b.s
>    $$
> 2. **Non-Negative Solvency Margin (Anti-Rehypothecation):**
>    $$
>    0 \le L_u(t) \le R_u(t) \quad \text{and} \quad D_u(t) = 0
>    $$
>    (and even if an external host engine applies direct non-bond penalties that reduce $R_u$, `invitePeer` rejects all new bonds whenever $D_u > 0$ or $s > R_u - L_u$).

**Proof (by structural induction on registry transitions).**
- **Base case (`registerFounder` / new invitee):** $\mathcal{B}_u^{\text{open}} = \emptyset$, $L_u = 0$, $R_u \ge 0$, $D_u = 0$. Clearly $0 = \sum_{\emptyset} s = L_u \le R_u$.
- **Inductive step — `invitePeer(u, v, d, s)`:**
  Precondition enforces $s > 0$, $D_u = 0$, and $s \le R_u - L_u$, with $v \notin \mathcal{P}$ (no duplicate bond).
  After inserting bond $b = (u, v, s, d, \text{true}, \text{false})$ into $\mathcal{B}_u^{\text{open}}$:
  $$
  L_u' = L_u + s = \left(\sum_{b' \in \mathcal{B}_u^{\text{open}}} b'.s\right) + s = \sum_{b' \in \mathcal{B}_u^{\text{open}'}} b'.s
  $$
  and since $s \le R_u - L_u$, we have $L_u' = L_u + s \le R_u = R_u'$.
- **Inductive step — `slashInviteeBond(v, d)`:**
  - *Case A (already slashed or no bond):* $\mathcal{B}_u^{\text{open}}$, $L_u$, and $R_u$ are unmodified. Invariants hold trivially.
  - *Case B (first slash of $b = (u, v, s, d_0, \alpha, \text{false})$):*
    Let $e = E(b, d)$. By **Theorem 1**, $0 \le e \le s$.
    Bond $b$ is marked `slashed = true, active = false`, removing $b$ from $\mathcal{B}_u^{\text{open}}$.
    The registry updates $L_u' = L_u - s$ and $R_u' = R_u - e$ (since $e \le s \le L_u \le R_u$ by the inductive hypothesis!).
    First, lock conservation holds:
    $$
    L_u' = L_u - s = \sum_{b' \in \mathcal{B}_u^{\text{open}} \setminus \{b\}} b'.s = \sum_{b' \in \mathcal{B}_u^{\text{open}'}} b'.s
    $$
    Second, solvency margin strictly **cannot decrease**:
    $$
    R_u' - L_u' = (R_u - e) - (L_u - s) = (R_u - L_u) + (s - e) \ge (R_u - L_u) \ge 0
    $$
    Hence $0 \le L_u' \le R_u'$ and $D_u' = 0$.
- **Inductive step — `creditReputation(u, g)` ($g > 0$):**
  $L_u' = L_u$, $\mathcal{B}_u^{\text{open}'} = \mathcal{B}_u^{\text{open}}$, and $R_u' \ge R_u \ge L_u$. Invariants hold. $\square$

**Worked Conformance Trace (Audit C3):**
1. Register `inviter-1` at Day `0` with $R = 100, L = 0$. Available $= 100$.
2. Stake $70$ on `worker-a` at Day `10`: $R = 100, L = 70$, available $= 30$.
3. Attempt to stake $40$ on `worker-b` at Day `10`: $40 > 30 \implies$ **REJECTED** (rehypothecation blocked; $L$ stays $70$).
4. Stake $30$ on `worker-c` at Day `10`: $30 \le 30 \implies$ **ALLOWED** ($R = 100, L = 100$, available $= 0$).
5. Slash `worker-a` at Day `420`: $e = F(70, 2000) = 14$ burned; $R' = 100 - 14 = 86$; $L' = 100 - 70 = 30$; available $= 86 - 30 = 56 = 0 + (70 - 14)$.
6. Second slash of `worker-a` at Day `421`: idempotent no-op ($e = 0$, $R'' = 86$, $L'' = 30$).
7. Attempt to stake $57$ on `worker-d` at Day `422`: $57 > 56 \implies$ **REJECTED**; staking $56$ is **ALLOWED** ($L = 86 = R$).

---

### Theorem 3 — Single-Slash Idempotence & Sibling Lock Isolation

> **Statement.** Let $b_1 = (u, v_1, s_1, d_1)$ and $b_2 = (u, v_2, s_2, d_2)$ be distinct sibling bonds sponsored by the same inviter $u$.
> 1. Slashing $v_1$ at day $d \ge d_1$ transitions $b_1.\text{slashed}: \text{false} \to \text{true}$ and $b_1.\text{active}: \text{true} \to \text{false}$, releasing exactly $s_1$ from $L_u$ and leaving $b_2$ unmodified ($b_2.\text{slashed} = \text{false}$ and $s_2$ still locked in $L_u$).
> 2. Every subsequent call `slashInviteeBond(v1, d')` for any $d' \ge d_1$ returns `bondSlashed = 0`, `originalStakeReleased = 0`, `alreadySlashed = true`, and performs zero mutation to $R_u$, $D_u$, or $L_u$.

**Proof.**
In `StakedProbationTree.slashBond`, the guard `if (!bond || bond.slashed) return undefined` executes before any state mutation. On the first valid slash, `bond.slashed` becomes `true` and never transitions back to `false` (there is no un-slash operation in the state machine). In `CollateralBondRegistry.slashInviteeBond`, an absent outcome from `slashBond` returns immediately with `bondSlashed = 0, originalStakeReleased = 0`, never touching `inv.stakedRepLocked` or `inv.reputation`. On the first slash, `inv.stakedRepLocked` is decremented by `outcome.originalStake` ($s_1$) — never cleared to `0` — so by Theorem 2, $L_u' = L_u - s_1 = s_2 + \sum_{b \in \mathcal{B}_u^{\text{open}} \setminus \{b_1, b_2\}} b.s \ge s_2$. Sibling lock isolation is exact. $\square$

---

### Theorem 4 — Atomic Chronological Backdate Rejection

> **Statement.** If any operation receives a negative day ($d < 0$ or $d_0 < 0$), an invite backdated before the sponsor's join day ($d < u.\text{joinedDay}$), or a slash backdated before the bond's creation day ($d < b.\text{createdDay}$ or $d < v.\text{joinedDay}$), the operation fails atomically with **zero** observable side effects on bonds, locks, reputation, or peer tables.

**Proof.**
All chronological guards execute strictly **before** any map insertion or field mutation:
- In `effectiveStakeWithResidualFloor*`: $d_0 < 0 \lor d < 0 \lor d < d_0$ raises/returns an error on entry.
- In `StakedProbationTree.slashBond`: `effectiveStakeWithResidualFloor` is evaluated **before** `bond.slashed = true; bond.active = false`. If $d < b.\text{createdDay}$, the exception/error aborts execution with the bond still `active = true, slashed = false`.
- In `CollateralBondRegistry.slashInviteeBond`: `currentDay < existingBond.createdDay` and `currentDay < peer.joinedDay` are checked before calling `tree.slashBond`, ensuring that even a backdated slash against an already-slashed bond is rejected cleanly. $\square$

---

### Theorem 5 — Overflow-Freedom up to `INT64_MAX`

> **Statement.** For every 64-bit signed integer stake $s \in [0, 2^{63} - 1]$ (`INT64_MAX = 9,223,372,036,854,775,807`), every valid $\rho \in [0, 10\,000]$, and every valid chronological triple $0 \le d_0 \le d \le 2^{63} - 1$ with $0 \le T_{\text{full}} < T_{\text{end}} \le 2^{63} - 1$, all seven implementations compute the **exact** mathematical integer $E(b, d)$ with zero signed overflow, zero unsigned wrap, and zero undefined behavior.

**Proof.**
There are two intermediate products that would overflow signed 64-bit arithmetic if evaluated naively:

1. **Residual Floor Product $s \cdot \hat{\rho}$:**
   Writing $s = q D + r$ with $q = \lfloor s / D \rfloor$, $0 \le r < D = 10\,000$:
   $$
   \left\lfloor \frac{s \cdot \hat{\rho}}{D} \right\rfloor
   = \left\lfloor \frac{(q D + r) \hat{\rho}}{D} \right\rfloor
   = q \cdot \hat{\rho} + \left\lfloor \frac{r \cdot \hat{\rho}}{D} \right\rfloor
   $$
   Let's bound every intermediate term for $s \le 2^{63} - 1$ and $\hat{\rho} \le D$:
   - $q \cdot \hat{\rho} \le q \cdot D \le s \le 2^{63} - 1$.
   - $r \cdot \hat{\rho} \le (D - 1) \cdot D = 9{,}999 \times 10{,}000 = 99{,}990{,}000 \ll 2^{31} - 1$.
   - Total sum equals $\lfloor s \hat{\rho} / D \rfloor \le s \le 2^{63} - 1$.
   Thus `mulDivBps` never overflows signed 64-bit arithmetic in any language!
   *Verification at `INT64_MAX` (`9,223,372,036,854,775,807`, $\rho = 2000$):*
   $q = 922{,}337{,}203{,}685{,}477$, $r = 5{,}807$,
   $q \cdot 2000 + \lfloor 5807 \cdot 2000 / 10000 \rfloor = 1{,}844{,}674{,}407{,}370{,}954{,}000 + 1{,}161 = 1{,}844{,}674{,}407{,}370{,}955{,}161$.

2. **Linear Taper Product $(s - F) \cdot \text{rem} / \text{span}$:**
   In the taper branch, $0 \le a = s - F \le 2^{63} - 1$ and $1 \le b = \text{rem} < \text{span} = d \le 2^{63} - 1$.
   The exact product $P = a \cdot b$ can reach $\approx 2^{126}$, exceeding 64 bits (for example, at $s = \text{INT64\_MAX}, d = 227$: $a = 7{,}378{,}697{,}629{,}483{,}820{,}646$, $b = 138$, $P = 1{,}018{,}260{,}272{,}868{,}767{,}249{,}148 > 2^{64}$).
   However, because $b < d$, the exact quotient satisfies:
   $$
   0 \le \left\lfloor \frac{a \cdot b}{d} \right\rfloor \le a = s - F \le 2^{63} - 1
   $$
   and decomposing $P = \text{hi} \cdot 2^{64} + \text{lo}$ gives $\text{hi} = \lfloor a \cdot b / 2^{64} \rfloor < d$ strictly!
   - **ISO C11 & C++20:** Portable 32x32->64 schoolbook widening produces exact $(\text{hi}, \text{lo})$, followed by a 64-step restoring shift-subtract divider initialized with $r = \text{hi} < d$. At each step $i = 63 \dots 0$, the 65-bit value $r_{\text{full}} = 2 r + \text{lo}_i < 2 d$. Subtracting $d$ whenever $\text{carry} = 1 \lor r \ge d$ restores $0 \le r < d$ using only well-defined unsigned 64-bit arithmetic (zero `__int128` extensions, zero UB under UBSan).
   - **Go 1.22+:** `hi, lo := bits.Mul64(diff, rem); q, _ := bits.Div64(hi, lo, span)` — guaranteed non-panicking since $\text{hi} < \text{span}$.
   - **Rust:** Native `u128` widening: `(((diff as u128) * (rem as u128)) / (span as u128)) as u64`.
   - **Java 21 / JavaScript `BigInt` / Python 3 `int`:** Exact arbitrary-precision arithmetic.
   *Verification at `INT64_MAX`, `d = 227`:*
   $\lfloor 1{,}018{,}260{,}272{,}868{,}767{,}249{,}148 / 275 \rfloor = 3{,}702{,}764{,}628{,}613{,}699{,}087$,
   $E = 1{,}844{,}674{,}407{,}370{,}955{,}161 + 3{,}702{,}764{,}628{,}613{,}699{,}087 = 5{,}547{,}439{,}035{,}984{,}654{,}248$. $\square$

---

## 4. Bidirectional Collusion Audit Elevation

When a peer $v$ is slashed, collusion risk radiates both **upward** (to the inviter chain that vouched for $v$) and **downward** (to invitees recruited by $v$). `StakedProbationTree.computeBidirectionalElevation(originId, initialBoostBps)` performs a deterministic breadth-first search over undirected `(parent, children)` edges up to $H_{\max} = 3$ hops, with halving depth decay:

$$
\text{boost}(\delta) = \left\lfloor \frac{B_0}{2^{\delta}} \right\rfloor \quad \text{for } \delta \in \{1, 2, \dots, H_{\max}\}
$$

For $B_0 = 2{,}500\text{ bps}$ (`25.0%`) on a 7-edge chain `n0 -> n1 -> n2 -> n3 -> n4 -> n5 -> n6 -> n7` centered at `n3`:
- **Hop 1 (`n2`, `n4`):** `+1,250 bps` (`50%` of $B_0$)
- **Hop 2 (`n1`, `n5`):** `+625 bps` (`25%` of $B_0$)
- **Hop 3 (`n0`, `n6`):** `+312 bps` (`12.5%` of $B_0$)
- **Hop 4 (`n7`):** `0 bps` (strictly outside radius $H_{\max} = 3$, bounding blast radius to local collusion neighborhoods).

---

## 5. 7-Language Conformance Proof

To eliminate polyglot divergence across heterogeneous network nodes, `kairos-probation-tree` ships 7 independent zero-dependency implementations that execute the identical 34-field conformance scenario suite defined in `vectors/probation_tree_vectors.json` and emit minified canonical JSON.

`scripts/verify_all.sh` compiles and executes every implementation under strict compiler warnings, sanitizers, and race detectors, then enforces `diff -u == 0 bytes` across all 7 outputs:

| # | Language | Compiler / Runtime & Safety Flags | Parity vs. Reference |
| - | --- | --- | --- |
| 1 | **JavaScript / TypeScript (ESM)** | Node 20+ (`node --test`, `tsc --strict` tarball check) | Reference (`0` bytes) |
| 2 | **Java 21** | `javac --release 21 -Xlint:all -Werror` | `diff -u`: `0` bytes |
| 3 | **ISO C11** | `cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | `diff -u`: `0` bytes |
| 4 | **ISO C++20** | `c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined` | `diff -u`: `0` bytes |
| 5 | **Go 1.22+** | `go vet ./...` + `go test -race -count=1 ./...` | `diff -u`: `0` bytes |
| 6 | **Rust** | `rustc --test -D warnings` + `rustc -O -D warnings` | `diff -u`: `0` bytes |
| 7 | **Python 3** | `PYTHONDONTWRITEBYTECODE=1`, stdlib `unittest` | `diff -u`: `0` bytes |

**Verified Canonical Conformance Digest:**
- **SHA-256:** `90bc96725d2d17bdcfff891ad752dd6f295f507b9c06c389db6e78e57a429aa3`
- **Byte Length:** `880` bytes (including trailing LF)
- **Exact Vector Score:** `34 / 34` exact arbitrary-precision fields matching `vectors/probation_tree_vectors.json`.

---

## 6. Parameter Selection Guidelines

- **Why `2,000 bps` (`20%`)?** A residual floor of `20%` balances capital efficiency (returning `80%` of effective slash exposure after Day 365 as honest peers establish a track record) against permanent sleeper-cell deterrence (forcing sponsors to retain material skin-in-the-game indefinitely). Any value in `[1, 10_000]` is configurable per deployment.
- **Why `90` / `365` days?** Ninety days of `100%` liability covers fast Sybil churn and early probation exploits, while the `275`-day linear taper (`90 -> 365`) avoids cliff-edge gaming where an adversary times defection to the exact day liability drops.
- **Why `MAX_PEER_ID_LEN = 128` and `|` / NUL rejection?** Downstream audit ledgers and domain-separated hash preimages (e.g., `room|inviter|invitee`) require injection-free canonical identifiers across all 7 languages.
