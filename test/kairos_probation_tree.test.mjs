// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

import assert from "node:assert/strict";
import test from "node:test";
import {
  BPS_DENOMINATOR,
  CollateralBondRegistry,
  DEFAULT_FULL_BOND_DAYS,
  DEFAULT_RESIDUAL_BOND_BPS,
  DEFAULT_TAPER_END_DAYS,
  StakedProbationTree,
  effectiveStakeWithResidualFloor,
  effectiveStakeWithResidualFloorBigInt,
} from "../src/index.mjs";

const I64_MAX = 9223372036854775807n;

test("taper schedule and permanent 20% residual floor past Day 365", () => {
  assert.equal(BPS_DENOMINATOR, 10_000);
  assert.equal(DEFAULT_RESIDUAL_BOND_BPS, 2_000);
  assert.equal(DEFAULT_FULL_BOND_DAYS, 90);
  assert.equal(DEFAULT_TAPER_END_DAYS, 365);

  const bond = { stakedReputation: 100, createdDay: 0, active: true, slashed: false };
  assert.equal(effectiveStakeWithResidualFloor(bond, 0), 100);
  assert.equal(effectiveStakeWithResidualFloor(bond, 90), 100);
  assert.equal(effectiveStakeWithResidualFloor(bond, 91), 99);
  assert.equal(effectiveStakeWithResidualFloor(bond, 227), 60);
  assert.equal(effectiveStakeWithResidualFloor(bond, 364), 20);
  assert.equal(effectiveStakeWithResidualFloor(bond, 365), 20);
  assert.equal(effectiveStakeWithResidualFloor(bond, 420), 20);
  assert.equal(effectiveStakeWithResidualFloor(bond, 10_000), 20);

  // Inactive unslashed bond drops immediately to permanent floor; slashed bond returns 0.
  assert.equal(
    effectiveStakeWithResidualFloor({ ...bond, active: false }, 10),
    20,
  );
  assert.equal(
    effectiveStakeWithResidualFloor({ ...bond, active: false, slashed: true }, 10),
    0,
  );
  assert.equal(
    effectiveStakeWithResidualFloor({ ...bond, stakedReputation: 0 }, 10),
    0,
  );
});

test("overflow-free BigInt arithmetic up to INT64_MAX (full, mid-taper, floor)", () => {
  assert.equal(
    effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 90n, true, false, 90n, 365n, 2_000),
    I64_MAX,
  );
  assert.equal(
    effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 227n, true, false, 90n, 365n, 2_000),
    5547439035984654248n,
  );
  assert.equal(
    effectiveStakeWithResidualFloorBigInt(I64_MAX, 0n, 420n, true, false, 90n, 365n, 2_000),
    1844674407370955161n,
  );
});

test("chronological backdate rejection and Round-4 H6 negative parameter hardening", () => {
  const bond = { stakedReputation: 100, createdDay: 20, active: true, slashed: false };
  assert.throws(() => effectiveStakeWithResidualFloor(bond, 19), RangeError);
  assert.throws(
    () => effectiveStakeWithResidualFloorBigInt(100n, -5n, 10n, true, false, 90n, 365n, 2_000),
    RangeError,
  );
  assert.throws(
    () => effectiveStakeWithResidualFloorBigInt(100n, 0n, -1n, true, false, 90n, 365n, 2_000),
    RangeError,
  );

  // Negative taper bounds clamp fullDays -> 0 and return permanent residual floor.
  assert.equal(
    effectiveStakeWithResidualFloor({ stakedReputation: 100, createdDay: 0, active: true, slashed: false }, 10, -10, -5, 2_000),
    20,
  );
});

test("sleeper cell Day-420 slash, single-slash idempotence, and atomic backdate rejection", () => {
  const tree = new StakedProbationTree();
  tree.recordInvite("peer-gamma-03", "sleeper-cell-05", 20, 15);

  // Backdated slash at Day 19 < createdDay 20 must reject atomically without mutating bond.
  assert.throws(() => tree.slashBond("sleeper-cell-05", 19), RangeError);
  const untouched = tree.getBond("sleeper-cell-05");
  assert.equal(untouched?.active, true);
  assert.equal(untouched?.slashed, false);

  // Day 420: elapsed 400 >= 365 -> 20% floor of 15 = 3.
  const first = tree.slashBond("sleeper-cell-05", 420);
  assert.equal(first?.inviter, "peer-gamma-03");
  assert.equal(first?.effectiveSlashed, 3);
  assert.equal(first?.originalStake, 15);

  // Second slash at Day 421 must be an idempotent no-op (undefined).
  const second = tree.slashBond("sleeper-cell-05", 421);
  assert.equal(second, undefined);
  assert.equal(tree.effectiveBondStake("sleeper-cell-05", 421), 0);
});

