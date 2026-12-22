/**
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 *
 * kairos-probation-tree v1.0.0 — Zero-Dependency ESM JavaScript / TypeScript Reference Implementation.
 *
 * Implements the Sleeper-Cell-Resistant Staked Probation Bond Tree:
 *   - Permanent 20% (2,000 bps) residual bond floor past Day 365
 *   - Anti-rehypothecation collateral locking (available = reputation - stakedRepLocked)
 *   - Single-slash bond idempotence with sibling lock isolation
 *   - Atomic chronological backdate rejection (currentDay >= createdDay >= 0)
 *   - Overflow-free BigInt / 128-bit linear taper arithmetic up to INT64_MAX
 *   - Bidirectional depth-decaying collusion elevation (3 hops: 50% / 25% / 12.5%)
 *
 * Bit-for-bit compatible with Java 21, ISO C11, C++20, Go, Rust, and Python 3.
 */

export const BPS_DENOMINATOR = 10_000;
export const DEFAULT_RESIDUAL_BOND_BPS = 2_000;
export const DEFAULT_FULL_BOND_DAYS = 90;
export const DEFAULT_TAPER_END_DAYS = 365;
export const DEFAULT_MAX_FLAG_DEPTH = 3;
export const DEFAULT_INVITEE_INITIAL_REP = 20;
export const MAX_PEER_ID_LEN = 128;

const TEXT_ENCODER = new TextEncoder();

function requireBigInt(value, label) {
  if (typeof value !== "bigint") {
    throw new TypeError(`kairos-probation-tree: ${label} must be a bigint (got ${typeof value})`);
  }
  return value;
}

function requireSafeInt(value, label) {
  if (!Number.isSafeInteger(value)) {
    throw new RangeError(`kairos-probation-tree: ${label} must be a safe integer (got ${value})`);
  }
  return value;
}

function requireNonNegInt(value, label) {
  requireSafeInt(value, label);
  if (value < 0) {
    throw new RangeError(`kairos-probation-tree: ${label} must be non-negative (got ${value})`);
  }
  return value;
}

function requirePositiveInt(value, label) {
  requireSafeInt(value, label);
  if (value <= 0) {
    throw new RangeError(`kairos-probation-tree: ${label} must be positive (got ${value})`);
  }
  return value;
}

function requirePositiveBps(value, label) {
  requirePositiveInt(value, label);
  if (value > BPS_DENOMINATOR) {
    throw new RangeError(`kairos-probation-tree: ${label} must be <= ${BPS_DENOMINATOR} (got ${value})`);
  }
  return value;
}

function isAsciiWhitespace(code) {
  return (
    code === 0x20 ||
    code === 0x09 ||
    code === 0x0a ||
    code === 0x0d ||
    code === 0x0c ||
    code === 0x0b
  );
}

function trimAsciiWhitespace(value) {
  let start = 0;
  let end = value.length;
  while (start < end && isAsciiWhitespace(value.charCodeAt(start))) {
    start += 1;
  }
  while (end > start && isAsciiWhitespace(value.charCodeAt(end - 1))) {
    end -= 1;
  }
  return start === 0 && end === value.length ? value : value.slice(start, end);
}

function requireCleanId(value, label, maxLen = MAX_PEER_ID_LEN) {
  if (typeof value !== "string") {
    throw new TypeError(`kairos-probation-tree: ${label} must be a string`);
  }
  if (value.includes("|") || value.includes("\0")) {
    throw new Error(`kairos-probation-tree: ${label} must not contain '|' delimiter or NUL`);
  }
  const trimmed = trimAsciiWhitespace(value);
  if (!trimmed) {
    throw new Error(`kairos-probation-tree: empty ${label}`);
  }
  if (TEXT_ENCODER.encode(trimmed).length > maxLen) {
    throw new RangeError(`kairos-probation-tree: ${label} exceeds ${maxLen} UTF-8 bytes`);
  }
  return trimmed;
}

function tryCleanId(value) {
  if (typeof value !== "string" || value.includes("|") || value.includes("\0")) {
    return undefined;
  }
  const trimmed = trimAsciiWhitespace(value);
  if (!trimmed || TEXT_ENCODER.encode(trimmed).length > MAX_PEER_ID_LEN) {
    return undefined;
  }
  return trimmed;
}

