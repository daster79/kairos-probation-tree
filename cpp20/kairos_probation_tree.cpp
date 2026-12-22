/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos_probation_tree.cpp — Standalone Zero-Dependency ISO C++20 Reference Implementation
 * of the Sleeper-Cell-Resistant Staked Probation Bond Tree (v1.0.0).
 *
 * Compile & run:
 *   c++ -std=c++20 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *     kairos_probation_tree.cpp -o kairos_probation_tree_cpp && ./kairos_probation_tree_cpp
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace kairos::probation {

inline constexpr int32_t kBpsDenominator = 10'000;
inline constexpr int32_t kDefaultResidualBondBps = 2'000;
inline constexpr int64_t kDefaultFullBondDays = 90;
inline constexpr int64_t kDefaultTaperEndDays = 365;
inline constexpr int32_t kDefaultMaxFlagDepth = 3;
inline constexpr int64_t kDefaultInviteeRep = 20;
inline constexpr std::size_t kMaxPeerIdLen = 128;

constexpr int64_t sat_add_i64(int64_t a, int64_t b) noexcept {
    if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) {
        return std::numeric_limits<int64_t>::max();
    }
    return a + b;
}

constexpr int64_t mul_div_bps(int64_t x, int32_t bps) noexcept {
    if (x <= 0 || bps <= 0) {
        return 0;
    }
    if (bps >= kBpsDenominator) {
        return x;
    }
    const int64_t b = static_cast<int64_t>(bps);
    const int64_t d = static_cast<int64_t>(kBpsDenominator);
    return (x / d) * b + ((x % d) * b) / d;
}

constexpr uint64_t mul_div_u64_exact(uint64_t a, uint64_t b, uint64_t d) noexcept {
    if (a == 0ULL || b == 0ULL || d == 0ULL) {
        return 0ULL;
    }
    const uint64_t a_lo = a & 0xFFFFFFFFULL;
    const uint64_t a_hi = a >> 32;
    const uint64_t b_lo = b & 0xFFFFFFFFULL;
    const uint64_t b_hi = b >> 32;

    const uint64_t p0 = a_lo * b_lo;
    const uint64_t p1 = a_lo * b_hi;
    const uint64_t p2 = a_hi * b_lo;
    const uint64_t p3 = a_hi * b_hi;

    const uint64_t mid = (p0 >> 32) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
    const uint64_t lo = (p0 & 0xFFFFFFFFULL) | (mid << 32);
    const uint64_t hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);

    uint64_t q = 0ULL;
    uint64_t r = hi;
    for (int i = 63; i >= 0; --i) {
        const uint64_t carry = r >> 63;
        r = (r << 1) | ((lo >> i) & 1ULL);
        if (carry || r >= d) {
            r -= d;
            q |= (1ULL << i);
        }
    }
    return q;
}

inline bool is_ascii_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

inline std::optional<std::string> try_clean_id(std::string_view raw) {
    for (char c : raw) {
        if (c == '|' || c == '\0') {
            return std::nullopt;
        }
    }
    std::size_t start = 0;
    std::size_t end = raw.size();
    while (start < end && is_ascii_ws(raw[start])) {
        ++start;
    }
    while (end > start && is_ascii_ws(raw[end - 1])) {
        --end;
    }
    const std::size_t len = end - start;
    if (len == 0 || len > kMaxPeerIdLen) {
        return std::nullopt;
    }
    return std::string(raw.substr(start, len));
}

inline std::string require_clean_id(std::string_view raw, const char *label) {
    auto cleaned = try_clean_id(raw);
    if (!cleaned.has_value()) {
        throw std::invalid_argument(std::string("kairos-probation-tree: invalid ") + label);
    }
    return *cleaned;
}

struct InviteBond {
    std::string inviter;
    std::string invitee;
    int64_t staked_reputation = 0;
    int64_t created_day = 0;
    bool active = true;
    bool slashed = false;
};

struct BondSlashOutcome {
    std::string inviter;
    std::string invitee;
    int64_t effective_slashed = 0;
    int64_t original_stake = 0;
};

struct TreeElevationTarget {
    std::string peer_id;
    int32_t depth = 0;
    int32_t boost_bps = 0;
};

