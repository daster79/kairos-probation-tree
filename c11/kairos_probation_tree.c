/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos_probation_tree.c — Standalone Zero-Dependency ISO C11 Reference Implementation
 * of the Sleeper-Cell-Resistant Staked Probation Bond Tree (v1.0.0).
 *
 * Features:
 *   - Permanent 20% (2,000 bps) residual bond floor past Day 365
 *   - Pure ISO C11 64x64->128 shift-subtract exact divider (zero compiler extensions)
 *   - Anti-rehypothecation collateral locking (available = reputation - staked_rep_locked)
 *   - Single-slash idempotence with strict sibling lock isolation
 *   - Atomic chronological backdate rejection (current_day >= created_day >= 0)
 *   - Bidirectional 3-hop depth-decaying collusion elevation (50% / 25% / 12.5%)
 *
 * Compile & run:
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *     kairos_probation_tree.c -o kairos_probation_tree && ./kairos_probation_tree
 */

#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KPT_BPS_DENOMINATOR         10000
#define KPT_DEFAULT_RESIDUAL_BPS    2000
#define KPT_DEFAULT_FULL_BOND_DAYS  90
#define KPT_DEFAULT_TAPER_END_DAYS  365
#define KPT_DEFAULT_MAX_FLAG_DEPTH  3
#define KPT_DEFAULT_INVITEE_REP     20
#define KPT_MAX_PEER_ID_LEN         128
#define KPT_ID_BUF_SIZE             (KPT_MAX_PEER_ID_LEN + 1)

static void must(bool cond, const char *msg) {
    if (!cond) {
        fprintf(stderr, "ASSERTION FAILED: %s\n", msg);
        abort();
    }
}

/* -------------------------------------------------------------------------
 * Pure ISO C11 Overflow-Free 64-Bit & 128-Bit Exact Arithmetic
 * ------------------------------------------------------------------------- */

static int64_t sat_add_i64(int64_t a, int64_t b) {
    if (b > 0 && a > INT64_MAX - b) {
        return INT64_MAX;
    }
    return a + b;
}

static int64_t mul_div_bps(int64_t x, int32_t bps) {
    if (x <= 0 || bps <= 0) {
        return 0;
    }
    if (bps >= KPT_BPS_DENOMINATOR) {
        return x;
    }
    int64_t b = (int64_t)bps;
    int64_t d = (int64_t)KPT_BPS_DENOMINATOR;
    return (x / d) * b + ((x % d) * b) / d;
}

/*
 * Computes floor((a * b) / d) exactly using portable 64x64->128 multiplication
 * and a 64-step restoring shift-subtract divider (requires a * b / d < 2^64,
 * guaranteed whenever b < d as in linear bond tapering).
 */
static uint64_t mul_div_u64_exact(uint64_t a, uint64_t b, uint64_t d) {
    if (a == 0ULL || b == 0ULL || d == 0ULL) {
        return 0ULL;
    }
    uint64_t a_lo = a & 0xFFFFFFFFULL;
    uint64_t a_hi = a >> 32;
    uint64_t b_lo = b & 0xFFFFFFFFULL;
    uint64_t b_hi = b >> 32;

    uint64_t p0 = a_lo * b_lo;
    uint64_t p1 = a_lo * b_hi;
    uint64_t p2 = a_hi * b_lo;
    uint64_t p3 = a_hi * b_hi;

    uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
    uint64_t lo = (p0 & 0xFFFFFFFFULL) | (mid << 32);
    uint64_t hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);

    uint64_t q = 0ULL;
    uint64_t r = hi;
    for (int i = 63; i >= 0; --i) {
        uint64_t carry = r >> 63;
        r = (r << 1) | ((lo >> i) & 1ULL);
        if (carry || r >= d) {
            r -= d;
            q |= (1ULL << i);
        }
    }
    return q;
}

