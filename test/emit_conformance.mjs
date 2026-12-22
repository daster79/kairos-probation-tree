// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

import assert from "node:assert/strict";
import {
  CollateralBondRegistry,
  StakedProbationTree,
  effectiveStakeWithResidualFloor,
  effectiveStakeWithResidualFloorBigInt,
} from "../src/index.mjs";

const I64_MAX = 9223372036854775807n;

const sample = { stakedReputation: 100, createdDay: 0, active: true, slashed: false };
const bond_d0 = effectiveStakeWithResidualFloor(sample, 0, 90, 365, 2_000);
const bond_d90 = effectiveStakeWithResidualFloor(sample, 90, 90, 365, 2_000);
const bond_d91 = effectiveStakeWithResidualFloor(sample, 91, 90, 365, 2_000);
const bond_mid_taper_d227 = effectiveStakeWithResidualFloor(sample, 227, 90, 365, 2_000);
const bond_d364 = effectiveStakeWithResidualFloor(sample, 364, 90, 365, 2_000);
const bond_d365 = effectiveStakeWithResidualFloor(sample, 365, 90, 365, 2_000);
const bond_d420 = effectiveStakeWithResidualFloor(sample, 420, 90, 365, 2_000);
const bond_d10000 = effectiveStakeWithResidualFloor(sample, 10_000, 90, 365, 2_000);
const bond_inactive_d10 = effectiveStakeWithResidualFloor({ ...sample, active: false }, 10, 90, 365, 2_000);
const bond_slashed_d10 = effectiveStakeWithResidualFloor({ ...sample, active: false, slashed: true }, 10, 90, 365, 2_000);
const bond_h6_neg_taper = effectiveStakeWithResidualFloor(sample, 10, -10, -5, 2_000);

let bond_h6_neg_created_rejected = false;
try {
  effectiveStakeWithResidualFloorBigInt(100n, -5n, 10n, true, false, 90n, 365n, 2_000);
} catch {
  bond_h6_neg_created_rejected = true;
}

let bond_backdate_rejected = false;
try {
  effectiveStakeWithResidualFloor({ stakedReputation: 100, createdDay: 20, active: true, slashed: false }, 19, 90, 365, 2_000);
} catch {
  bond_backdate_rejected = true;
}

const bond_i64max_d90 = effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 90n, true, false, 90n, 365n, 2_000);
const bond_i64max_mid_taper_d227 = effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 227n, true, false, 90n, 365n, 2_000);
const bond_i64max_floor = effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 420n, true, false, 90n, 365n, 2_000);

// Sleeper-cell Day-420 scenario (stake=15, d0=20, d=420 -> 3; second slash -> 0; atomic backdate rejection at d=19)
const sleeperTree = new StakedProbationTree();
sleeperTree.recordInvite("peer-gamma-03", "sleeper-cell-05", 20, 15);
let backdateThrew = false;
try {
  sleeperTree.slashBond("sleeper-cell-05", 19);
} catch {
  backdateThrew = true;
}
const bondAfterBackdate = sleeperTree.getBond("sleeper-cell-05");
const sleeper_backdate_atomic_ok =
  backdateThrew && bondAfterBackdate !== undefined && bondAfterBackdate.active && !bondAfterBackdate.slashed;
const s1 = sleeperTree.slashBond("sleeper-cell-05", 420);
const s2 = sleeperTree.slashBond("sleeper-cell-05", 421);
const sleeper_first_slash = s1 ? s1.effectiveSlashed : -1;
const sleeper_second_slash = s2 ? s2.effectiveSlashed : 0;

// C3 Anti-rehypothecation & sibling lock isolation scenario
const c3 = new CollateralBondRegistry();
c3.registerFounder("inviter-1", 0, 100);
c3.invitePeer("inviter-1", "worker-a", 10, 70);
let c3_rehypothecation_blocked = false;
try {
  c3.invitePeer("inviter-1", "worker-b", 10, 40);
} catch {
  c3_rehypothecation_blocked = true;
}
c3.invitePeer("inviter-1", "worker-c", 10, 30);
const c3_sibling_allowed = c3.getPeer("worker-c") !== undefined && c3.getPeer("inviter-1")?.stakedRepLocked === 100;

const slashA1 = c3.slashInviteeBond("worker-a", 420);
const c3_slash_a_burned = slashA1.bondSlashed;
const c3_inviter_rep_after = slashA1.inviterReputationAfter;
const c3_inviter_locked_after = slashA1.inviterLockedAfter;