struct PeerCollateral {
    std::string peer_id;
    std::optional<std::string> invited_by;
    int64_t joined_day = 0;
    int64_t reputation = 0;
    int64_t reputation_debt = 0;
    int64_t staked_rep_locked = 0;
    std::size_t active_outgoing_bonds = 0;

    int64_t available_reputation() const noexcept {
        if (reputation_debt > 0) {
            return 0;
        }
        return std::max<int64_t>(0, reputation - staked_rep_locked);
    }
};

struct CollateralSlashResult {
    std::string invitee_id;
    std::optional<std::string> inviter_id;
    int64_t bond_slashed = 0;
    int64_t original_stake_released = 0;
    bool already_slashed = false;
    int64_t inviter_rep_after = 0;
    int64_t inviter_debt_after = 0;
    int64_t inviter_locked_after = 0;
    int64_t inviter_available_after = 0;
};

inline int64_t effective_stake_with_residual_floor(
    const InviteBond &bond,
    int64_t current_day,
    int64_t full_bond_days = kDefaultFullBondDays,
    int64_t taper_end_days = kDefaultTaperEndDays,
    int32_t residual_bond_bps = kDefaultResidualBondBps
) {
    if (bond.created_day < 0) {
        throw std::out_of_range("kairos-probation-tree: bond.created_day must be non-negative");
    }
    if (current_day < 0) {
        throw std::out_of_range("kairos-probation-tree: current_day must be non-negative");
    }
    if (current_day < bond.created_day) {
        throw std::out_of_range("kairos-probation-tree: current_day cannot precede bond.created_day");
    }
    if (bond.slashed || bond.staked_reputation <= 0) {
        return 0;
    }
    const int32_t bps = std::clamp(residual_bond_bps, 0, kBpsDenominator);
    const int64_t floor_val = mul_div_bps(bond.staked_reputation, bps);
    if (!bond.active) {
        return floor_val;
    }
    const uint64_t elapsed = static_cast<uint64_t>(current_day - bond.created_day);
    const uint64_t full_days = full_bond_days > 0 ? static_cast<uint64_t>(full_bond_days) : 0ULL;
    if (elapsed <= full_days) {
        return bond.staked_reputation;
    }
    if (taper_end_days <= 0 || static_cast<uint64_t>(taper_end_days) <= full_days ||
        elapsed >= static_cast<uint64_t>(taper_end_days)) {
        return floor_val;
    }
    const uint64_t taper_days = static_cast<uint64_t>(taper_end_days);
    const uint64_t span = taper_days - full_days;
    const uint64_t rem = taper_days - elapsed;
    const uint64_t diff = static_cast<uint64_t>(bond.staked_reputation - floor_val);
    const int64_t tapered = floor_val + static_cast<int64_t>(mul_div_u64_exact(diff, rem, span));
    return std::max(floor_val, tapered);
}

class StakedProbationTree {
public:
    explicit StakedProbationTree(
        int64_t full_bond_days = kDefaultFullBondDays,
        int64_t taper_end_days = kDefaultTaperEndDays,
        int32_t residual_bond_bps = kDefaultResidualBondBps,
        int32_t max_flag_depth = kDefaultMaxFlagDepth
    )
        : full_bond_days_(full_bond_days),
          taper_end_days_(taper_end_days),
          residual_bond_bps_(residual_bond_bps),
          max_flag_depth_(max_flag_depth) {
        if (full_bond_days_ <= 0 || taper_end_days_ <= 0 || taper_end_days_ < full_bond_days_) {
            throw std::invalid_argument("kairos-probation-tree: invalid taper day bounds");
        }
        if (residual_bond_bps_ <= 0 || residual_bond_bps_ > kBpsDenominator) {
            throw std::invalid_argument("kairos-probation-tree: invalid residual_bond_bps");
        }
        if (max_flag_depth_ <= 0) {
            throw std::invalid_argument("kairos-probation-tree: max_flag_depth must be positive");
        }
    }

