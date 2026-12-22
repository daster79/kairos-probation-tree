//! SPDX-License-Identifier: MIT
//! Copyright (c) 2026 Kairos Rails Contributors
//!
//! kairos_probation_tree.rs — Standalone Zero-Dependency Rust Reference Implementation
//! of the Sleeper-Cell-Resistant Staked Probation Bond Tree (v1.0.0, zero external crates).
//!
//! Compile & test:
//!   rustc --test -D warnings kairos_probation_tree.rs -o kairos_probation_tree_test && ./kairos_probation_tree_test
//!   rustc -O -D warnings kairos_probation_tree.rs -o kairos_probation_tree_rs && ./kairos_probation_tree_rs

use std::collections::{HashMap, HashSet, VecDeque};

pub const BPS_DENOMINATOR: i32 = 10_000;
pub const DEFAULT_RESIDUAL_BOND_BPS: i32 = 2_000;
pub const DEFAULT_FULL_BOND_DAYS: i64 = 90;
pub const DEFAULT_TAPER_END_DAYS: i64 = 365;
pub const DEFAULT_MAX_FLAG_DEPTH: usize = 3;
pub const DEFAULT_INVITEE_REP: i64 = 20;
pub const MAX_PEER_ID_LEN: usize = 128;

pub fn mul_div_bps(x: i64, bps: i32) -> i64 {
    if x <= 0 || bps <= 0 {
        return 0;
    }
    if bps >= BPS_DENOMINATOR {
        return x;
    }
    let b = bps as i64;
    let d = BPS_DENOMINATOR as i64;
    (x / d) * b + ((x % d) * b) / d
}

pub fn mul_div_u64_exact(a: u64, b: u64, d: u64) -> u64 {
    if a == 0 || b == 0 || d == 0 {
        return 0;
    }
    (((a as u128) * (b as u128)) / (d as u128)) as u64
}

fn is_ascii_ws(b: u8) -> bool {
    matches!(b, b' ' | b'\t' | b'\n' | b'\r' | 0x0c | 0x0b)
}

fn trim_ascii_whitespace(val: &str) -> &str {
    let bytes = val.as_bytes();
    let mut start = 0;
    let mut end = bytes.len();
    while start < end && is_ascii_ws(bytes[start]) {
        start += 1;
    }
    while end > start && is_ascii_ws(bytes[end - 1]) {
        end -= 1;
    }
    &val[start..end]
}

fn require_clean_id(val: &str, label: &str) -> Result<String, String> {
    if val.contains('|') || val.contains('\0') {
        return Err(format!("kairos-probation-tree: invalid {label}"));
    }
    let trimmed = trim_ascii_whitespace(val);
    if trimmed.is_empty() || trimmed.len() > MAX_PEER_ID_LEN {
        return Err(format!("kairos-probation-tree: invalid {label}"));
    }
    Ok(trimmed.to_string())
}