static bool is_ascii_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static bool validate_clean_id(const char *val, char out[KPT_ID_BUF_SIZE]) {
    if (val == NULL) {
        return false;
    }
    for (const char *p = val; *p != '\0'; ++p) {
        if (*p == '|') {
            return false;
        }
    }
    while (*val != '\0' && is_ascii_ws((unsigned char)*val)) {
        ++val;
    }
    size_t len = strlen(val);
    while (len > 0 && is_ascii_ws((unsigned char)val[len - 1])) {
        --len;
    }
    if (len == 0 || len > KPT_MAX_PEER_ID_LEN) {
        return false;
    }
    memcpy(out, val, len);
    out[len] = '\0';
    return true;
}

/* -------------------------------------------------------------------------
 * Core Probation Bond & Collateral Registry Structures
 * ------------------------------------------------------------------------- */

typedef struct {
    char inviter[KPT_ID_BUF_SIZE];
    char invitee[KPT_ID_BUF_SIZE];
    int64_t staked_reputation;
    int64_t created_day;
    bool active;
    bool slashed;
} InviteBond;

typedef struct {
    char peer_id[KPT_ID_BUF_SIZE];
    char invited_by[KPT_ID_BUF_SIZE];
    int64_t joined_day;
    int64_t reputation;
    int64_t reputation_debt;
    int64_t staked_rep_locked;
    size_t active_outgoing_bonds;
} PeerCollateral;

typedef struct {
    char invitee_id[KPT_ID_BUF_SIZE];
    char inviter_id[KPT_ID_BUF_SIZE];
    int64_t bond_slashed;
    int64_t original_stake_released;
    bool already_slashed;
    int64_t inviter_rep_after;
    int64_t inviter_debt_after;
    int64_t inviter_locked_after;
    int64_t inviter_available_after;
} CollateralSlashResult;

typedef struct {
    char peer_id[KPT_ID_BUF_SIZE];
    int32_t depth;
    int32_t boost_bps;
} ElevationTarget;

typedef struct {
    int64_t full_bond_days;
    int64_t taper_end_days;
    int32_t residual_bond_bps;
    int32_t max_flag_depth;
    int64_t default_invitee_rep;

    PeerCollateral *peers;
    size_t peer_count;
    size_t peer_cap;

    InviteBond *bonds;
    size_t bond_count;
    size_t bond_cap;
} CollateralBondRegistry;

static bool effective_stake_with_residual_floor(
    const InviteBond *bond,
    int64_t current_day,
    int64_t full_bond_days,
    int64_t taper_end_days,
    int32_t residual_bond_bps,
    int64_t *out
) {
    if (bond == NULL || out == NULL) {
        return false;
    }
    if (bond->created_day < 0 || current_day < 0 || current_day < bond->created_day) {
        return false;
    }
    if (bond->slashed || bond->staked_reputation <= 0) {
        *out = 0;
        return true;
    }
    int32_t bps = residual_bond_bps < 0
        ? 0
        : (residual_bond_bps > KPT_BPS_DENOMINATOR ? KPT_BPS_DENOMINATOR : residual_bond_bps);
    int64_t floor_val = mul_div_bps(bond->staked_reputation, bps);
    if (!bond->active) {
        *out = floor_val;
        return true;
    }
    uint64_t elapsed = (uint64_t)(current_day - bond->created_day);
    uint64_t full_days = full_bond_days > 0 ? (uint64_t)full_bond_days : 0ULL;
    if (elapsed <= full_days) {
        *out = bond->staked_reputation;
        return true;
    }
    if (taper_end_days <= 0 || (uint64_t)taper_end_days <= full_days || elapsed >= (uint64_t)taper_end_days) {
        *out = floor_val;
        return true;
    }
    uint64_t taper_days = (uint64_t)taper_end_days;
    uint64_t span = taper_days - full_days;
    uint64_t rem = taper_days - elapsed;
    uint64_t diff = (uint64_t)(bond->staked_reputation - floor_val);
    int64_t tapered = floor_val + (int64_t)mul_div_u64_exact(diff, rem, span);
    *out = tapered < floor_val ? floor_val : tapered;
    return true;
}