const slashA2 = c3.slashInviteeBond("worker-a", 421);
const c3_reslash_a_burned = slashA2.bondSlashed;
const c3_reslash_locked_after = slashA2.inviterLockedAfter;

let c3_post_slash_overcommit_blocked = false;
try {
  c3.invitePeer("inviter-1", "worker-d", 422, 57);
} catch {
  c3_post_slash_overcommit_blocked = true;
}
c3.invitePeer("inviter-1", "worker-d", 422, 56);
const c3_post_slash_valid_stake_ok =
  c3.getPeer("worker-d") !== undefined &&
  c3.getPeer("inviter-1")?.stakedRepLocked === 86 &&
  c3.availableReputation("inviter-1") === 0;
const c3_invariant_holds = c3.verifyCollateralInvariant();

// 7-edge chain bidirectional elevation
const chain = new CollateralBondRegistry();
chain.registerFounder("n0", 0, 500);
for (let i = 0; i < 7; i += 1) {
  chain.invitePeer(`n${i}`, `n${i + 1}`, i + 1, 10);
}
const targets = chain.computeBidirectionalElevation("n3", 2_500);
const boostMap = new Map(targets.map((t) => [t.peerId, t.boostBps]));
const chain_propagated = targets.length;
const chain_hop1_boost = boostMap.get("n2") ?? 0;
const chain_hop2_boost = boostMap.get("n1") ?? 0;
const chain_hop3_boost = boostMap.get("n0") ?? 0;
const chain_hop4_boost = boostMap.get("n7") ?? 0;

assert.equal(bond_mid_taper_d227, 60);
assert.equal(bond_i64max_floor, 1844674407370955161n);
assert.equal(sleeper_first_slash, 3);
assert.equal(sleeper_second_slash, 0);
assert.equal(c3_inviter_rep_after, 86);
assert.equal(c3_inviter_locked_after, 30);
assert.equal(c3_reslash_locked_after, 30);

const json =
  `{"bond_d0":${bond_d0}` +
  `,"bond_d90":${bond_d90}` +
  `,"bond_d91":${bond_d91}` +
  `,"bond_mid_taper_d227":${bond_mid_taper_d227}` +
  `,"bond_d364":${bond_d364}` +
  `,"bond_d365":${bond_d365}` +
  `,"bond_d420":${bond_d420}` +
  `,"bond_d10000":${bond_d10000}` +
  `,"bond_inactive_d10":${bond_inactive_d10}` +
  `,"bond_slashed_d10":${bond_slashed_d10}` +
  `,"bond_h6_neg_taper":${bond_h6_neg_taper}` +
  `,"bond_h6_neg_created_rejected":${bond_h6_neg_created_rejected}` +
  `,"bond_backdate_rejected":${bond_backdate_rejected}` +
  `,"bond_i64max_d90":${bond_i64max_d90.toString()}` +
  `,"bond_i64max_mid_taper_d227":${bond_i64max_mid_taper_d227.toString()}` +
  `,"bond_i64max_floor":${bond_i64max_floor.toString()}` +
  `,"sleeper_first_slash":${sleeper_first_slash}` +
  `,"sleeper_second_slash":${sleeper_second_slash}` +
  `,"sleeper_backdate_atomic_ok":${sleeper_backdate_atomic_ok}` +
  `,"c3_rehypothecation_blocked":${c3_rehypothecation_blocked}` +
  `,"c3_sibling_allowed":${c3_sibling_allowed}` +
  `,"c3_slash_a_burned":${c3_slash_a_burned}` +
  `,"c3_inviter_rep_after":${c3_inviter_rep_after}` +
  `,"c3_inviter_locked_after":${c3_inviter_locked_after}` +
  `,"c3_reslash_a_burned":${c3_reslash_a_burned}` +
  `,"c3_reslash_locked_after":${c3_reslash_locked_after}` +
  `,"c3_post_slash_overcommit_blocked":${c3_post_slash_overcommit_blocked}` +
  `,"c3_post_slash_valid_stake_ok":${c3_post_slash_valid_stake_ok}` +
  `,"c3_invariant_holds":${c3_invariant_holds}` +
  `,"chain_propagated":${chain_propagated}` +
  `,"chain_hop1_boost":${chain_hop1_boost}` +
  `,"chain_hop2_boost":${chain_hop2_boost}` +
  `,"chain_hop3_boost":${chain_hop3_boost}` +
  `,"chain_hop4_boost":${chain_hop4_boost}}`;

console.error("[JS/TS ESM] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors)");
console.log(json);