function clampBps(bps) {
  if (typeof bps !== "number" || !Number.isFinite(bps)) {
    return 0;
  }
  const n = Math.trunc(bps);
  if (n < 0) return 0;
  if (n > BPS_DENOMINATOR) return BPS_DENOMINATOR;
  return n;
}

function satAddSafeInt(a, b) {
  if (b > 0 && a > Number.MAX_SAFE_INTEGER - b) {
    return Number.MAX_SAFE_INTEGER;
  }
  return Math.min(Number.MAX_SAFE_INTEGER, a + b);
}

/**
 * Computes the remaining slashable stake for an invite bond using exact arbitrary-precision
 * BigInt arithmetic (overflow-free across and beyond INT64_MAX), preserving a permanent
 * residual floor (default 20% / 2,000 bps) past taperEndDays.
 *
 * Chronological safety: strictly rejects createdDay < 0, currentDay < 0, or currentDay < createdDay.
 */
export function effectiveStakeWithResidualFloorBigInt(
  stakedReputation,
  createdDay,
  currentDay,
  active,
  slashed,
  fullBondDays = BigInt(DEFAULT_FULL_BOND_DAYS),
  taperEndDays = BigInt(DEFAULT_TAPER_END_DAYS),
  residualBondBps = DEFAULT_RESIDUAL_BOND_BPS,
) {
  requireBigInt(stakedReputation, "stakedReputation");
  requireBigInt(createdDay, "createdDay");
  requireBigInt(currentDay, "currentDay");
  requireBigInt(fullBondDays, "fullBondDays");
  requireBigInt(taperEndDays, "taperEndDays");

  if (createdDay < 0n) {
    throw new RangeError(`kairos-probation-tree: bond.createdDay must be non-negative (got ${createdDay})`);
  }
  if (currentDay < 0n) {
    throw new RangeError(`kairos-probation-tree: currentDay must be non-negative (got ${currentDay})`);
  }
  if (currentDay < createdDay) {
    throw new RangeError(
      `kairos-probation-tree: currentDay (${currentDay}) cannot precede bond.createdDay (${createdDay})`,
    );
  }
  if (slashed || stakedReputation <= 0n) {
    return 0n;
  }
  const bps = BigInt(clampBps(residualBondBps));
  const floor = (stakedReputation * bps) / BigInt(BPS_DENOMINATOR);
  if (!active) {
    return floor;
  }
  const elapsed = currentDay - createdDay;
  const fullDays = fullBondDays < 0n ? 0n : fullBondDays;
  if (elapsed <= fullDays) {
    return stakedReputation;
  }
  if (taperEndDays <= 0n || taperEndDays <= fullDays || elapsed >= taperEndDays) {
    return floor;
  }
  const span = taperEndDays - fullDays;
  const rem = taperEndDays - elapsed;
  const tapered = floor + ((stakedReputation - floor) * rem) / span;
  return tapered < floor ? floor : tapered;
}

/**
 * Safe-integer Number convenience wrapper over {@link effectiveStakeWithResidualFloorBigInt}.
 */
export function effectiveStakeWithResidualFloor(
  bond,
  currentDay,
  fullBondDays = DEFAULT_FULL_BOND_DAYS,
  taperEndDays = DEFAULT_TAPER_END_DAYS,
  residualBondBps = DEFAULT_RESIDUAL_BOND_BPS,
) {
  if (bond === null || typeof bond !== "object") {
    throw new TypeError("kairos-probation-tree: bond must be an object");
  }
  requireSafeInt(bond.stakedReputation, "bond.stakedReputation");
  requireNonNegInt(bond.createdDay, "bond.createdDay");
  requireNonNegInt(currentDay, "currentDay");
  requireSafeInt(fullBondDays, "fullBondDays");
  requireSafeInt(taperEndDays, "taperEndDays");
  return Number(
    effectiveStakeWithResidualFloorBigInt(
      BigInt(bond.stakedReputation),
      BigInt(bond.createdDay),
      BigInt(currentDay),
      Boolean(bond.active),
      Boolean(bond.slashed),
      BigInt(fullBondDays),
      BigInt(taperEndDays),
      residualBondBps,
    ),
  );
}