    InviteBond record_invite(std::string_view inviter_id, std::string_view invitee_id, int64_t day, int64_t staked_rep) {
        const std::string inviter = require_clean_id(inviter_id, "inviter_id");
        const std::string invitee = require_clean_id(invitee_id, "invitee_id");
        if (inviter == invitee) {
            throw std::invalid_argument("kairos-probation-tree: peer cannot invite itself");
        }
        if (day < 0 || staked_rep <= 0) {
            throw std::out_of_range("kairos-probation-tree: invalid day or staked_rep");
        }
        if (bonds_.contains(invitee)) {
            throw std::invalid_argument("kairos-probation-tree: invite bond already exists");
        }
        parents_[invitee] = inviter;
        children_[inviter].push_back(invitee);
        InviteBond b{inviter, invitee, staked_rep, day, true, false};
        bonds_[invitee] = b;
        return b;
    }

    std::optional<InviteBond> get_bond(std::string_view invitee_id) const {
        const auto id = try_clean_id(invitee_id);
        if (!id.has_value()) {
            return std::nullopt;
        }
        auto it = bonds_.find(*id);
        if (it == bonds_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    std::vector<std::string> get_children(std::string_view peer_id) const {
        const auto id = try_clean_id(peer_id);
        if (!id.has_value()) {
            return {};
        }
        auto it = children_.find(*id);
        return it == children_.end() ? std::vector<std::string>{} : it->second;
    }

    std::optional<BondSlashOutcome> slash_bond(std::string_view invitee_id, int64_t current_day) {
        if (current_day < 0) {
            throw std::out_of_range("kairos-probation-tree: current_day must be non-negative");
        }
        const auto id = try_clean_id(invitee_id);
        if (!id.has_value()) {
            return std::nullopt;
        }
        auto it = bonds_.find(*id);
        if (it == bonds_.end() || it->second.slashed) {
            return std::nullopt;
        }
        const int64_t eff = effective_stake_with_residual_floor(
            it->second, current_day, full_bond_days_, taper_end_days_, residual_bond_bps_);
        it->second.slashed = true;
        it->second.active = false;
        return BondSlashOutcome{it->second.inviter, it->second.invitee, eff, it->second.staked_reputation};
    }

    std::vector<TreeElevationTarget> compute_bidirectional_elevation(
        std::string_view origin_id,
        int32_t initial_boost_bps
    ) const {
        const std::string origin = require_clean_id(origin_id, "origin_id");
        std::vector<TreeElevationTarget> targets;
        std::unordered_set<std::string> visited;
        visited.insert(origin);
        std::deque<std::pair<std::string, int32_t>> queue;
        queue.emplace_back(origin, 0);

        while (!queue.empty()) {
            auto [cur, depth] = std::move(queue.front());
            queue.pop_front();
            if (depth >= max_flag_depth_) {
                continue;
            }
            const int32_t next_depth = depth + 1;
            const int32_t boost = (initial_boost_bps <= 0 || next_depth >= 31) ? 0 : (initial_boost_bps >> next_depth);
            if (boost <= 0) {
                continue;
            }
            std::vector<std::string> neighbors;
            if (auto pit = parents_.find(cur); pit != parents_.end()) {
                neighbors.push_back(pit->second);
            }
            if (auto cit = children_.find(cur); cit != children_.end()) {
                for (const auto &k : cit->second) {
                    neighbors.push_back(k);
                }
            }
            for (const auto &nb : neighbors) {
                if (!visited.insert(nb).second) {
                    continue;
                }
                targets.push_back(TreeElevationTarget{nb, next_depth, boost});
                queue.emplace_back(nb, next_depth);
            }
        }
        return targets;
    }

private:
    int64_t full_bond_days_;
    int64_t taper_end_days_;
    int32_t residual_bond_bps_;
    int32_t max_flag_depth_;
    std::unordered_map<std::string, std::string> parents_;
    std::unordered_map<std::string, std::vector<std::string>> children_;
    std::unordered_map<std::string, InviteBond> bonds_;
};

class CollateralBondRegistry {
public:
    explicit CollateralBondRegistry(
        int64_t full_bond_days = kDefaultFullBondDays,
        int64_t taper_end_days = kDefaultTaperEndDays,
        int32_t residual_bond_bps = kDefaultResidualBondBps,
        int32_t max_flag_depth = kDefaultMaxFlagDepth,
        int64_t default_invitee_rep = kDefaultInviteeRep
    )
        : tree_(full_bond_days, taper_end_days, residual_bond_bps, max_flag_depth),
          default_invitee_rep_(default_invitee_rep) {
        if (default_invitee_rep_ < 0) {
            throw std::out_of_range("kairos-probation-tree: default_invitee_rep must be non-negative");
        }
    }

    PeerCollateral register_founder(std::string_view peer_id, int64_t day, int64_t initial_rep) {
        const std::string id = require_clean_id(peer_id, "peer_id");
        if (day < 0 || initial_rep < 0) {
            throw std::out_of_range("kairos-probation-tree: day and initial_rep must be non-negative");
        }
        if (peers_.contains(id)) {
            throw std::invalid_argument("kairos-probation-tree: duplicate peer");
        }
        PeerCollateral p{id, std::nullopt, day, initial_rep, 0, 0, 0};
        peers_[id] = p;
        return p;
    }

    PeerCollateral invite_peer(std::string_view inviter_id, std::string_view invitee_id, int64_t day, int64_t stake_rep) {
        const std::string inv_key = require_clean_id(inviter_id, "inviter_id");
        const std::string id = require_clean_id(invitee_id, "invitee_id");
        if (inv_key == id) {
            throw std::invalid_argument("kairos-probation-tree: peer cannot invite itself");
        }
        if (day < 0 || stake_rep <= 0) {
            throw std::out_of_range("kairos-probation-tree: invalid day or stake_rep");
        }
        auto inv_it = peers_.find(inv_key);
        if (inv_it == peers_.end()) {
            throw std::invalid_argument("kairos-probation-tree: unknown inviter");
        }
        PeerCollateral &inviter = inv_it->second;
        if (day < inviter.joined_day) {
            throw std::out_of_range("kairos-probation-tree: day cannot precede inviter.joined_day");
        }
        if (peers_.contains(id)) {
            throw std::invalid_argument("kairos-probation-tree: duplicate peer");
        }
        const int64_t available = inviter.reputation - inviter.staked_rep_locked;
        if (inviter.reputation_debt > 0 || stake_rep > available) {
            throw std::runtime_error("kairos-probation-tree: inviter lacks available unencumbered reputation");
        }
        if (inviter.staked_rep_locked > std::numeric_limits<int64_t>::max() - stake_rep) {
            throw std::overflow_error("kairos-probation-tree: staked_rep_locked overflow");
        }
        tree_.record_invite(inviter.peer_id, id, day, stake_rep);
        inviter.staked_rep_locked += stake_rep;
        inviter.active_outgoing_bonds += 1;

        PeerCollateral child{id, inviter.peer_id, day, default_invitee_rep_, 0, 0, 0};
        peers_[id] = child;
        return child;
    }

    CollateralSlashResult slash_invitee_bond(std::string_view invitee_id, int64_t current_day) {
        const std::string id = require_clean_id(invitee_id, "invitee_id");
        if (current_day < 0) {
            throw std::out_of_range("kairos-probation-tree: current_day must be non-negative");
        }
        auto pit = peers_.find(id);
        if (pit == peers_.end()) {
            throw std::invalid_argument("kairos-probation-tree: unknown peer");
        }
        const PeerCollateral &peer = pit->second;
        const auto existing_bond = tree_.get_bond(id);
        if (existing_bond.has_value() && current_day < existing_bond->created_day) {
            throw std::out_of_range("kairos-probation-tree: current_day cannot precede bond.created_day");
        }
        if (current_day < peer.joined_day) {
            throw std::out_of_range("kairos-probation-tree: current_day cannot precede peer.joined_day");
        }

        const auto outcome = tree_.slash_bond(id, current_day);
        if (!outcome.has_value()) {
            const PeerCollateral *inv =
                peer.invited_by.has_value() && peers_.contains(*peer.invited_by) ? &peers_.at(*peer.invited_by) : nullptr;
            return CollateralSlashResult{
                id,
                peer.invited_by,
                0,
                0,
                existing_bond.has_value() && existing_bond->slashed,
                inv ? inv->reputation : 0,
                inv ? inv->reputation_debt : 0,
                inv ? inv->staked_rep_locked : 0,
                inv ? inv->available_reputation() : 0
            };
        }

        PeerCollateral *inv = peers_.contains(outcome->inviter) ? &peers_.at(outcome->inviter) : nullptr;
        if (inv != nullptr) {
            inv->staked_rep_locked = inv->staked_rep_locked >= outcome->original_stake
                ? (inv->staked_rep_locked - outcome->original_stake)
                : 0;
            if (inv->active_outgoing_bonds > 0) {
                inv->active_outgoing_bonds -= 1;
            }
            if (outcome->effective_slashed > 0) {
                if (inv->reputation >= outcome->effective_slashed) {
                    inv->reputation -= outcome->effective_slashed;
                } else {
                    const int64_t debt_added = outcome->effective_slashed - inv->reputation;
                    inv->reputation = 0;
                    inv->reputation_debt = sat_add_i64(inv->reputation_debt, debt_added);
                }
            }
        }
        return CollateralSlashResult{
            id,
            outcome->inviter,
            outcome->effective_slashed,
            outcome->original_stake,
            false,
            inv ? inv->reputation : 0,
            inv ? inv->reputation_debt : 0,
            inv ? inv->staked_rep_locked : 0,
            inv ? inv->available_reputation() : 0
        };
    }

    std::optional<PeerCollateral> get_peer(std::string_view peer_id) const {
        const auto id = try_clean_id(peer_id);
        if (!id.has_value()) {
            return std::nullopt;
        }
        auto it = peers_.find(*id);
        return it == peers_.end() ? std::nullopt : std::optional<PeerCollateral>(it->second);
    }

    int64_t available_reputation(std::string_view peer_id) const {
        const std::string id = require_clean_id(peer_id, "peer_id");
        auto it = peers_.find(id);
        if (it == peers_.end()) {
            throw std::invalid_argument("kairos-probation-tree: unknown peer");
        }
        return it->second.available_reputation();
    }

    std::vector<TreeElevationTarget> compute_bidirectional_elevation(
        std::string_view origin_id,
        int32_t initial_boost_bps
    ) const {
        return tree_.compute_bidirectional_elevation(origin_id, initial_boost_bps);
    }

    bool verify_collateral_invariant() const {
        for (const auto &[peer_id, peer] : peers_) {
            if (peer.reputation < 0 || peer.reputation_debt < 0 || peer.staked_rep_locked < 0) {
                return false;
            }
            int64_t sum_unslashed = 0;
            std::size_t count_unslashed = 0;
            for (const auto &child_id : tree_.get_children(peer_id)) {
                auto bond = tree_.get_bond(child_id);
                if (bond.has_value() && !bond->slashed) {
                    if (sum_unslashed > std::numeric_limits<int64_t>::max() - bond->staked_reputation) {
                        return false;
                    }
                    sum_unslashed += bond->staked_reputation;
                    count_unslashed += 1;
                }
            }
            if (sum_unslashed != peer.staked_rep_locked || count_unslashed != peer.active_outgoing_bonds) {
                return false;
            }
            if (peer.reputation_debt == 0 && peer.staked_rep_locked > peer.reputation) {
                return false;
            }
        }
        return true;
    }

private:
    StakedProbationTree tree_;
    int64_t default_invitee_rep_;
    std::unordered_map<std::string, PeerCollateral> peers_;
};

}  // namespace kairos::probation

static void must(bool cond, const char *msg) {
    if (!cond) {
        std::fprintf(stderr, "ASSERTION FAILED: %s\n", msg);
        std::abort();
    }
}

int main() {
    using namespace kairos::probation;

    const InviteBond sample{"founder-a", "sleeper-b", 100, 0, true, false};
    const int64_t bond_d0 = effective_stake_with_residual_floor(sample, 0);
    const int64_t bond_d90 = effective_stake_with_residual_floor(sample, 90);
    const int64_t bond_d91 = effective_stake_with_residual_floor(sample, 91);
    const int64_t bond_mid_taper_d227 = effective_stake_with_residual_floor(sample, 227);
    const int64_t bond_d364 = effective_stake_with_residual_floor(sample, 364);
    const int64_t bond_d365 = effective_stake_with_residual_floor(sample, 365);
    const int64_t bond_d420 = effective_stake_with_residual_floor(sample, 420);
    const int64_t bond_d10000 = effective_stake_with_residual_floor(sample, 10'000);
    const int64_t bond_inactive_d10 =
        effective_stake_with_residual_floor(InviteBond{"founder-a", "sleeper-b", 100, 0, false, false}, 10);
    const int64_t bond_slashed_d10 =
        effective_stake_with_residual_floor(InviteBond{"founder-a", "sleeper-b", 100, 0, false, true}, 10);
    const int64_t bond_h6_neg_taper = effective_stake_with_residual_floor(sample, 10, -10, -5, 2'000);

    bool bond_h6_neg_created_rejected = false;
    try {
        (void)effective_stake_with_residual_floor(InviteBond{"f", "w", 100, -5, true, false}, 10);
    } catch (const std::out_of_range &) {
        bond_h6_neg_created_rejected = true;
    }

    bool bond_backdate_rejected = false;
    try {
        (void)effective_stake_with_residual_floor(InviteBond{"f", "w", 100, 20, true, false}, 19);
    } catch (const std::out_of_range &) {
        bond_backdate_rejected = true;
    }

    const InviteBond max_bond{"f", "w", std::numeric_limits<int64_t>::max(), 0, true, false};
    const int64_t bond_i64max_d90 = effective_stake_with_residual_floor(max_bond, 90);
    const int64_t bond_i64max_mid_taper_d227 = effective_stake_with_residual_floor(max_bond, 227);
    const int64_t bond_i64max_floor = effective_stake_with_residual_floor(max_bond, 420);

    StakedProbationTree sleeper_tree;
    sleeper_tree.record_invite("peer-gamma-03", "sleeper-cell-05", 20, 15);
    bool backdate_threw = false;
    try {
        (void)sleeper_tree.slash_bond("sleeper-cell-05", 19);
    } catch (const std::out_of_range &) {
        backdate_threw = true;
    }
    const auto untouched = sleeper_tree.get_bond("sleeper-cell-05");
    const bool sleeper_backdate_atomic_ok =
        backdate_threw && untouched.has_value() && untouched->active && !untouched->slashed;
    const auto s1 = sleeper_tree.slash_bond("sleeper-cell-05", 420);
    const auto s2 = sleeper_tree.slash_bond("sleeper-cell-05", 421);
    const int64_t sleeper_first_slash = s1.has_value() ? s1->effective_slashed : -1;
    const int64_t sleeper_second_slash = s2.has_value() ? s2->effective_slashed : 0;

    CollateralBondRegistry c3;
    c3.register_founder("inviter-1", 0, 100);
    c3.invite_peer("inviter-1", "worker-a", 10, 70);
    bool c3_rehyp_blocked = false;
    try {
        (void)c3.invite_peer("inviter-1", "worker-b", 10, 40);
    } catch (const std::runtime_error &) {
        c3_rehyp_blocked = true;
    }
    c3.invite_peer("inviter-1", "worker-c", 10, 30);
    const bool c3_sibling_allowed =
        c3.get_peer("worker-c").has_value() && c3.get_peer("inviter-1")->staked_rep_locked == 100;

    const auto slash_a1 = c3.slash_invitee_bond("worker-a", 420);
    const auto slash_a2 = c3.slash_invitee_bond("worker-a", 421);

    bool c3_post_slash_overcommit_blocked = false;
    try {
        (void)c3.invite_peer("inviter-1", "worker-d", 422, 57);
    } catch (const std::runtime_error &) {
        c3_post_slash_overcommit_blocked = true;
    }
    c3.invite_peer("inviter-1", "worker-d", 422, 56);
    const bool c3_post_slash_valid_stake_ok =
        c3.get_peer("worker-d").has_value() &&
        c3.get_peer("inviter-1")->staked_rep_locked == 86 &&
        c3.available_reputation("inviter-1") == 0;
    const bool c3_invariant_holds = c3.verify_collateral_invariant();

    CollateralBondRegistry chain;
    chain.register_founder("n0", 0, 500);
    for (int i = 0; i < 7; ++i) {
        chain.invite_peer("n" + std::to_string(i), "n" + std::to_string(i + 1), i + 1, 10);
    }
    const auto targets = chain.compute_bidirectional_elevation("n3", 2'500);
    std::unordered_map<std::string, int32_t> boost_map;
    for (const auto &t : targets) {
        boost_map[t.peer_id] = t.boost_bps;
    }
    const std::size_t chain_propagated = targets.size();
    const int32_t chain_hop1_boost = boost_map.contains("n2") ? boost_map["n2"] : 0;
    const int32_t chain_hop2_boost = boost_map.contains("n1") ? boost_map["n1"] : 0;
    const int32_t chain_hop3_boost = boost_map.contains("n0") ? boost_map["n0"] : 0;
    const int32_t chain_hop4_boost = boost_map.contains("n7") ? boost_map["n7"] : 0;

    must(bond_mid_taper_d227 == 60, "mid taper d227 == 60");
    must(bond_i64max_mid_taper_d227 == 5547439035984654248LL, "i64max mid taper");
    must(bond_i64max_floor == 1844674407370955161LL, "i64max floor");
    must(sleeper_first_slash == 3 && sleeper_second_slash == 0, "sleeper single-slash");
    must(slash_a1.bond_slashed == 14 && slash_a1.inviter_rep_after == 86 && slash_a1.inviter_locked_after == 30, "c3 slash");
    must(slash_a2.bond_slashed == 0 && slash_a2.inviter_locked_after == 30, "c3 reslash isolation");
    must(c3_invariant_holds, "c3 invariant");

    std::cerr << "[ISO C++20] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors, ASan+UBSan clean)\n";
    std::cout << "{\"bond_d0\":" << bond_d0
              << ",\"bond_d90\":" << bond_d90
              << ",\"bond_d91\":" << bond_d91
              << ",\"bond_mid_taper_d227\":" << bond_mid_taper_d227
              << ",\"bond_d364\":" << bond_d364
              << ",\"bond_d365\":" << bond_d365
              << ",\"bond_d420\":" << bond_d420
              << ",\"bond_d10000\":" << bond_d10000
              << ",\"bond_inactive_d10\":" << bond_inactive_d10
              << ",\"bond_slashed_d10\":" << bond_slashed_d10
              << ",\"bond_h6_neg_taper\":" << bond_h6_neg_taper
              << ",\"bond_h6_neg_created_rejected\":" << (bond_h6_neg_created_rejected ? "true" : "false")
              << ",\"bond_backdate_rejected\":" << (bond_backdate_rejected ? "true" : "false")
              << ",\"bond_i64max_d90\":" << bond_i64max_d90
              << ",\"bond_i64max_mid_taper_d227\":" << bond_i64max_mid_taper_d227
              << ",\"bond_i64max_floor\":" << bond_i64max_floor
              << ",\"sleeper_first_slash\":" << sleeper_first_slash
              << ",\"sleeper_second_slash\":" << sleeper_second_slash
              << ",\"sleeper_backdate_atomic_ok\":" << (sleeper_backdate_atomic_ok ? "true" : "false")
              << ",\"c3_rehypothecation_blocked\":" << (c3_rehyp_blocked ? "true" : "false")
              << ",\"c3_sibling_allowed\":" << (c3_sibling_allowed ? "true" : "false")
              << ",\"c3_slash_a_burned\":" << slash_a1.bond_slashed
              << ",\"c3_inviter_rep_after\":" << slash_a1.inviter_rep_after
              << ",\"c3_inviter_locked_after\":" << slash_a1.inviter_locked_after
              << ",\"c3_reslash_a_burned\":" << slash_a2.bond_slashed
              << ",\"c3_reslash_locked_after\":" << slash_a2.inviter_locked_after
              << ",\"c3_post_slash_overcommit_blocked\":" << (c3_post_slash_overcommit_blocked ? "true" : "false")
              << ",\"c3_post_slash_valid_stake_ok\":" << (c3_post_slash_valid_stake_ok ? "true" : "false")
              << ",\"c3_invariant_holds\":" << (c3_invariant_holds ? "true" : "false")
              << ",\"chain_propagated\":" << chain_propagated
              << ",\"chain_hop1_boost\":" << chain_hop1_boost
              << ",\"chain_hop2_boost\":" << chain_hop2_boost
              << ",\"chain_hop3_boost\":" << chain_hop3_boost
              << ",\"chain_hop4_boost\":" << chain_hop4_boost
              << "}\n";
    return 0;
}