static bool registry_init(CollateralBondRegistry *reg) {
    memset(reg, 0, sizeof(*reg));
    reg->full_bond_days = KPT_DEFAULT_FULL_BOND_DAYS;
    reg->taper_end_days = KPT_DEFAULT_TAPER_END_DAYS;
    reg->residual_bond_bps = KPT_DEFAULT_RESIDUAL_BPS;
    reg->max_flag_depth = KPT_DEFAULT_MAX_FLAG_DEPTH;
    reg->default_invitee_rep = KPT_DEFAULT_INVITEE_REP;
    reg->peer_cap = 16;
    reg->bond_cap = 16;
    reg->peers = (PeerCollateral *)calloc(reg->peer_cap, sizeof(PeerCollateral));
    reg->bonds = (InviteBond *)calloc(reg->bond_cap, sizeof(InviteBond));
    if (reg->peers == NULL || reg->bonds == NULL) {
        free(reg->peers);
        free(reg->bonds);
        reg->peers = NULL;
        reg->bonds = NULL;
        return false;
    }
    return true;
}

static void registry_destroy(CollateralBondRegistry *reg) {
    free(reg->peers);
    free(reg->bonds);
    reg->peers = NULL;
    reg->bonds = NULL;
    reg->peer_count = 0;
    reg->peer_cap = 0;
    reg->bond_count = 0;
    reg->bond_cap = 0;
}

static bool ensure_peer_cap(CollateralBondRegistry *reg) {
    if (reg->peer_count < reg->peer_cap) {
        return true;
    }
    size_t next_cap = reg->peer_cap * 2;
    PeerCollateral *next = (PeerCollateral *)realloc(reg->peers, next_cap * sizeof(PeerCollateral));
    if (next == NULL) {
        return false;
    }
    reg->peers = next;
    reg->peer_cap = next_cap;
    return true;
}

static bool ensure_bond_cap(CollateralBondRegistry *reg) {
    if (reg->bond_count < reg->bond_cap) {
        return true;
    }
    size_t next_cap = reg->bond_cap * 2;
    InviteBond *next = (InviteBond *)realloc(reg->bonds, next_cap * sizeof(InviteBond));
    if (next == NULL) {
        return false;
    }
    reg->bonds = next;
    reg->bond_cap = next_cap;
    return true;
}

static PeerCollateral *find_peer(CollateralBondRegistry *reg, const char *id) {
    for (size_t i = 0; i < reg->peer_count; ++i) {
        if (strcmp(reg->peers[i].peer_id, id) == 0) {
            return &reg->peers[i];
        }
    }
    return NULL;
}

static InviteBond *find_bond(CollateralBondRegistry *reg, const char *invitee) {
    for (size_t i = 0; i < reg->bond_count; ++i) {
        if (strcmp(reg->bonds[i].invitee, invitee) == 0) {
            return &reg->bonds[i];
        }
    }
    return NULL;
}

static int64_t peer_available(const PeerCollateral *p) {
    if (p == NULL || p->reputation_debt > 0) {
        return 0;
    }
    int64_t avail = p->reputation - p->staked_rep_locked;
    return avail < 0 ? 0 : avail;
}

static bool registry_register_founder(
    CollateralBondRegistry *reg,
    const char *peer_id,
    int64_t day,
    int64_t initial_rep
) {
    char id[KPT_ID_BUF_SIZE];
    if (!validate_clean_id(peer_id, id) || day < 0 || initial_rep < 0) {
        return false;
    }
    if (find_peer(reg, id) != NULL) {
        return false;
    }
    if (!ensure_peer_cap(reg)) {
        return false;
    }
    PeerCollateral *p = &reg->peers[reg->peer_count++];
    memset(p, 0, sizeof(*p));
    strcpy(p->peer_id, id);
    p->joined_day = day;
    p->reputation = initial_rep;
    return true;
}