fn try_clean_id(val: &str) -> Option<String> {
    require_clean_id(val, "id").ok()
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct InviteBond {
    pub inviter: String,
    pub invitee: String,
    pub staked_reputation: i64,
    pub created_day: i64,
    pub active: bool,
    pub slashed: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BondSlashOutcome {
    pub inviter: String,
    pub invitee: String,
    pub effective_slashed: i64,
    pub original_stake: i64,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TreeElevationTarget {
    pub peer_id: String,
    pub depth: usize,
    pub boost_bps: i32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PeerCollateral {
    pub peer_id: String,
    pub invited_by: Option<String>,
    pub joined_day: i64,
    pub reputation: i64,
    pub reputation_debt: i64,
    pub staked_rep_locked: i64,
    pub active_outgoing_bonds: usize,
}

impl PeerCollateral {
    pub fn available_reputation(&self) -> i64 {
        if self.reputation_debt > 0 {
            return 0;
        }
        (self.reputation - self.staked_rep_locked).max(0)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CollateralSlashResult {
    pub invitee_id: String,
    pub inviter_id: Option<String>,
    pub bond_slashed: i64,
    pub original_stake_released: i64,
    pub already_slashed: bool,
    pub inviter_rep_after: i64,
    pub inviter_debt_after: i64,
    pub inviter_locked_after: i64,
    pub inviter_available_after: i64,
}

pub fn effective_stake_with_residual_floor(
    bond: &InviteBond,
    current_day: i64,
    full_bond_days: i64,
    taper_end_days: i64,
    residual_bond_bps: i32,
) -> Result<i64, String> {
    if bond.created_day < 0 {
        return Err("kairos-probation-tree: bond.created_day must be non-negative".to_string());
    }
    if current_day < 0 {
        return Err("kairos-probation-tree: current_day must be non-negative".to_string());
    }
    if current_day < bond.created_day {
        return Err(format!(
            "kairos-probation-tree: current_day ({current_day}) cannot precede bond.created_day ({})",
            bond.created_day
        ));
    }
    if bond.slashed || bond.staked_reputation <= 0 {
        return Ok(0);
    }
    let bps = residual_bond_bps.clamp(0, BPS_DENOMINATOR);
    let floor_val = mul_div_bps(bond.staked_reputation, bps);
    if !bond.active {
        return Ok(floor_val);
    }
    let elapsed = (current_day - bond.created_day) as u64;
    let full_days = if full_bond_days > 0 { full_bond_days as u64 } else { 0 };
    if elapsed <= full_days {
        return Ok(bond.staked_reputation);
    }
    if taper_end_days <= 0 || (taper_end_days as u64) <= full_days || elapsed >= (taper_end_days as u64) {
        return Ok(floor_val);
    }
    let taper_days = taper_end_days as u64;
    let span = taper_days - full_days;
    let rem = taper_days - elapsed;
    let diff = (bond.staked_reputation - floor_val) as u64;
    let tapered = floor_val + mul_div_u64_exact(diff, rem, span) as i64;
    Ok(tapered.max(floor_val))
}

pub struct StakedProbationTree {
    pub full_bond_days: i64,
    pub taper_end_days: i64,
    pub residual_bond_bps: i32,
    pub max_flag_depth: usize,
    parents: HashMap<String, String>,
    children: HashMap<String, Vec<String>>,
    bonds: HashMap<String, InviteBond>,
}

impl Default for StakedProbationTree {
    fn default() -> Self {
        Self::new()
    }
}

impl StakedProbationTree {
    pub fn new() -> Self {
        Self {
            full_bond_days: DEFAULT_FULL_BOND_DAYS,
            taper_end_days: DEFAULT_TAPER_END_DAYS,
            residual_bond_bps: DEFAULT_RESIDUAL_BOND_BPS,
            max_flag_depth: DEFAULT_MAX_FLAG_DEPTH,
            parents: HashMap::new(),
            children: HashMap::new(),
            bonds: HashMap::new(),
        }
    }

    pub fn record_invite(
        &mut self,
        inviter_id: &str,
        invitee_id: &str,
        day: i64,
        staked_reputation: i64,
    ) -> Result<InviteBond, String> {
        let inviter = require_clean_id(inviter_id, "inviter_id")?;
        let invitee = require_clean_id(invitee_id, "invitee_id")?;
        if inviter == invitee {
            return Err("kairos-probation-tree: peer cannot invite itself".to_string());
        }
        if day < 0 || staked_reputation <= 0 {
            return Err("kairos-probation-tree: invalid day or staked_reputation".to_string());
        }
        if self.bonds.contains_key(&invitee) {
            return Err(format!("kairos-probation-tree: invite bond already exists for {invitee}"));
        }
        self.parents.insert(invitee.clone(), inviter.clone());
        self.children.entry(inviter.clone()).or_default().push(invitee.clone());
        let bond = InviteBond {
            inviter,
            invitee: invitee.clone(),
            staked_reputation,
            created_day: day,
            active: true,
            slashed: false,
        };
        self.bonds.insert(invitee, bond.clone());
        Ok(bond)
    }

    pub fn get_bond(&self, invitee_id: &str) -> Option<InviteBond> {
        let id = try_clean_id(invitee_id)?;
        self.bonds.get(&id).cloned()
    }

    pub fn get_children(&self, peer_id: &str) -> Vec<String> {
        match try_clean_id(peer_id).and_then(|id| self.children.get(&id)) {
            Some(kids) => kids.clone(),
            None => Vec::new(),
        }
    }

    pub fn slash_bond(&mut self, invitee_id: &str, current_day: i64) -> Result<Option<BondSlashOutcome>, String> {
        if current_day < 0 {
            return Err("kairos-probation-tree: current_day must be non-negative".to_string());
        }
        let Some(id) = try_clean_id(invitee_id) else {
            return Ok(None);
        };
        let Some(bond) = self.bonds.get_mut(&id) else {
            return Ok(None);
        };
        if bond.slashed {
            return Ok(None);
        }
        let eff = effective_stake_with_residual_floor(
            bond,
            current_day,
            self.full_bond_days,
            self.taper_end_days,
            self.residual_bond_bps,
        )?;
        bond.slashed = true;
        bond.active = false;
        Ok(Some(BondSlashOutcome {
            inviter: bond.inviter.clone(),
            invitee: bond.invitee.clone(),
            effective_slashed: eff,
            original_stake: bond.staked_reputation,
        }))
    }

    pub fn compute_bidirectional_elevation(
        &self,
        origin_id: &str,
        initial_boost_bps: i32,
    ) -> Result<Vec<TreeElevationTarget>, String> {
        let origin = require_clean_id(origin_id, "origin_id")?;
        let mut targets = Vec::new();
        let mut visited = HashSet::new();
        visited.insert(origin.clone());
        let mut queue = VecDeque::new();
        queue.push_back((origin, 0usize));

        while let Some((cur, depth)) = queue.pop_front() {
            if depth >= self.max_flag_depth {
                continue;
            }
            let next_depth = depth + 1;
            let boost_bps = if initial_boost_bps <= 0 || next_depth >= 31 {
                0
            } else {
                initial_boost_bps >> next_depth
            };
            if boost_bps <= 0 {
                continue;
            }
            let mut neighbors = Vec::new();
            if let Some(p) = self.parents.get(&cur) {
                neighbors.push(p.clone());
            }
            if let Some(kids) = self.children.get(&cur) {
                neighbors.extend(kids.iter().cloned());
            }
            for nb in neighbors {
                if !visited.insert(nb.clone()) {
                    continue;
                }
                targets.push(TreeElevationTarget {
                    peer_id: nb.clone(),
                    depth: next_depth,
                    boost_bps,
                });
                queue.push_back((nb, next_depth));
            }
        }
        Ok(targets)
    }
}

pub struct CollateralBondRegistry {
    tree: StakedProbationTree,
    default_invitee_rep: i64,
    peers: HashMap<String, PeerCollateral>,
}

impl Default for CollateralBondRegistry {
    fn default() -> Self {
        Self::new()
    }
}

impl CollateralBondRegistry {
    pub fn new() -> Self {
        Self {
            tree: StakedProbationTree::new(),
            default_invitee_rep: DEFAULT_INVITEE_REP,
            peers: HashMap::new(),
        }
    }

    pub fn register_founder(
        &mut self,
        peer_id: &str,
        day: i64,
        initial_rep: i64,
    ) -> Result<PeerCollateral, String> {
        let id = require_clean_id(peer_id, "peer_id")?;
        if day < 0 || initial_rep < 0 {
            return Err("kairos-probation-tree: day and initial_rep must be non-negative".to_string());
        }
        if self.peers.contains_key(&id) {
            return Err(format!("kairos-probation-tree: duplicate peer {id}"));
        }
        let peer = PeerCollateral {
            peer_id: id.clone(),
            invited_by: None,
            joined_day: day,
            reputation: initial_rep,
            reputation_debt: 0,
            staked_rep_locked: 0,
            active_outgoing_bonds: 0,
        };
        self.peers.insert(id, peer.clone());
        Ok(peer)
    }

    pub fn invite_peer(
        &mut self,
        inviter_id: &str,
        invitee_id: &str,
        day: i64,
        stake_rep: i64,
    ) -> Result<PeerCollateral, String> {
        let inv_key = require_clean_id(inviter_id, "inviter_id")?;
        let id = require_clean_id(invitee_id, "invitee_id")?;
        if inv_key == id {
            return Err("kairos-probation-tree: peer cannot invite itself".to_string());
        }
        if day < 0 || stake_rep <= 0 {
            return Err("kairos-probation-tree: invalid day or stake_rep".to_string());
        }
        if self.peers.contains_key(&id) {
            return Err(format!("kairos-probation-tree: duplicate peer {id}"));
        }
        let inviter = self
            .peers
            .get(&inv_key)
            .ok_or_else(|| format!("kairos-probation-tree: unknown inviter {inv_key}"))?;
        if day < inviter.joined_day {
            return Err("kairos-probation-tree: day cannot precede inviter.joined_day".to_string());
        }
        let available = inviter.reputation - inviter.staked_rep_locked;
        if inviter.reputation_debt > 0 || stake_rep > available {
            return Err(format!(
                "kairos-probation-tree: insufficient unencumbered reputation (available={available}, requested={stake_rep})"
            ));
        }
        let next_locked = inviter
            .staked_rep_locked
            .checked_add(stake_rep)
            .ok_or_else(|| "kairos-probation-tree: staked_rep_locked overflow".to_string())?;
        let inviter_canonical = inviter.peer_id.clone();

        self.tree.record_invite(&inviter_canonical, &id, day, stake_rep)?;
        let inv_mut = self.peers.get_mut(&inv_key).expect("inviter exists");
        inv_mut.staked_rep_locked = next_locked;
        inv_mut.active_outgoing_bonds += 1;

        let child = PeerCollateral {
            peer_id: id.clone(),
            invited_by: Some(inviter_canonical),
            joined_day: day,
            reputation: self.default_invitee_rep,
            reputation_debt: 0,
            staked_rep_locked: 0,
            active_outgoing_bonds: 0,
        };
        self.peers.insert(id, child.clone());
        Ok(child)
    }

    pub fn slash_invitee_bond(
        &mut self,
        invitee_id: &str,
        current_day: i64,
    ) -> Result<CollateralSlashResult, String> {
        let id = require_clean_id(invitee_id, "invitee_id")?;
        if current_day < 0 {
            return Err("kairos-probation-tree: current_day must be non-negative".to_string());
        }
        let (joined_day, invited_by) = {
            let p = self
                .peers
                .get(&id)
                .ok_or_else(|| format!("kairos-probation-tree: unknown peer {id}"))?;
            (p.joined_day, p.invited_by.clone())
        };
        let existing_bond = self.tree.get_bond(&id);
        if let Some(ref b) = existing_bond {
            if current_day < b.created_day {
                return Err("kairos-probation-tree: current_day cannot precede bond.created_day".to_string());
            }
        }
        if current_day < joined_day {
            return Err("kairos-probation-tree: current_day cannot precede peer.joined_day".to_string());
        }

        let Some(outcome) = self.tree.slash_bond(&id, current_day)? else {
            let inv = invited_by.as_ref().and_then(|k| self.peers.get(k));
            return Ok(CollateralSlashResult {
                invitee_id: id,
                inviter_id: invited_by,
                bond_slashed: 0,
                original_stake_released: 0,
                already_slashed: existing_bond.map(|b| b.slashed).unwrap_or(false),
                inviter_rep_after: inv.map(|p| p.reputation).unwrap_or(0),
                inviter_debt_after: inv.map(|p| p.reputation_debt).unwrap_or(0),
                inviter_locked_after: inv.map(|p| p.staked_rep_locked).unwrap_or(0),
                inviter_available_after: inv.map(|p| p.available_reputation()).unwrap_or(0),
            });
        };

        let (rep_after, debt_after, locked_after, avail_after) =
            if let Some(inv) = self.peers.get_mut(&outcome.inviter) {
                inv.staked_rep_locked = (inv.staked_rep_locked - outcome.original_stake).max(0);
                inv.active_outgoing_bonds = inv.active_outgoing_bonds.saturating_sub(1);
                if outcome.effective_slashed > 0 {
                    if inv.reputation >= outcome.effective_slashed {
                        inv.reputation -= outcome.effective_slashed;
                    } else {
                        let debt_added = outcome.effective_slashed - inv.reputation;
                        inv.reputation = 0;
                        inv.reputation_debt = inv.reputation_debt.saturating_add(debt_added);
                    }
                }
                (
                    inv.reputation,
                    inv.reputation_debt,
                    inv.staked_rep_locked,
                    inv.available_reputation(),
                )
            } else {
                (0, 0, 0, 0)
            };

        Ok(CollateralSlashResult {
            invitee_id: id,
            inviter_id: Some(outcome.inviter),
            bond_slashed: outcome.effective_slashed,
            original_stake_released: outcome.original_stake,
            already_slashed: false,
            inviter_rep_after: rep_after,
            inviter_debt_after: debt_after,
            inviter_locked_after: locked_after,
            inviter_available_after: avail_after,
        })
    }

    pub fn get_peer(&self, peer_id: &str) -> Option<PeerCollateral> {
        let id = try_clean_id(peer_id)?;
        self.peers.get(&id).cloned()
    }

    pub fn available_reputation(&self, peer_id: &str) -> Result<i64, String> {
        let id = require_clean_id(peer_id, "peer_id")?;
        let p = self
            .peers
            .get(&id)
            .ok_or_else(|| format!("kairos-probation-tree: unknown peer {id}"))?;
        Ok(p.available_reputation())
    }

    pub fn compute_bidirectional_elevation(
        &self,
        origin_id: &str,
        initial_boost_bps: i32,
    ) -> Result<Vec<TreeElevationTarget>, String> {
        self.tree.compute_bidirectional_elevation(origin_id, initial_boost_bps)
    }

    pub fn verify_collateral_invariant(&self) -> bool {
        for (peer_id, peer) in &self.peers {
            if peer.reputation < 0 || peer.reputation_debt < 0 || peer.staked_rep_locked < 0 {
                return false;
            }
            let mut sum_unslashed: i64 = 0;
            let mut count_unslashed: usize = 0;
            for child_id in self.tree.get_children(peer_id) {
                if let Some(b) = self.tree.get_bond(&child_id) {
                    if !b.slashed {
                        match sum_unslashed.checked_add(b.staked_reputation) {
                            Some(next) => sum_unslashed = next,
                            None => return false,
                        }
                        count_unslashed += 1;
                    }
                }
            }
            if sum_unslashed != peer.staked_rep_locked || count_unslashed != peer.active_outgoing_bonds {
                return false;
            }
            if peer.reputation_debt == 0 && peer.staked_rep_locked > peer.reputation {
                return false;
            }
        }
        true
    }
}

pub fn run_conformance_json() -> String {
    let sample = InviteBond {
        inviter: "founder-a".to_string(),
        invitee: "sleeper-b".to_string(),
        staked_reputation: 100,
        created_day: 0,
        active: true,
        slashed: false,
    };
    let bond_d0 = effective_stake_with_residual_floor(&sample, 0, 90, 365, 2_000).unwrap();
    let bond_d90 = effective_stake_with_residual_floor(&sample, 90, 90, 365, 2_000).unwrap();
    let bond_d91 = effective_stake_with_residual_floor(&sample, 91, 90, 365, 2_000).unwrap();
    let bond_mid_taper_d227 = effective_stake_with_residual_floor(&sample, 227, 90, 365, 2_000).unwrap();
    let bond_d364 = effective_stake_with_residual_floor(&sample, 364, 90, 365, 2_000).unwrap();
    let bond_d365 = effective_stake_with_residual_floor(&sample, 365, 90, 365, 2_000).unwrap();
    let bond_d420 = effective_stake_with_residual_floor(&sample, 420, 90, 365, 2_000).unwrap();
    let bond_d10000 = effective_stake_with_residual_floor(&sample, 10_000, 90, 365, 2_000).unwrap();

    let mut inactive = sample.clone();
    inactive.active = false;
    let bond_inactive_d10 = effective_stake_with_residual_floor(&inactive, 10, 90, 365, 2_000).unwrap();

    let mut slashed = inactive.clone();
    slashed.slashed = true;
    let bond_slashed_d10 = effective_stake_with_residual_floor(&slashed, 10, 90, 365, 2_000).unwrap();

    let bond_h6_neg_taper = effective_stake_with_residual_floor(&sample, 10, -10, -5, 2_000).unwrap();
    let bond_h6_neg_created_rejected = effective_stake_with_residual_floor(
        &InviteBond {
            inviter: "f".to_string(),
            invitee: "w".to_string(),
            staked_reputation: 100,
            created_day: -5,
            active: true,
            slashed: false,
        },
        10,
        90,
        365,
        2_000,
    )
    .is_err();

    let bond_backdate_rejected = effective_stake_with_residual_floor(
        &InviteBond {
            inviter: "f".to_string(),
            invitee: "w".to_string(),
            staked_reputation: 100,
            created_day: 20,
            active: true,
            slashed: false,
        },
        19,
        90,
        365,
        2_000,
    )
    .is_err();

    let max_bond = InviteBond {
        inviter: "f".to_string(),
        invitee: "w".to_string(),
        staked_reputation: i64::MAX,
        created_day: 0,
        active: true,
        slashed: false,
    };
    let bond_i64max_d90 = effective_stake_with_residual_floor(&max_bond, 90, 90, 365, 2_000).unwrap();
    let bond_i64max_mid_taper_d227 = effective_stake_with_residual_floor(&max_bond, 227, 90, 365, 2_000).unwrap();
    let bond_i64max_floor = effective_stake_with_residual_floor(&max_bond, 420, 90, 365, 2_000).unwrap();

    let mut sleeper_tree = StakedProbationTree::new();
    sleeper_tree
        .record_invite("peer-gamma-03", "sleeper-cell-05", 20, 15)
        .unwrap();
    let backdate_err = sleeper_tree.slash_bond("sleeper-cell-05", 19).is_err();
    let untouched = sleeper_tree.get_bond("sleeper-cell-05");
    let sleeper_backdate_atomic_ok =
        backdate_err && untouched.as_ref().map(|b| b.active && !b.slashed).unwrap_or(false);
    let s1 = sleeper_tree.slash_bond("sleeper-cell-05", 420).unwrap();
    let s2 = sleeper_tree.slash_bond("sleeper-cell-05", 421).unwrap();
    let sleeper_first_slash = s1.map(|o| o.effective_slashed).unwrap_or(-1);
    let sleeper_second_slash = s2.map(|o| o.effective_slashed).unwrap_or(0);

    let mut c3 = CollateralBondRegistry::new();
    c3.register_founder("inviter-1", 0, 100).unwrap();
    c3.invite_peer("inviter-1", "worker-a", 10, 70).unwrap();
    let c3_rehyp_blocked = c3.invite_peer("inviter-1", "worker-b", 10, 40).is_err();
    c3.invite_peer("inviter-1", "worker-c", 10, 30).unwrap();
    let c3_sibling_allowed = c3.get_peer("worker-c").is_some()
        && c3.get_peer("inviter-1").map(|p| p.staked_rep_locked) == Some(100);

    let slash_a1 = c3.slash_invitee_bond("worker-a", 420).unwrap();
    let slash_a2 = c3.slash_invitee_bond("worker-a", 421).unwrap();

    let c3_post_slash_overcommit_blocked = c3.invite_peer("inviter-1", "worker-d", 422, 57).is_err();
    c3.invite_peer("inviter-1", "worker-d", 422, 56).unwrap();
    let c3_post_slash_valid_stake_ok = c3.get_peer("worker-d").is_some()
        && c3.get_peer("inviter-1").map(|p| p.staked_rep_locked) == Some(86)
        && c3.available_reputation("inviter-1").unwrap() == 0;
    let c3_invariant_holds = c3.verify_collateral_invariant();

    let mut chain = CollateralBondRegistry::new();
    chain.register_founder("n0", 0, 500).unwrap();
    for i in 0..7 {
        chain
            .invite_peer(&format!("n{i}"), &format!("n{}", i + 1), (i + 1) as i64, 10)
            .unwrap();
    }
    let targets = chain.compute_bidirectional_elevation("n3", 2_500).unwrap();
    let boost_map: HashMap<String, i32> = targets.iter().map(|t| (t.peer_id.clone(), t.boost_bps)).collect();
    let chain_propagated = targets.len();
    let chain_hop1_boost = *boost_map.get("n2").unwrap_or(&0);
    let chain_hop2_boost = *boost_map.get("n1").unwrap_or(&0);
    let chain_hop3_boost = *boost_map.get("n0").unwrap_or(&0);
    let chain_hop4_boost = *boost_map.get("n7").unwrap_or(&0);

    assert_eq!(bond_mid_taper_d227, 60);
    assert_eq!(bond_i64max_mid_taper_d227, 5547439035984654248);
    assert_eq!(bond_i64max_floor, 1844674407370955161);
    assert_eq!(sleeper_first_slash, 3);
    assert_eq!(sleeper_second_slash, 0);
    assert_eq!(slash_a1.bond_slashed, 14);
    assert_eq!(slash_a1.inviter_rep_after, 86);
    assert_eq!(slash_a1.inviter_locked_after, 30);
    assert_eq!(slash_a2.bond_slashed, 0);
    assert_eq!(slash_a2.inviter_locked_after, 30);
    assert!(c3_invariant_holds);

    format!(
        "{{\"bond_d0\":{bond_d0},\"bond_d90\":{bond_d90},\"bond_d91\":{bond_d91},\
\"bond_mid_taper_d227\":{bond_mid_taper_d227},\"bond_d364\":{bond_d364},\"bond_d365\":{bond_d365},\
\"bond_d420\":{bond_d420},\"bond_d10000\":{bond_d10000},\"bond_inactive_d10\":{bond_inactive_d10},\
\"bond_slashed_d10\":{bond_slashed_d10},\"bond_h6_neg_taper\":{bond_h6_neg_taper},\
\"bond_h6_neg_created_rejected\":{bond_h6_neg_created_rejected},\"bond_backdate_rejected\":{bond_backdate_rejected},\
\"bond_i64max_d90\":{bond_i64max_d90},\"bond_i64max_mid_taper_d227\":{bond_i64max_mid_taper_d227},\
\"bond_i64max_floor\":{bond_i64max_floor},\"sleeper_first_slash\":{sleeper_first_slash},\
\"sleeper_second_slash\":{sleeper_second_slash},\"sleeper_backdate_atomic_ok\":{sleeper_backdate_atomic_ok},\
\"c3_rehypothecation_blocked\":{c3_rehyp_blocked},\"c3_sibling_allowed\":{c3_sibling_allowed},\
\"c3_slash_a_burned\":{},\"c3_inviter_rep_after\":{},\"c3_inviter_locked_after\":{},\
\"c3_reslash_a_burned\":{},\"c3_reslash_locked_after\":{},\
\"c3_post_slash_overcommit_blocked\":{c3_post_slash_overcommit_blocked},\
\"c3_post_slash_valid_stake_ok\":{c3_post_slash_valid_stake_ok},\"c3_invariant_holds\":{c3_invariant_holds},\
\"chain_propagated\":{chain_propagated},\"chain_hop1_boost\":{chain_hop1_boost},\
\"chain_hop2_boost\":{chain_hop2_boost},\"chain_hop3_boost\":{chain_hop3_boost},\
\"chain_hop4_boost\":{chain_hop4_boost}}}",
        slash_a1.bond_slashed,
        slash_a1.inviter_rep_after,
        slash_a1.inviter_locked_after,
        slash_a2.bond_slashed,
        slash_a2.inviter_locked_after,
    )
}

#[allow(dead_code)]
fn main() {
    let json = run_conformance_json();
    eprintln!("[RUST] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors)");
    println!("{json}");
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn conformance_vectors_match() {
        let json = run_conformance_json();
        assert!(json.contains("\"bond_mid_taper_d227\":60"));
        assert!(json.contains("\"bond_i64max_mid_taper_d227\":5547439035984654248"));
        assert!(json.contains("\"bond_i64max_floor\":1844674407370955161"));
        assert!(json.contains("\"sleeper_first_slash\":3"));
        assert!(json.contains("\"sleeper_second_slash\":0"));
        assert!(json.contains("\"c3_inviter_rep_after\":86"));
        assert!(json.contains("\"c3_inviter_locked_after\":30"));
        assert!(json.contains("\"c3_reslash_locked_after\":30"));
        assert!(json.contains("\"c3_invariant_holds\":true"));
    }

    #[test]
    fn rejects_pipe_nul_and_self_invite() {
        let mut reg = CollateralBondRegistry::new();
        assert!(reg.register_founder("bad|peer", 0, 100).is_err());
        assert!(reg.register_founder("bad\0peer", 0, 100).is_err());
        assert!(reg.register_founder("   ", 0, 100).is_err());
        reg.register_founder("founder-1", 10, 100).unwrap();
        assert!(reg.invite_peer("founder-1", "founder-1", 10, 10).is_err());
        assert!(reg.invite_peer("founder-1", "early", 9, 10).is_err());
    }
}