/**
 * Sleeper-cell-resistant invite bond tree tracking parent-child lineage, permanent residual
 * floor slashing, single-slash idempotence, atomic backdate rejection, and bidirectional
 * depth-decaying collusion elevation.
 */
export class StakedProbationTree {
  #parents = new Map();
  #children = new Map();
  #bonds = new Map();

  constructor(options) {
    const opts = options ?? {};
    this.fullBondDays = requirePositiveInt(opts.fullBondDays ?? DEFAULT_FULL_BOND_DAYS, "fullBondDays");
    this.taperEndDays = requirePositiveInt(opts.taperEndDays ?? DEFAULT_TAPER_END_DAYS, "taperEndDays");
    if (this.taperEndDays < this.fullBondDays) {
      throw new RangeError("kairos-probation-tree: taperEndDays must be >= fullBondDays");
    }
    this.residualBondBps = requirePositiveBps(
      opts.residualBondBps ?? DEFAULT_RESIDUAL_BOND_BPS,
      "residualBondBps",
    );
    this.maxFlagDepth = requirePositiveInt(opts.maxFlagDepth ?? DEFAULT_MAX_FLAG_DEPTH, "maxFlagDepth");
  }

  recordInvite(inviterId, inviteeId, day, stakedReputation) {
    const inviter = requireCleanId(inviterId, "inviterId");
    const invitee = requireCleanId(inviteeId, "inviteeId");
    if (inviter === invitee) {
      throw new Error("kairos-probation-tree: peer cannot invite itself");
    }
    if (this.#bonds.has(invitee)) {
      throw new Error(`kairos-probation-tree: invite bond already exists for "${invitee}"`);
    }
    requireNonNegInt(day, "day");
    requirePositiveInt(stakedReputation, "stakedReputation");

    this.#parents.set(invitee, inviter);
    const kids = this.#children.get(inviter);
    if (kids) {
      kids.push(invitee);
    } else {
      this.#children.set(inviter, [invitee]);
    }

    const bond = {
      inviter,
      invitee,
      stakedReputation,
      createdDay: day,
      active: true,
      slashed: false,
    };
    this.#bonds.set(invitee, bond);
    return { ...bond };
  }

  getBond(inviteeId) {
    const id = tryCleanId(inviteeId);
    if (!id) return undefined;
    const bond = this.#bonds.get(id);
    return bond ? { ...bond } : undefined;
  }

  getInviter(peerId) {
    const id = tryCleanId(peerId);
    if (!id) return undefined;
    return this.#parents.get(id);
  }