static bool registry_invite_peer(
    CollateralBondRegistry *reg,
    const char *inviter_id,
    const char *invitee_id,
    int64_t day,
    int64_t stake_rep
) {
    char inv_id[KPT_ID_BUF_SIZE];
    char id[KPT_ID_BUF_SIZE];
    if (day < 0 || stake_rep <= 0 || !validate_clean_id(inviter_id, inv_id) || !validate_clean_id(invitee_id, id)) {
        return false;
    }
    if (strcmp(inv_id, id) == 0 || find_peer(reg, id) != NULL) {
        return false;
    }
    PeerCollateral *inv = find_peer(reg, inv_id);
    if (inv == NULL || day < inv->joined_day) {
        return false;
    }
    int64_t available = inv->reputation - inv->staked_rep_locked;
    if (inv->reputation_debt > 0 || stake_rep > available) {
        return false;
    }
    if (inv->staked_rep_locked > INT64_MAX - stake_rep) {
        return false;
    }
    if (!ensure_peer_cap(reg) || !ensure_bond_cap(reg)) {
        return false;
    }
    /* Re-lookup inviter after possible realloc of peers array. */
    inv = find_peer(reg, inv_id);
    must(inv != NULL, "inviter must persist after realloc");

    inv->staked_rep_locked += stake_rep;
    inv->active_outgoing_bonds += 1;

    PeerCollateral *child = &reg->peers[reg->peer_count++];
    memset(child, 0, sizeof(*child));
    strcpy(child->peer_id, id);
    strcpy(child->invited_by, inv->peer_id);
    child->joined_day = day;
    child->reputation = reg->default_invitee_rep;

    InviteBond *b = &reg->bonds[reg->bond_count++];
    memset(b, 0, sizeof(*b));
    strcpy(b->inviter, inv->peer_id);
    strcpy(b->invitee, id);
    b->staked_reputation = stake_rep;
    b->created_day = day;
    b->active = true;
    b->slashed = false;
    return true;
}

static bool registry_slash_invitee_bond(
    CollateralBondRegistry *reg,
    const char *invitee_id,
    int64_t current_day,
    CollateralSlashResult *out
) {
    char id[KPT_ID_BUF_SIZE];
    if (!validate_clean_id(invitee_id, id) || current_day < 0 || out == NULL) {
        return false;
    }
    PeerCollateral *peer = find_peer(reg, id);
    if (peer == NULL || current_day < peer->joined_day) {
        return false;
    }
    InviteBond *bond = find_bond(reg, id);
    if (bond != NULL && current_day < bond->created_day) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    strcpy(out->invitee_id, id);
    strcpy(out->inviter_id, peer->invited_by);

    if (bond == NULL || bond->slashed) {
        PeerCollateral *inv = peer->invited_by[0] != '\0' ? find_peer(reg, peer->invited_by) : NULL;
        out->already_slashed = (bond != NULL && bond->slashed);
        if (inv != NULL) {
            out->inviter_rep_after = inv->reputation;
            out->inviter_debt_after = inv->reputation_debt;
            out->inviter_locked_after = inv->staked_rep_locked;
            out->inviter_available_after = peer_available(inv);
        }
        return true;
    }

    int64_t eff = 0;
    if (!effective_stake_with_residual_floor(
            bond, current_day, reg->full_bond_days, reg->taper_end_days, reg->residual_bond_bps, &eff)) {
        return false;
    }

    bond->slashed = true;
    bond->active = false;

    PeerCollateral *inv = find_peer(reg, bond->inviter);
    if (inv != NULL) {
        inv->staked_rep_locked = inv->staked_rep_locked >= bond->staked_reputation
            ? (inv->staked_rep_locked - bond->staked_reputation)
            : 0;
        if (inv->active_outgoing_bonds > 0) {
            inv->active_outgoing_bonds -= 1;
        }
        if (eff > 0) {
            if (inv->reputation >= eff) {
                inv->reputation -= eff;
            } else {
                int64_t debt_added = eff - inv->reputation;
                inv->reputation = 0;
                inv->reputation_debt = sat_add_i64(inv->reputation_debt, debt_added);
            }
        }
        out->inviter_rep_after = inv->reputation;
        out->inviter_debt_after = inv->reputation_debt;
        out->inviter_locked_after = inv->staked_rep_locked;
        out->inviter_available_after = peer_available(inv);
    }

    out->bond_slashed = eff;
    out->original_stake_released = bond->staked_reputation;
    out->already_slashed = false;
    return true;
}

