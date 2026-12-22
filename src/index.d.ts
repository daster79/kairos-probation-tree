// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

export declare const BPS_DENOMINATOR: 10000;
export declare const DEFAULT_RESIDUAL_BOND_BPS: 2000;
export declare const DEFAULT_FULL_BOND_DAYS: 90;
export declare const DEFAULT_TAPER_END_DAYS: 365;
export declare const DEFAULT_MAX_FLAG_DEPTH: 3;
export declare const DEFAULT_INVITEE_INITIAL_REP: 20;
export declare const MAX_PEER_ID_LEN: 128;

export interface InviteBondLike {
  readonly stakedReputation: number;
  readonly createdDay: number;
  readonly active: boolean;
  readonly slashed: boolean;
}

export interface InviteBondSnapshot extends InviteBondLike {
  readonly inviter: string;
  readonly invitee: string;
}

export interface BondSlashOutcome {
  readonly inviter: string;
  readonly invitee: string;
  readonly effectiveSlashed: number;
  readonly originalStake: number;
}

export interface TreeElevationTarget {
  readonly peerId: string;
  readonly depth: number;
  readonly boostBps: number;
}

export interface ProbationTreeOptions {
  readonly fullBondDays?: number;
  readonly taperEndDays?: number;
  readonly residualBondBps?: number;
  readonly maxFlagDepth?: number;
}

export interface CollateralRegistryOptions extends ProbationTreeOptions {
  readonly defaultInviteeReputation?: number;
}

export interface PeerCollateralSnapshot {
  readonly peerId: string;
  readonly invitedBy: string | null;
  readonly joinedDay: number;
  readonly reputation: number;
  readonly reputationDebt: number;
  readonly stakedRepLocked: number;
  readonly availableReputation: number;
  readonly activeOutgoingBonds: number;
}

export interface CollateralSlashResult {
  readonly inviteeId: string;
  readonly inviterId: string | null;
  readonly bondSlashed: number;
  readonly originalStakeReleased: number;
  readonly alreadySlashed: boolean;
  readonly inviterReputationAfter: number;
  readonly inviterDebtAfter: number;
  readonly inviterLockedAfter: number;
  readonly inviterAvailableAfter: number;
}

export declare function effectiveStakeWithResidualFloorBigInt(
  stakedReputation: bigint,
  createdDay: bigint,
  currentDay: bigint,
  active: boolean,
  slashed: boolean,
  fullBondDays?: bigint,
  taperEndDays?: bigint,
  residualBondBps?: number,
): bigint;

export declare function effectiveStakeWithResidualFloor(
  bond: InviteBondLike,
  currentDay: number,
  fullBondDays?: number,
  taperEndDays?: number,
  residualBondBps?: number,
): number;

export declare class StakedProbationTree {
  readonly fullBondDays: number;
  readonly taperEndDays: number;
  readonly residualBondBps: number;
  readonly maxFlagDepth: number;

  constructor(options?: ProbationTreeOptions);

  recordInvite(
    inviterId: string,
    inviteeId: string,
    day: number,
    stakedReputation: number,
  ): InviteBondSnapshot;

  getBond(inviteeId: string): InviteBondSnapshot | undefined;
  getInviter(peerId: string): string | undefined;
  getChildren(peerId: string): string[];
  bondCount(): number;
  effectiveBondStake(inviteeId: string, currentDay: number): number;
  slashBond(inviteeId: string, currentDay: number): BondSlashOutcome | undefined;
  computeBidirectionalElevation(
    originId: string,
    initialBoostBps: number,
  ): TreeElevationTarget[];
}

export declare class CollateralBondRegistry {
  readonly fullBondDays: number;
  readonly taperEndDays: number;
  readonly residualBondBps: number;
  readonly maxFlagDepth: number;
  readonly defaultInviteeReputation: number;

  constructor(options?: CollateralRegistryOptions);

  registerFounder(
    peerId: string,
    day: number,
    initialReputation: number,
  ): PeerCollateralSnapshot;

  invitePeer(
    inviterId: string,
    inviteeId: string,
    day: number,
    stakeReputation: number,
    inviteeInitialReputation?: number,
  ): PeerCollateralSnapshot;

  slashInviteeBond(inviteeId: string, currentDay: number): CollateralSlashResult;
  creditReputation(peerId: string, amount: number): PeerCollateralSnapshot;
  getPeer(peerId: string): PeerCollateralSnapshot | undefined;
  getBond(inviteeId: string): InviteBondSnapshot | undefined;
  getChildren(peerId: string): string[];
  availableReputation(peerId: string): number;
  effectiveBondStake(inviteeId: string, currentDay: number): number;
  computeBidirectionalElevation(
    originId: string,
    initialBoostBps: number,
  ): TreeElevationTarget[];
  peerCount(): number;
  bondCount(): number;
  verifyCollateralInvariant(): boolean;
}