  getChildren(peerId) {
    const id = tryCleanId(peerId);
    if (!id) return [];
    return [...(this.#children.get(id) ?? [])];
  }

  bondCount() {
    return this.#bonds.size;
  }

  effectiveBondStake(inviteeId, currentDay) {
    const id = requireCleanId(inviteeId, "inviteeId");
    requireNonNegInt(currentDay, "currentDay");
    const bond = this.#bonds.get(id);
    if (!bond) return 0;
    return effectiveStakeWithResidualFloor(
      bond,
      currentDay,
      this.fullBondDays,
      this.taperEndDays,
      this.residualBondBps,
    );
  }

  /**
   * Consumes an unslashed bond at most once (single-slash idempotence).
   * Atomically rejects chronological backdates (currentDay < bond.createdDay) without
   * mutating the bond. Repeated calls after the first slash return undefined.
   */
  slashBond(inviteeId, currentDay) {
    requireNonNegInt(currentDay, "currentDay");
    const id = tryCleanId(inviteeId);
    if (!id) return undefined;
    const bond = this.#bonds.get(id);
    if (!bond || bond.slashed) {
      return undefined;
    }
    const effectiveSlashed = effectiveStakeWithResidualFloor(
      bond,
      currentDay,
      this.fullBondDays,
      this.taperEndDays,
      this.residualBondBps,
    );
    bond.slashed = true;
    bond.active = false;
    return {
      inviter: bond.inviter,
      invitee: bond.invitee,
      effectiveSlashed,
      originalStake: bond.stakedReputation,
    };
  }

  /**
   * Bidirectional BFS across parent and child links up to maxFlagDepth hops,
   * halving the boost at each hop: floor(initialBoostBps / 2^depth) (50% / 25% / 12.5%).
   */
  computeBidirectionalElevation(originId, initialBoostBps) {
    const origin = requireCleanId(originId, "originId");
    const targets = [];
    const visited = new Set([origin]);
    const queue = [{ id: origin, depth: 0 }];
    let head = 0;

    while (head < queue.length) {
      const cur = queue[head++];
      if (cur.depth >= this.maxFlagDepth) {
        continue;
      }
      const nextDepth = cur.depth + 1;
      const boostBps =
        typeof initialBoostBps !== "number" ||
        !Number.isFinite(initialBoostBps) ||
        initialBoostBps <= 0 ||
        nextDepth >= 31
          ? 0
          : Math.floor(Math.trunc(initialBoostBps) / 2 ** nextDepth);
      if (boostBps <= 0) {
        continue;
      }

      const neighbors = [];
      const parent = this.#parents.get(cur.id);
      if (parent) {
        neighbors.push(parent);
      }
      const kids = this.#children.get(cur.id);
      if (kids) {
        for (const k of kids) {
          neighbors.push(k);
        }
      }

      for (const nb of neighbors) {
        if (visited.has(nb)) {
          continue;
        }
        visited.add(nb);
        targets.push({ peerId: nb, depth: nextDepth, boostBps });
        queue.push({ id: nb, depth: nextDepth });
      }
    }
    return targets;
  }
}

/**
 * Collateralized Probation Bond Registry enforcing:
 *   - Anti-rehypothecation collateral locking: available = reputation - stakedRepLocked
 *   - Sibling lock isolation: slashing one invitee unlocks ONLY that invitee's original stake
 *   - Single-slash idempotence: repeated slashes never double-burn or double-unlock
 *   - Atomic chronological monotonicity: invite day >= inviter.joinedDay, slash day >= createdDay
 *   - Collateral conservation invariant: sum(unslashed outgoing stakes) === stakedRepLocked
 */
export class CollateralBondRegistry {
  #tree;
  #peers = new Map();

  constructor(options) {
    const opts = options ?? {};
    this.fullBondDays = requirePositiveInt(opts.fullBondDays ?? DEFAULT_FULL_BOND_DAYS, "fullBondDays");
    this.taperEndDays = requirePositiveInt(opts.taperEndDays ?? DEFAULT_TAPER_END_DAYS, "taperEndDays");
    if (this.taperEndDays < this.fullBondDays) {
      throw new RangeError("kairos-probation-tree: taperEndDays must be >= fullBondDays");
    }
    this.residualBondBps = requirePositiveBps(
      opts.residualBondBps ?? DEFAULT_RESIDUAL_BOND_BPS,
      "residualBondBps",
    );
    this.maxFlagDepth = requirePositiveInt(opts.maxFlagDepth ?? DEFAULT_MAX_FLAG_DEPTH, "maxFlagDepth");
    this.defaultInviteeReputation = requireNonNegInt(
      opts.defaultInviteeReputation ?? DEFAULT_INVITEE_INITIAL_REP,
      "defaultInviteeReputation",
    );
    this.#tree = new StakedProbationTree({
      fullBondDays: this.fullBondDays,
      taperEndDays: this.taperEndDays,
      residualBondBps: this.residualBondBps,
      maxFlagDepth: this.maxFlagDepth,
    });
  }

  registerFounder(peerId, day, initialReputation) {
    const id = requireCleanId(peerId, "peerId");
    requireNonNegInt(day, "day");
    requireNonNegInt(initialReputation, "initialReputation");
    if (this.#peers.has(id)) {
      throw new Error(`kairos-probation-tree: duplicate peer "${id}"`);
    }
    const peer = {
      peerId: id,
      invitedBy: null,
      joinedDay: day,
      reputation: initialReputation,
      reputationDebt: 0,
      stakedRepLocked: 0,
      activeOutgoingBonds: 0,
    };
    this.#peers.set(id, peer);
    return this.#snapshotPeer(peer);
  }