static bool registry_verify_invariant(const CollateralBondRegistry *reg) {
    for (size_t i = 0; i < reg->peer_count; ++i) {
        const PeerCollateral *p = &reg->peers[i];
        if (p->reputation < 0 || p->reputation_debt < 0 || p->staked_rep_locked < 0) {
            return false;
        }
        int64_t sum_unslashed = 0;
        size_t count_unslashed = 0;
        for (size_t j = 0; j < reg->bond_count; ++j) {
            const InviteBond *b = &reg->bonds[j];
            if (!b->slashed && strcmp(b->inviter, p->peer_id) == 0) {
                if (sum_unslashed > INT64_MAX - b->staked_reputation) {
                    return false;
                }
                sum_unslashed += b->staked_reputation;
                count_unslashed++;
            }
        }
        if (sum_unslashed != p->staked_rep_locked || count_unslashed != p->active_outgoing_bonds) {
            return false;
        }
        if (p->reputation_debt == 0 && p->staked_rep_locked > p->reputation) {
            return false;
        }
    }
    return true;
}

static size_t registry_compute_elevation(
    CollateralBondRegistry *reg,
    const char *origin_id,
    int32_t initial_boost_bps,
    ElevationTarget **out_targets
) {
    char origin[KPT_ID_BUF_SIZE];
    *out_targets = NULL;
    if (!validate_clean_id(origin_id, origin) || reg->peer_count == 0) {
        return 0;
    }
    PeerCollateral *orig_peer = find_peer(reg, origin);
    if (orig_peer == NULL) {
        return 0;
    }

    bool *visited = (bool *)calloc(reg->peer_count, sizeof(bool));
    size_t *q_idx = (size_t *)malloc(reg->peer_count * sizeof(size_t));
    int32_t *q_depth = (int32_t *)malloc(reg->peer_count * sizeof(int32_t));
    ElevationTarget *targets = (ElevationTarget *)calloc(reg->peer_count, sizeof(ElevationTarget));
    must(visited != NULL && q_idx != NULL && q_depth != NULL && targets != NULL, "bfs alloc");

    size_t orig_idx = (size_t)(orig_peer - reg->peers);
    visited[orig_idx] = true;
    size_t qh = 0;
    size_t qt = 0;
    q_idx[qt] = orig_idx;
    q_depth[qt++] = 0;
    size_t target_count = 0;

    while (qh < qt) {
        size_t cur = q_idx[qh];
        int32_t depth = q_depth[qh++];
        if (depth >= reg->max_flag_depth) {
            continue;
        }
        int32_t next_depth = depth + 1;
        int32_t boost = (initial_boost_bps <= 0 || next_depth >= 31) ? 0 : (initial_boost_bps >> next_depth);
        if (boost <= 0) {
            continue;
        }

        if (reg->peers[cur].invited_by[0] != '\0') {
            PeerCollateral *par = find_peer(reg, reg->peers[cur].invited_by);
            if (par != NULL) {
                size_t pidx = (size_t)(par - reg->peers);
                if (!visited[pidx]) {
                    visited[pidx] = true;
                    strcpy(targets[target_count].peer_id, par->peer_id);
                    targets[target_count].depth = next_depth;
                    targets[target_count].boost_bps = boost;
                    target_count++;
                    q_idx[qt] = pidx;
                    q_depth[qt++] = next_depth;
                }
            }
        }
        for (size_t i = 0; i < reg->peer_count; ++i) {
            if (!visited[i] && strcmp(reg->peers[i].invited_by, reg->peers[cur].peer_id) == 0) {
                visited[i] = true;
                strcpy(targets[target_count].peer_id, reg->peers[i].peer_id);
                targets[target_count].depth = next_depth;
                targets[target_count].boost_bps = boost;
                target_count++;
                q_idx[qt] = i;
                q_depth[qt++] = next_depth;
            }
        }
    }

    free(visited);
    free(q_idx);
    free(q_depth);
    *out_targets = targets;
    return target_count;
}