test("C3 anti-rehypothecation collateral locking and sibling lock isolation", () => {
  const reg = new CollateralBondRegistry();
  reg.registerFounder("inviter-1", 0, 100);
  assert.equal(reg.availableReputation("inviter-1"), 100);

  // Stake 70 on worker-a -> available = 30, locked = 70.
  reg.invitePeer("inviter-1", "worker-a", 10, 70);
  assert.equal(reg.getPeer("inviter-1")?.stakedRepLocked, 70);
  assert.equal(reg.availableReputation("inviter-1"), 30);

  // Attempt to rehypothecate 40 on worker-b -> rejected.
  assert.throws(() => reg.invitePeer("inviter-1", "worker-b", 10, 40));
  assert.equal(reg.getPeer("worker-b"), undefined);
  assert.equal(reg.getPeer("inviter-1")?.stakedRepLocked, 70);

  // Stake remaining 30 on worker-c -> allowed, locked = 100, available = 0.
  reg.invitePeer("inviter-1", "worker-c", 10, 30);
  assert.equal(reg.getPeer("inviter-1")?.stakedRepLocked, 100);
  assert.equal(reg.availableReputation("inviter-1"), 0);

  // Atomic backdate rejection on worker-a at Day 9 leaves everything intact.
  assert.throws(() => reg.slashInviteeBond("worker-a", 9), RangeError);
  assert.equal(reg.getPeer("inviter-1")?.reputation, 100);
  assert.equal(reg.getPeer("inviter-1")?.stakedRepLocked, 100);

  // Slash worker-a at Day 420 -> 14 burned, rep = 86, locked = 30 (worker-c preserved!).
  const s1 = reg.slashInviteeBond("worker-a", 420);
  assert.equal(s1.bondSlashed, 14);
  assert.equal(s1.originalStakeReleased, 70);
  assert.equal(s1.alreadySlashed, false);
  assert.equal(s1.inviterReputationAfter, 86);
  assert.equal(s1.inviterLockedAfter, 30);
  assert.equal(s1.inviterAvailableAfter, 56);

  // Second slash of worker-a at Day 421 -> 0 burned, locked STILL 30!
  const s2 = reg.slashInviteeBond("worker-a", 421);
  assert.equal(s2.bondSlashed, 0);
  assert.equal(s2.originalStakeReleased, 0);
  assert.equal(s2.alreadySlashed, true);
  assert.equal(s2.inviterReputationAfter, 86);
  assert.equal(s2.inviterLockedAfter, 30);

  // Post-slash overcommit (57 > available 56) rejected; exact available (56) succeeds.
  assert.throws(() => reg.invitePeer("inviter-1", "worker-d", 422, 57));
  reg.invitePeer("inviter-1", "worker-d", 422, 56);
  assert.equal(reg.getPeer("inviter-1")?.stakedRepLocked, 86);
  assert.equal(reg.availableReputation("inviter-1"), 0);
  assert.equal(reg.verifyCollateralInvariant(), true);
});

test("bidirectional 3-hop collusion audit elevation on 7-edge chain", () => {
  const reg = new CollateralBondRegistry();
  reg.registerFounder("n0", 0, 500);
  for (let i = 0; i < 7; i += 1) {
    reg.invitePeer(`n${i}`, `n${i + 1}`, i + 1, 10);
  }
  const targets = reg.computeBidirectionalElevation("n3", 2_500);
  assert.equal(targets.length, 6);
  const byPeer = new Map(targets.map((t) => [t.peerId, t]));
  assert.equal(byPeer.get("n2")?.boostBps, 1250);
  assert.equal(byPeer.get("n4")?.boostBps, 1250);
  assert.equal(byPeer.get("n1")?.boostBps, 625);
  assert.equal(byPeer.get("n5")?.boostBps, 625);
  assert.equal(byPeer.get("n0")?.boostBps, 312);
  assert.equal(byPeer.get("n6")?.boostBps, 312);
  assert.equal(byPeer.get("n7"), undefined);
});

test("identifier sanitization rejects pipe delimiter, NUL, empty, and self-invites", () => {
  const reg = new CollateralBondRegistry();
  assert.throws(() => reg.registerFounder("bad|id", 0, 100));
  assert.throws(() => reg.registerFounder("bad\0id", 0, 100));
  assert.throws(() => reg.registerFounder("   ", 0, 100));
  reg.registerFounder("founder-1", 10, 100);
  assert.throws(() => reg.invitePeer("founder-1", "founder-1", 10, 10));
  assert.throws(() => reg.invitePeer("founder-1", "early-child", 9, 10), RangeError);
});