  invitePeer(
    inviterId,
    inviteeId,
    day,
    stakeReputation,
    inviteeInitialReputation = this.defaultInviteeReputation,
  ) {
    const invKey = requireCleanId(inviterId, "inviterId");
    const id = requireCleanId(inviteeId, "inviteeId");
    if (invKey === id) {
      throw new Error("kairos-probation-tree: peer cannot invite itself");
    }
    requireNonNegInt(day, "day");
    requirePositiveInt(stakeReputation, "stakeReputation");
    requireNonNegInt(inviteeInitialReputation, "inviteeInitialReputation");

    const inviter = this.#peers.get(invKey);
    if (!inviter) {
      throw new Error(`kairos-probation-tree: unknown inviter "${invKey}"`);
    }
    if (day < inviter.joinedDay) {
      throw new RangeError(
        `kairos-probation-tree: day (${day}) cannot precede inviter.joinedDay (${inviter.joinedDay})`,
      );
    }
    if (this.#peers.has(id)) {
      throw new Error(`kairos-probation-tree: duplicate peer "${id}"`);
    }

    const available = inviter.reputation - inviter.stakedRepLocked;
    if (inviter.reputationDebt > 0 || stakeReputation > available) {
      throw new Error(
        `kairos-probation-tree: inviter "${invKey}" lacks available unencumbered reputation ` +
          `(available=${available}, requested=${stakeReputation}, debt=${inviter.reputationDebt})`,
      );
    }
    if (inviter.stakedRepLocked > Number.MAX_SAFE_INTEGER - stakeReputation) {
      throw new RangeError("kairos-probation-tree: stakedRepLocked overflow");
    }

    this.#tree.recordInvite(inviter.peerId, id, day, stakeReputation);
    inviter.stakedRepLocked += stakeReputation;
    inviter.activeOutgoingBonds += 1;

    const invitee = {
      peerId: id,
      invitedBy: inviter.peerId,
      joinedDay: day,
      reputation: inviteeInitialReputation,
      reputationDebt: 0,
      stakedRepLocked: 0,
      activeOutgoingBonds: 0,
    };
    this.#peers.set(id, invitee);
    return this.#snapshotPeer(invitee);
  }

  /**
   * Slashes an invitee's invitation bond at currentDay.
   *
   * Security guarantees:
   *  - Atomic chronological pre-check rejects currentDay < peer.joinedDay or bond.createdDay
   *    before mutating any bond or collateral lock.
   *  - Single-slash idempotence: a second slash burns 0 and releases 0 locked collateral.
   *  - Sibling lock isolation: only this bond's originalStake is released from inviter.stakedRepLocked;
   *    locks backing other unslashed invitees remain intact.
   */
  slashInviteeBond(inviteeId, currentDay) {
    const id = requireCleanId(inviteeId, "inviteeId");
    requireNonNegInt(currentDay, "currentDay");
    const peer = this.#peers.get(id);
    if (!peer) {
      throw new Error(`kairos-probation-tree: unknown peer "${id}"`);
    }
    const existingBond = this.#tree.getBond(id);
    if (existingBond && currentDay < existingBond.createdDay) {
      throw new RangeError(
        `kairos-probation-tree: currentDay (${currentDay}) cannot precede bond.createdDay (${existingBond.createdDay})`,
      );
    }
    if (currentDay < peer.joinedDay) {
      throw new RangeError(
        `kairos-probation-tree: currentDay (${currentDay}) cannot precede peer.joinedDay (${peer.joinedDay})`,
      );
    }

    const outcome = this.#tree.slashBond(id, currentDay);
    if (!outcome) {
      const inv = peer.invitedBy ? this.#peers.get(peer.invitedBy) : undefined;
      return {
        inviteeId: id,
        inviterId: peer.invitedBy,
        bondSlashed: 0,
        originalStakeReleased: 0,
        alreadySlashed: Boolean(existingBond?.slashed),
        inviterReputationAfter: inv ? inv.reputation : 0,
        inviterDebtAfter: inv ? inv.reputationDebt : 0,
        inviterLockedAfter: inv ? inv.stakedRepLocked : 0,
        inviterAvailableAfter: inv ? this.#availableFor(inv) : 0,
      };
    }

    const inv = this.#peers.get(outcome.inviter);
    if (inv) {
      inv.stakedRepLocked = Math.max(0, inv.stakedRepLocked - outcome.originalStake);
      inv.activeOutgoingBonds = Math.max(0, inv.activeOutgoingBonds - 1);
      if (outcome.effectiveSlashed > 0) {
        if (inv.reputation >= outcome.effectiveSlashed) {
          inv.reputation -= outcome.effectiveSlashed;
        } else {
          const debtAdded = outcome.effectiveSlashed - inv.reputation;
          inv.reputation = 0;
          inv.reputationDebt = satAddSafeInt(inv.reputationDebt, debtAdded);
        }
      }
    }

    return {
      inviteeId: id,
      inviterId: outcome.inviter,
      bondSlashed: outcome.effectiveSlashed,
      originalStakeReleased: outcome.originalStake,
      alreadySlashed: false,
      inviterReputationAfter: inv ? inv.reputation : 0,
      inviterDebtAfter: inv ? inv.reputationDebt : 0,
      inviterLockedAfter: inv ? inv.stakedRepLocked : 0,
      inviterAvailableAfter: inv ? this.#availableFor(inv) : 0,
    };
  }