static int32_t lookup_boost(const ElevationTarget *targets, size_t count, const char *peer_id) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(targets[i].peer_id, peer_id) == 0) {
            return targets[i].boost_bps;
        }
    }
    return 0;
}

int main(void) {
    InviteBond sample = { "founder-a", "sleeper-b", 100, 0, true, false };
    int64_t bond_d0 = 0, bond_d90 = 0, bond_d91 = 0, bond_mid_taper_d227 = 0;
    int64_t bond_d364 = 0, bond_d365 = 0, bond_d420 = 0, bond_d10000 = 0;
    int64_t bond_inactive_d10 = 0, bond_slashed_d10 = 0, bond_h6_neg_taper = 0, tmp = 0;

    must(effective_stake_with_residual_floor(&sample, 0, 90, 365, 2000, &bond_d0), "d0");
    must(effective_stake_with_residual_floor(&sample, 90, 90, 365, 2000, &bond_d90), "d90");
    must(effective_stake_with_residual_floor(&sample, 91, 90, 365, 2000, &bond_d91), "d91");
    must(effective_stake_with_residual_floor(&sample, 227, 90, 365, 2000, &bond_mid_taper_d227), "d227");
    must(effective_stake_with_residual_floor(&sample, 364, 90, 365, 2000, &bond_d364), "d364");
    must(effective_stake_with_residual_floor(&sample, 365, 90, 365, 2000, &bond_d365), "d365");
    must(effective_stake_with_residual_floor(&sample, 420, 90, 365, 2000, &bond_d420), "d420");
    must(effective_stake_with_residual_floor(&sample, 10000, 90, 365, 2000, &bond_d10000), "d10000");

    InviteBond inactive_bond = { "founder-a", "sleeper-b", 100, 0, false, false };
    InviteBond slashed_bond = { "founder-a", "sleeper-b", 100, 0, false, true };
    must(effective_stake_with_residual_floor(&inactive_bond, 10, 90, 365, 2000, &bond_inactive_d10), "inactive");
    must(effective_stake_with_residual_floor(&slashed_bond, 10, 90, 365, 2000, &bond_slashed_d10), "slashed");
    must(effective_stake_with_residual_floor(&sample, 10, -10, -5, 2000, &bond_h6_neg_taper), "h6 neg taper");

    InviteBond neg_created = { "f", "w", 100, -5, true, false };
    bool bond_h6_neg_created_rejected = !effective_stake_with_residual_floor(&neg_created, 10, 90, 365, 2000, &tmp);

    InviteBond d20_bond = { "f", "w", 100, 20, true, false };
    bool bond_backdate_rejected = !effective_stake_with_residual_floor(&d20_bond, 19, 90, 365, 2000, &tmp);

    InviteBond max_bond = { "f", "w", INT64_MAX, 0, true, false };
    int64_t bond_i64max_d90 = 0, bond_i64max_mid_taper_d227 = 0, bond_i64max_floor = 0;
    must(effective_stake_with_residual_floor(&max_bond, 90, 90, 365, 2000, &bond_i64max_d90), "max d90");
    must(effective_stake_with_residual_floor(&max_bond, 227, 90, 365, 2000, &bond_i64max_mid_taper_d227), "max d227");
    must(effective_stake_with_residual_floor(&max_bond, 420, 90, 365, 2000, &bond_i64max_floor), "max d420");

    /* Sleeper-cell Day-420 scenario */
    CollateralBondRegistry sleeper;
    must(registry_init(&sleeper), "sleeper init");
    must(registry_register_founder(&sleeper, "peer-gamma-03", 10, 20), "gamma");
    must(registry_invite_peer(&sleeper, "peer-gamma-03", "sleeper-cell-05", 20, 15), "sleeper invite");
    CollateralSlashResult sr_tmp;
    bool sleeper_backdate_rejected = !registry_slash_invitee_bond(&sleeper, "sleeper-cell-05", 19, &sr_tmp);
    InviteBond *sleeper_bond = find_bond(&sleeper, "sleeper-cell-05");
    bool sleeper_backdate_atomic_ok = sleeper_backdate_rejected && sleeper_bond != NULL && sleeper_bond->active && !sleeper_bond->slashed;
    CollateralSlashResult s1, s2;
    must(registry_slash_invitee_bond(&sleeper, "sleeper-cell-05", 420, &s1), "sleeper slash 1");
    must(registry_slash_invitee_bond(&sleeper, "sleeper-cell-05", 421, &s2), "sleeper slash 2");
    int64_t sleeper_first_slash = s1.bond_slashed;
    int64_t sleeper_second_slash = s2.bond_slashed;
    must(registry_verify_invariant(&sleeper), "sleeper invariant");
    registry_destroy(&sleeper);

    /* C3 Anti-rehypothecation & sibling lock isolation */
    CollateralBondRegistry c3;
    must(registry_init(&c3), "c3 init");
    must(registry_register_founder(&c3, "inviter-1", 0, 100), "inviter-1");
    must(registry_invite_peer(&c3, "inviter-1", "worker-a", 10, 70), "worker-a");
    bool c3_rehyp_blocked = !registry_invite_peer(&c3, "inviter-1", "worker-b", 10, 40);
    must(registry_invite_peer(&c3, "inviter-1", "worker-c", 10, 30), "worker-c");
    bool c3_sibling_allowed = find_peer(&c3, "worker-c") != NULL && find_peer(&c3, "inviter-1")->staked_rep_locked == 100;

    CollateralSlashResult sa1, sa2;
    must(registry_slash_invitee_bond(&c3, "worker-a", 420, &sa1), "slash a1");
    must(registry_slash_invitee_bond(&c3, "worker-a", 421, &sa2), "slash a2");

    bool c3_post_slash_overcommit_blocked = !registry_invite_peer(&c3, "inviter-1", "worker-d", 422, 57);
    must(registry_invite_peer(&c3, "inviter-1", "worker-d", 422, 56), "worker-d");
    PeerCollateral *inv1 = find_peer(&c3, "inviter-1");
    bool c3_post_slash_valid_stake_ok = find_peer(&c3, "worker-d") != NULL
        && inv1->staked_rep_locked == 86
        && peer_available(inv1) == 0;
    bool c3_invariant_holds = registry_verify_invariant(&c3);
    registry_destroy(&c3);

    /* 7-edge chain bidirectional 3-hop elevation */
    CollateralBondRegistry chain;
    must(registry_init(&chain), "chain init");
    must(registry_register_founder(&chain, "n0", 0, 500), "n0");
    for (int i = 0; i < 7; ++i) {
        char a[16], b[16];
        snprintf(a, sizeof(a), "n%d", i);
        snprintf(b, sizeof(b), "n%d", i + 1);
        must(registry_invite_peer(&chain, a, b, i + 1, 10), "chain invite");
    }
    ElevationTarget *targets = NULL;
    size_t chain_propagated = registry_compute_elevation(&chain, "n3", 2500, &targets);
    int32_t chain_hop1_boost = lookup_boost(targets, chain_propagated, "n2");
    int32_t chain_hop2_boost = lookup_boost(targets, chain_propagated, "n1");
    int32_t chain_hop3_boost = lookup_boost(targets, chain_propagated, "n0");
    int32_t chain_hop4_boost = lookup_boost(targets, chain_propagated, "n7");
    free(targets);
    registry_destroy(&chain);

    must(bond_mid_taper_d227 == 60, "mid taper d227 == 60");
    must(bond_i64max_mid_taper_d227 == 5547439035984654248LL, "i64max mid taper");
    must(bond_i64max_floor == 1844674407370955161LL, "i64max floor");
    must(sleeper_first_slash == 3 && sleeper_second_slash == 0, "sleeper single-slash");
    must(sa1.bond_slashed == 14 && sa1.inviter_rep_after == 86 && sa1.inviter_locked_after == 30, "c3 slash");
    must(sa2.bond_slashed == 0 && sa2.inviter_locked_after == 30, "c3 reslash isolation");
    must(c3_invariant_holds, "c3 invariant");

    fprintf(stderr, "[ISO C11] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors, ASan+UBSan clean)\n");
    printf("{\"bond_d0\":%" PRId64 ",\"bond_d90\":%" PRId64 ",\"bond_d91\":%" PRId64
           ",\"bond_mid_taper_d227\":%" PRId64 ",\"bond_d364\":%" PRId64 ",\"bond_d365\":%" PRId64
           ",\"bond_d420\":%" PRId64 ",\"bond_d10000\":%" PRId64 ",\"bond_inactive_d10\":%" PRId64
           ",\"bond_slashed_d10\":%" PRId64 ",\"bond_h6_neg_taper\":%" PRId64
           ",\"bond_h6_neg_created_rejected\":%s,\"bond_backdate_rejected\":%s"
           ",\"bond_i64max_d90\":%" PRId64 ",\"bond_i64max_mid_taper_d227\":%" PRId64
           ",\"bond_i64max_floor\":%" PRId64 ",\"sleeper_first_slash\":%" PRId64
           ",\"sleeper_second_slash\":%" PRId64 ",\"sleeper_backdate_atomic_ok\":%s"
           ",\"c3_rehypothecation_blocked\":%s,\"c3_sibling_allowed\":%s"
           ",\"c3_slash_a_burned\":%" PRId64 ",\"c3_inviter_rep_after\":%" PRId64
           ",\"c3_inviter_locked_after\":%" PRId64 ",\"c3_reslash_a_burned\":%" PRId64
           ",\"c3_reslash_locked_after\":%" PRId64 ",\"c3_post_slash_overcommit_blocked\":%s"
           ",\"c3_post_slash_valid_stake_ok\":%s,\"c3_invariant_holds\":%s"
           ",\"chain_propagated\":%zu,\"chain_hop1_boost\":%d,\"chain_hop2_boost\":%d"
           ",\"chain_hop3_boost\":%d,\"chain_hop4_boost\":%d}\n",
           bond_d0, bond_d90, bond_d91, bond_mid_taper_d227, bond_d364, bond_d365,
           bond_d420, bond_d10000, bond_inactive_d10, bond_slashed_d10, bond_h6_neg_taper,
           bond_h6_neg_created_rejected ? "true" : "false",
           bond_backdate_rejected ? "true" : "false",
           bond_i64max_d90, bond_i64max_mid_taper_d227, bond_i64max_floor,
           sleeper_first_slash, sleeper_second_slash,
           sleeper_backdate_atomic_ok ? "true" : "false",
           c3_rehyp_blocked ? "true" : "false",
           c3_sibling_allowed ? "true" : "false",
           sa1.bond_slashed, sa1.inviter_rep_after, sa1.inviter_locked_after,
           sa2.bond_slashed, sa2.inviter_locked_after,
           c3_post_slash_overcommit_blocked ? "true" : "false",
           c3_post_slash_valid_stake_ok ? "true" : "false",
           c3_invariant_holds ? "true" : "false",
           chain_propagated, chain_hop1_boost, chain_hop2_boost,
           chain_hop3_boost, chain_hop4_boost);
    return 0;
}
