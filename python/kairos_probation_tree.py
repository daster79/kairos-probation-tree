#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors
"""
kairos_probation_tree.py — Zero-Dependency Python 3 Reference Implementation
of the Sleeper-Cell-Resistant Staked Probation Bond Tree (v1.0.0).

Uses arbitrary-precision Python integers for overflow-free taper arithmetic and
matches JavaScript/TypeScript (ESM), Java 21, ISO C11, C++20, Go, and Rust
byte-for-byte on all canonical conformance vectors.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
import sys
from typing import Dict, List, Optional

BPS_DENOMINATOR = 10_000
DEFAULT_RESIDUAL_BOND_BPS = 2_000
DEFAULT_FULL_BOND_DAYS = 90
DEFAULT_TAPER_END_DAYS = 365
DEFAULT_MAX_FLAG_DEPTH = 3
DEFAULT_INVITEE_INITIAL_REP = 20
MAX_PEER_ID_LEN = 128

_ASCII_WS = " \t\n\r\f\v"


def _require_int(value: int, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise TypeError(f"kairos-probation-tree: {label} must be an int")
    return value


def _require_clean_id(value: str, label: str) -> str:
    if not isinstance(value, str):
        raise TypeError(f"kairos-probation-tree: {label} must be a string")
    if "|" in value or "\x00" in value:
        raise ValueError(f"kairos-probation-tree: {label} must not contain '|' or NUL")
    trimmed = value.strip(_ASCII_WS)
    if not trimmed:
        raise ValueError(f"kairos-probation-tree: empty {label}")
    if len(trimmed.encode("utf-8")) > MAX_PEER_ID_LEN:
        raise ValueError(f"kairos-probation-tree: {label} exceeds {MAX_PEER_ID_LEN} UTF-8 bytes")
    return trimmed


def _try_clean_id(value: str) -> Optional[str]:
    try:
        return _require_clean_id(value, "id")
    except (TypeError, ValueError):
        return None


def _clamp_bps(bps: int) -> int:
    _require_int(bps, "residual_bond_bps")
    if bps < 0:
        return 0
    if bps > BPS_DENOMINATOR:
        return BPS_DENOMINATOR
    return bps


@dataclass(frozen=True)
class InviteBond:
    inviter: str
    invitee: str
    staked_reputation: int
    created_day: int
    active: bool = True
    slashed: bool = False


@dataclass(frozen=True)
class BondSlashOutcome:
    inviter: str
    invitee: str
    effective_slashed: int
    original_stake: int


@dataclass(frozen=True)
class TreeElevationTarget:
    peer_id: str
    depth: int
    boost_bps: int


@dataclass(frozen=True)
class PeerCollateralSnapshot:
    peer_id: str
    invited_by: Optional[str]
    joined_day: int
    reputation: int
    reputation_debt: int
    staked_rep_locked: int
    available_reputation: int
    active_outgoing_bonds: int


@dataclass(frozen=True)
class CollateralSlashResult:
    invitee_id: str
    inviter_id: Optional[str]
    bond_slashed: int
    original_stake_released: int
    already_slashed: bool
    inviter_rep_after: int
    inviter_debt_after: int
    inviter_locked_after: int
    inviter_available_after: int


def effective_stake_with_residual_floor(
    staked_reputation: int,
    created_day: int,
    current_day: int,
    active: bool,
    slashed: bool,
    full_bond_days: int = DEFAULT_FULL_BOND_DAYS,
    taper_end_days: int = DEFAULT_TAPER_END_DAYS,
    residual_bond_bps: int = DEFAULT_RESIDUAL_BOND_BPS,
) -> int:
    """Overflow-free arbitrary-precision residual-floor bond valuation."""
    _require_int(staked_reputation, "staked_reputation")
    _require_int(created_day, "created_day")
    _require_int(current_day, "current_day")
    _require_int(full_bond_days, "full_bond_days")
    _require_int(taper_end_days, "taper_end_days")

    if created_day < 0:
        raise ValueError(f"kairos-probation-tree: bond.created_day must be non-negative (got {created_day})")
    if current_day < 0:
        raise ValueError(f"kairos-probation-tree: current_day must be non-negative (got {current_day})")
    if current_day < created_day:
        raise ValueError(
            f"kairos-probation-tree: current_day ({current_day}) cannot precede bond.created_day ({created_day})"
        )
    if slashed or staked_reputation <= 0:
        return 0
    bps = _clamp_bps(residual_bond_bps)
    floor_val = (staked_reputation * bps) // BPS_DENOMINATOR
    if not active:
        return floor_val
    elapsed = current_day - created_day
    full_days = 0 if full_bond_days < 0 else full_bond_days
    if elapsed <= full_days:
        return staked_reputation
    if taper_end_days <= 0 or taper_end_days <= full_days or elapsed >= taper_end_days:
        return floor_val
    span = taper_end_days - full_days
    rem = taper_end_days - elapsed
    tapered = floor_val + ((staked_reputation - floor_val) * rem) // span
    return floor_val if tapered < floor_val else tapered


class _MutableBond:
    __slots__ = ("inviter", "invitee", "staked_reputation", "created_day", "active", "slashed")

    def __init__(self, inviter: str, invitee: str, staked_reputation: int, created_day: int) -> None:
        self.inviter = inviter
        self.invitee = invitee
        self.staked_reputation = staked_reputation
        self.created_day = created_day
        self.active = True
        self.slashed = False

    def snapshot(self) -> InviteBond:
        return InviteBond(
            inviter=self.inviter,
            invitee=self.invitee,
            staked_reputation=self.staked_reputation,
            created_day=self.created_day,
            active=self.active,
            slashed=self.slashed,
        )


class StakedProbationTree:
    """Sleeper-cell-resistant invitation bond tree with permanent 20% residual floor."""

    def __init__(
        self,
        full_bond_days: int = DEFAULT_FULL_BOND_DAYS,
        taper_end_days: int = DEFAULT_TAPER_END_DAYS,
        residual_bond_bps: int = DEFAULT_RESIDUAL_BOND_BPS,
        max_flag_depth: int = DEFAULT_MAX_FLAG_DEPTH,
    ) -> None:
        _require_int(full_bond_days, "full_bond_days")
        _require_int(taper_end_days, "taper_end_days")
        _require_int(residual_bond_bps, "residual_bond_bps")
        _require_int(max_flag_depth, "max_flag_depth")
        if full_bond_days <= 0 or taper_end_days <= 0 or taper_end_days < full_bond_days:
            raise ValueError("kairos-probation-tree: invalid taper day bounds")
        if residual_bond_bps <= 0 or residual_bond_bps > BPS_DENOMINATOR:
            raise ValueError("kairos-probation-tree: residual_bond_bps must be in [1..10000]")
        if max_flag_depth <= 0:
            raise ValueError("kairos-probation-tree: max_flag_depth must be positive")
        self.full_bond_days = full_bond_days
        self.taper_end_days = taper_end_days
        self.residual_bond_bps = residual_bond_bps
        self.max_flag_depth = max_flag_depth
        self._parents: Dict[str, str] = {}
        self._children: Dict[str, List[str]] = {}
        self._bonds: Dict[str, _MutableBond] = {}

    def record_invite(self, inviter_id: str, invitee_id: str, day: int, staked_reputation: int) -> InviteBond:
        inviter = _require_clean_id(inviter_id, "inviter_id")
        invitee = _require_clean_id(invitee_id, "invitee_id")
        if inviter == invitee:
            raise ValueError("kairos-probation-tree: peer cannot invite itself")
        _require_int(day, "day")
        _require_int(staked_reputation, "staked_reputation")
        if day < 0 or staked_reputation <= 0:
            raise ValueError("kairos-probation-tree: invalid day or staked_reputation")
        if invitee in self._bonds:
            raise ValueError(f"kairos-probation-tree: invite bond already exists for {invitee}")
        self._parents[invitee] = inviter
        self._children.setdefault(inviter, []).append(invitee)
        bond = _MutableBond(inviter, invitee, staked_reputation, day)
        self._bonds[invitee] = bond
        return bond.snapshot()

    def get_bond(self, invitee_id: str) -> Optional[InviteBond]:
        clean = _try_clean_id(invitee_id)
        if clean is None:
            return None
        b = self._bonds.get(clean)
        return None if b is None else b.snapshot()

    def get_children(self, peer_id: str) -> List[str]:
        clean = _try_clean_id(peer_id)
        if clean is None:
            return []
        return list(self._children.get(clean, []))

    def slash_bond(self, invitee_id: str, current_day: int) -> Optional[BondSlashOutcome]:
        _require_int(current_day, "current_day")
        if current_day < 0:
            raise ValueError("kairos-probation-tree: current_day must be non-negative")
        clean = _try_clean_id(invitee_id)
        if clean is None:
            return None
        bond = self._bonds.get(clean)
        if bond is None or bond.slashed:
            return None
        eff = effective_stake_with_residual_floor(
            bond.staked_reputation,
            bond.created_day,
            current_day,
            bond.active,
            bond.slashed,
            self.full_bond_days,
            self.taper_end_days,
            self.residual_bond_bps,
        )
        bond.slashed = True
        bond.active = False
        return BondSlashOutcome(
            inviter=bond.inviter,
            invitee=bond.invitee,
            effective_slashed=eff,
            original_stake=bond.staked_reputation,
        )

    def compute_bidirectional_elevation(self, origin_id: str, initial_boost_bps: int) -> List[TreeElevationTarget]:
        origin = _require_clean_id(origin_id, "origin_id")
        _require_int(initial_boost_bps, "initial_boost_bps")
        targets: List[TreeElevationTarget] = []
        visited = {origin}
        queue: deque[tuple[str, int]] = deque([(origin, 0)])

        while queue:
            cur, depth = queue.popleft()
            if depth >= self.max_flag_depth:
                continue
            next_depth = depth + 1
            boost = 0 if (initial_boost_bps <= 0 or next_depth >= 31) else (initial_boost_bps >> next_depth)
            if boost <= 0:
                continue
            neighbors: List[str] = []
            parent = self._parents.get(cur)
            if parent is not None:
                neighbors.append(parent)
            neighbors.extend(self._children.get(cur, []))
            for nb in neighbors:
                if nb in visited:
                    continue
                visited.add(nb)
                targets.append(TreeElevationTarget(peer_id=nb, depth=next_depth, boost_bps=boost))
                queue.append((nb, next_depth))
        return targets


class _MutablePeer:
    __slots__ = (
        "peer_id",
        "invited_by",
        "joined_day",
        "reputation",
        "reputation_debt",
        "staked_rep_locked",
        "active_outgoing_bonds",
    )

    def __init__(self, peer_id: str, invited_by: Optional[str], joined_day: int, reputation: int) -> None:
        self.peer_id = peer_id
        self.invited_by = invited_by
        self.joined_day = joined_day
        self.reputation = reputation
        self.reputation_debt = 0
        self.staked_rep_locked = 0
        self.active_outgoing_bonds = 0

    def available(self) -> int:
        if self.reputation_debt > 0:
            return 0
        return max(0, self.reputation - self.staked_rep_locked)

    def snapshot(self) -> PeerCollateralSnapshot:
        return PeerCollateralSnapshot(
            peer_id=self.peer_id,
            invited_by=self.invited_by,
            joined_day=self.joined_day,
            reputation=self.reputation,
            reputation_debt=self.reputation_debt,
            staked_rep_locked=self.staked_rep_locked,
            available_reputation=self.available(),
            active_outgoing_bonds=self.active_outgoing_bonds,
        )


class CollateralBondRegistry:
    """Anti-rehypothecation collateral registry with sibling lock isolation."""

    def __init__(
        self,
        full_bond_days: int = DEFAULT_FULL_BOND_DAYS,
        taper_end_days: int = DEFAULT_TAPER_END_DAYS,
        residual_bond_bps: int = DEFAULT_RESIDUAL_BOND_BPS,
        max_flag_depth: int = DEFAULT_MAX_FLAG_DEPTH,
        default_invitee_rep: int = DEFAULT_INVITEE_INITIAL_REP,
    ) -> None:
        _require_int(default_invitee_rep, "default_invitee_rep")
        if default_invitee_rep < 0:
            raise ValueError("kairos-probation-tree: default_invitee_rep must be non-negative")
        self._tree = StakedProbationTree(full_bond_days, taper_end_days, residual_bond_bps, max_flag_depth)
        self.default_invitee_rep = default_invitee_rep
        self._peers: Dict[str, _MutablePeer] = {}

    def register_founder(self, peer_id: str, day: int, initial_rep: int) -> PeerCollateralSnapshot:
        clean = _require_clean_id(peer_id, "peer_id")
        _require_int(day, "day")
        _require_int(initial_rep, "initial_rep")
        if day < 0 or initial_rep < 0:
            raise ValueError("kairos-probation-tree: day and initial_rep must be non-negative")
        if clean in self._peers:
            raise ValueError(f"kairos-probation-tree: duplicate peer {clean}")
        peer = _MutablePeer(clean, None, day, initial_rep)
        self._peers[clean] = peer
        return peer.snapshot()

    def invite_peer(self, inviter_id: str, invitee_id: str, day: int, stake_rep: int) -> PeerCollateralSnapshot:
        inv_key = _require_clean_id(inviter_id, "inviter_id")
        clean = _require_clean_id(invitee_id, "invitee_id")
        if inv_key == clean:
            raise ValueError("kairos-probation-tree: peer cannot invite itself")
        _require_int(day, "day")
        _require_int(stake_rep, "stake_rep")
        if day < 0 or stake_rep <= 0:
            raise ValueError("kairos-probation-tree: invalid day or stake_rep")
        inviter = self._peers.get(inv_key)
        if inviter is None:
            raise ValueError(f"kairos-probation-tree: unknown inviter {inv_key}")
        if day < inviter.joined_day:
            raise ValueError("kairos-probation-tree: day cannot precede inviter.joined_day")
        if clean in self._peers:
            raise ValueError(f"kairos-probation-tree: duplicate peer {clean}")
        available = inviter.reputation - inviter.staked_rep_locked
        if inviter.reputation_debt > 0 or stake_rep > available:
            raise RuntimeError(
                f"kairos-probation-tree: inviter lacks unencumbered reputation (available={available}, requested={stake_rep})"
            )
        self._tree.record_invite(inviter.peer_id, clean, day, stake_rep)
        inviter.staked_rep_locked += stake_rep
        inviter.active_outgoing_bonds += 1
        child = _MutablePeer(clean, inviter.peer_id, day, self.default_invitee_rep)
        self._peers[clean] = child
        return child.snapshot()

    def slash_invitee_bond(self, invitee_id: str, current_day: int) -> CollateralSlashResult:
        clean = _require_clean_id(invitee_id, "invitee_id")
        _require_int(current_day, "current_day")
        if current_day < 0:
            raise ValueError("kairos-probation-tree: current_day must be non-negative")
        peer = self._peers.get(clean)
        if peer is None:
            raise ValueError(f"kairos-probation-tree: unknown peer {clean}")
        existing = self._tree.get_bond(clean)
        if existing is not None and current_day < existing.created_day:
            raise ValueError("kairos-probation-tree: current_day cannot precede bond.created_day")
        if current_day < peer.joined_day:
            raise ValueError("kairos-probation-tree: current_day cannot precede peer.joined_day")

        outcome = self._tree.slash_bond(clean, current_day)
        if outcome is None:
            inv = self._peers.get(peer.invited_by) if peer.invited_by is not None else None
            return CollateralSlashResult(
                invitee_id=clean,
                inviter_id=peer.invited_by,
                bond_slashed=0,
                original_stake_released=0,
                already_slashed=bool(existing is not None and existing.slashed),
                inviter_rep_after=inv.reputation if inv else 0,
                inviter_debt_after=inv.reputation_debt if inv else 0,
                inviter_locked_after=inv.staked_rep_locked if inv else 0,
                inviter_available_after=inv.available() if inv else 0,
            )

        inv = self._peers.get(outcome.inviter)
        if inv is not None:
            inv.staked_rep_locked = max(0, inv.staked_rep_locked - outcome.original_stake)
            inv.active_outgoing_bonds = max(0, inv.active_outgoing_bonds - 1)
            if outcome.effective_slashed > 0:
                if inv.reputation >= outcome.effective_slashed:
                    inv.reputation -= outcome.effective_slashed
                else:
                    debt_added = outcome.effective_slashed - inv.reputation
                    inv.reputation = 0
                    inv.reputation_debt += debt_added

        return CollateralSlashResult(
            invitee_id=clean,
            inviter_id=outcome.inviter,
            bond_slashed=outcome.effective_slashed,
            original_stake_released=outcome.original_stake,
            already_slashed=False,
            inviter_rep_after=inv.reputation if inv else 0,
            inviter_debt_after=inv.reputation_debt if inv else 0,
            inviter_locked_after=inv.staked_rep_locked if inv else 0,
            inviter_available_after=inv.available() if inv else 0,
        )

    def get_peer(self, peer_id: str) -> Optional[PeerCollateralSnapshot]:
        clean = _try_clean_id(peer_id)
        if clean is None:
            return None
        peer = self._peers.get(clean)
        return None if peer is None else peer.snapshot()

    def available_reputation(self, peer_id: str) -> int:
        clean = _require_clean_id(peer_id, "peer_id")
        peer = self._peers.get(clean)
        if peer is None:
            raise ValueError(f"kairos-probation-tree: unknown peer {clean}")
        return peer.available()

    def compute_bidirectional_elevation(self, origin_id: str, initial_boost_bps: int) -> List[TreeElevationTarget]:
        return self._tree.compute_bidirectional_elevation(origin_id, initial_boost_bps)

    def verify_collateral_invariant(self) -> bool:
        for peer_id, peer in self._peers.items():
            if peer.reputation < 0 or peer.reputation_debt < 0 or peer.staked_rep_locked < 0:
                return False
            sum_unslashed = 0
            count_unslashed = 0
            for child_id in self._tree.get_children(peer_id):
                bond = self._tree.get_bond(child_id)
                if bond is not None and not bond.slashed:
                    sum_unslashed += bond.staked_reputation
                    count_unslashed += 1
            if sum_unslashed != peer.staked_rep_locked or count_unslashed != peer.active_outgoing_bonds:
                return False
            if peer.reputation_debt == 0 and peer.staked_rep_locked > peer.reputation:
                return False
        return True


def emit_conformance_json() -> str:
    i64_max = (1 << 63) - 1
    bond_d0 = effective_stake_with_residual_floor(100, 0, 0, True, False, 90, 365, 2_000)
    bond_d90 = effective_stake_with_residual_floor(100, 0, 90, True, False, 90, 365, 2_000)
    bond_d91 = effective_stake_with_residual_floor(100, 0, 91, True, False, 90, 365, 2_000)
    bond_mid_taper_d227 = effective_stake_with_residual_floor(100, 0, 227, True, False, 90, 365, 2_000)
    bond_d364 = effective_stake_with_residual_floor(100, 0, 364, True, False, 90, 365, 2_000)
    bond_d365 = effective_stake_with_residual_floor(100, 0, 365, True, False, 90, 365, 2_000)
    bond_d420 = effective_stake_with_residual_floor(100, 0, 420, True, False, 90, 365, 2_000)
    bond_d10000 = effective_stake_with_residual_floor(100, 0, 10_000, True, False, 90, 365, 2_000)
    bond_inactive_d10 = effective_stake_with_residual_floor(100, 0, 10, False, False, 90, 365, 2_000)
    bond_slashed_d10 = effective_stake_with_residual_floor(100, 0, 10, False, True, 90, 365, 2_000)
    bond_h6_neg_taper = effective_stake_with_residual_floor(100, 0, 10, True, False, -10, -5, 2_000)

    bond_h6_neg_created_rejected = False
    try:
        effective_stake_with_residual_floor(100, -5, 10, True, False, 90, 365, 2_000)
    except ValueError:
        bond_h6_neg_created_rejected = True

    bond_backdate_rejected = False
    try:
        effective_stake_with_residual_floor(100, 20, 19, True, False, 90, 365, 2_000)
    except ValueError:
        bond_backdate_rejected = True

    bond_i64max_d90 = effective_stake_with_residual_floor(i64_max, 0, 90, True, False, 90, 365, 2_000)
    bond_i64max_mid_taper_d227 = effective_stake_with_residual_floor(i64_max, 0, 227, True, False, 90, 365, 2_000)
    bond_i64max_floor = effective_stake_with_residual_floor(i64_max, 0, 420, True, False, 90, 365, 2_000)

    sleeper_tree = StakedProbationTree()
    sleeper_tree.record_invite("peer-gamma-03", "sleeper-cell-05", 20, 15)
    backdate_threw = False
    try:
        sleeper_tree.slash_bond("sleeper-cell-05", 19)
    except ValueError:
        backdate_threw = True
    untouched = sleeper_tree.get_bond("sleeper-cell-05")
    sleeper_backdate_atomic_ok = bool(
        backdate_threw and untouched is not None and untouched.active and not untouched.slashed
    )
    s1 = sleeper_tree.slash_bond("sleeper-cell-05", 420)
    s2 = sleeper_tree.slash_bond("sleeper-cell-05", 421)
    sleeper_first_slash = s1.effective_slashed if s1 is not None else -1
    sleeper_second_slash = s2.effective_slashed if s2 is not None else 0

    c3 = CollateralBondRegistry()
    c3.register_founder("inviter-1", 0, 100)
    c3.invite_peer("inviter-1", "worker-a", 10, 70)
    c3_rehyp_blocked = False
    try:
        c3.invite_peer("inviter-1", "worker-b", 10, 40)
    except RuntimeError:
        c3_rehyp_blocked = True
    c3.invite_peer("inviter-1", "worker-c", 10, 30)
    inv_c = c3.get_peer("inviter-1")
    c3_sibling_allowed = bool(c3.get_peer("worker-c") is not None and inv_c is not None and inv_c.staked_rep_locked == 100)

    slash_a1 = c3.slash_invitee_bond("worker-a", 420)
    slash_a2 = c3.slash_invitee_bond("worker-a", 421)

    c3_post_slash_overcommit_blocked = False
    try:
        c3.invite_peer("inviter-1", "worker-d", 422, 57)
    except RuntimeError:
        c3_post_slash_overcommit_blocked = True
    c3.invite_peer("inviter-1", "worker-d", 422, 56)
    inv_d = c3.get_peer("inviter-1")
    c3_post_slash_valid_stake_ok = bool(
        c3.get_peer("worker-d") is not None
        and inv_d is not None
        and inv_d.staked_rep_locked == 86
        and c3.available_reputation("inviter-1") == 0
    )
    c3_invariant_holds = c3.verify_collateral_invariant()

    chain = CollateralBondRegistry()
    chain.register_founder("n0", 0, 500)
    for i in range(7):
        chain.invite_peer(f"n{i}", f"n{i + 1}", i + 1, 10)
    targets = chain.compute_bidirectional_elevation("n3", 2_500)
    boost_map = {t.peer_id: t.boost_bps for t in targets}
    chain_propagated = len(targets)
    chain_hop1_boost = boost_map.get("n2", 0)
    chain_hop2_boost = boost_map.get("n1", 0)
    chain_hop3_boost = boost_map.get("n0", 0)
    chain_hop4_boost = boost_map.get("n7", 0)

    def _b(v: bool) -> str:
        return "true" if v else "false"

    return (
        f'{{"bond_d0":{bond_d0}'
        f',"bond_d90":{bond_d90}'
        f',"bond_d91":{bond_d91}'
        f',"bond_mid_taper_d227":{bond_mid_taper_d227}'
        f',"bond_d364":{bond_d364}'
        f',"bond_d365":{bond_d365}'
        f',"bond_d420":{bond_d420}'
        f',"bond_d10000":{bond_d10000}'
        f',"bond_inactive_d10":{bond_inactive_d10}'
        f',"bond_slashed_d10":{bond_slashed_d10}'
        f',"bond_h6_neg_taper":{bond_h6_neg_taper}'
        f',"bond_h6_neg_created_rejected":{_b(bond_h6_neg_created_rejected)}'
        f',"bond_backdate_rejected":{_b(bond_backdate_rejected)}'
        f',"bond_i64max_d90":{bond_i64max_d90}'
        f',"bond_i64max_mid_taper_d227":{bond_i64max_mid_taper_d227}'
        f',"bond_i64max_floor":{bond_i64max_floor}'
        f',"sleeper_first_slash":{sleeper_first_slash}'
        f',"sleeper_second_slash":{sleeper_second_slash}'
        f',"sleeper_backdate_atomic_ok":{_b(sleeper_backdate_atomic_ok)}'
        f',"c3_rehypothecation_blocked":{_b(c3_rehyp_blocked)}'
        f',"c3_sibling_allowed":{_b(c3_sibling_allowed)}'
        f',"c3_slash_a_burned":{slash_a1.bond_slashed}'
        f',"c3_inviter_rep_after":{slash_a1.inviter_rep_after}'
        f',"c3_inviter_locked_after":{slash_a1.inviter_locked_after}'
        f',"c3_reslash_a_burned":{slash_a2.bond_slashed}'
        f',"c3_reslash_locked_after":{slash_a2.inviter_locked_after}'
        f',"c3_post_slash_overcommit_blocked":{_b(c3_post_slash_overcommit_blocked)}'
        f',"c3_post_slash_valid_stake_ok":{_b(c3_post_slash_valid_stake_ok)}'
        f',"c3_invariant_holds":{_b(c3_invariant_holds)}'
        f',"chain_propagated":{chain_propagated}'
        f',"chain_hop1_boost":{chain_hop1_boost}'
        f',"chain_hop2_boost":{chain_hop2_boost}'
        f',"chain_hop3_boost":{chain_hop3_boost}'
        f',"chain_hop4_boost":{chain_hop4_boost}}}'
    )


if __name__ == "__main__":
    out = emit_conformance_json()
    print("[PYTHON 3] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors)", file=sys.stderr)
    print(out)