  creditReputation(peerId, amount) {
    const id = requireCleanId(peerId, "peerId");
    requirePositiveInt(amount, "amount");
    const peer = this.#peers.get(id);
    if (!peer) {
      throw new Error(`kairos-probation-tree: unknown peer "${id}"`);
    }
    let gain = amount;
    if (peer.reputationDebt > 0) {
      if (gain >= peer.reputationDebt) {
        gain -= peer.reputationDebt;
        peer.reputationDebt = 0;
      } else {
        peer.reputationDebt -= gain;
        gain = 0;
      }
    }
    peer.reputation = satAddSafeInt(peer.reputation, gain);
    return this.#snapshotPeer(peer);
  }

  getPeer(peerId) {
    const id = tryCleanId(peerId);
    if (!id) return undefined;
    const peer = this.#peers.get(id);
    return peer ? this.#snapshotPeer(peer) : undefined;
  }

  getBond(inviteeId) {
    return this.#tree.getBond(inviteeId);
  }

  getChildren(peerId) {
    return this.#tree.getChildren(peerId);
  }

  availableReputation(peerId) {
    const id = requireCleanId(peerId, "peerId");
    const peer = this.#peers.get(id);
    if (!peer) {
      throw new Error(`kairos-probation-tree: unknown peer "${id}"`);
    }
    return this.#availableFor(peer);
  }

  effectiveBondStake(inviteeId, currentDay) {
    return this.#tree.effectiveBondStake(inviteeId, currentDay);
  }

  computeBidirectionalElevation(originId, initialBoostBps) {
    return this.#tree.computeBidirectionalElevation(originId, initialBoostBps);
  }

  peerCount() {
    return this.#peers.size;
  }

  bondCount() {
    return this.#tree.bondCount();
  }

  /**
   * Verifies the global collateral conservation and solvency invariants:
   *   1. For every peer u: sum(unslashed outgoing bond stakes of u) === u.stakedRepLocked
   *   2. For every peer u: 0 <= u.stakedRepLocked <= u.reputation (when u.reputationDebt === 0)
   */
  verifyCollateralInvariant() {
    for (const peer of this.#peers.values()) {
      if (peer.reputation < 0 || peer.reputationDebt < 0 || peer.stakedRepLocked < 0) {
        return false;
      }
      let sumUnslashed = 0;
      let countUnslashed = 0;
      for (const childId of this.#tree.getChildren(peer.peerId)) {
        const bond = this.#tree.getBond(childId);
        if (bond && !bond.slashed) {
          sumUnslashed += bond.stakedReputation;
          countUnslashed += 1;
        }
      }
      if (sumUnslashed !== peer.stakedRepLocked) {
        return false;
      }
      if (countUnslashed !== peer.activeOutgoingBonds) {
        return false;
      }
      if (peer.reputationDebt === 0 && peer.stakedRepLocked > peer.reputation) {
        return false;
      }
    }
    return true;
  }

  #availableFor(peer) {
    if (peer.reputationDebt > 0) {
      return 0;
    }
    return Math.max(0, peer.reputation - peer.stakedRepLocked);
  }

  #snapshotPeer(peer) {
    return {
      peerId: peer.peerId,
      invitedBy: peer.invitedBy,
      joinedDay: peer.joinedDay,
      reputation: peer.reputation,
      reputationDebt: peer.reputationDebt,
      stakedRepLocked: peer.stakedRepLocked,
      availableReputation: this.#availableFor(peer),
      activeOutgoingBonds: peer.activeOutgoingBonds,
    };
  }
}
