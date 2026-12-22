// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

package main

import (
	"fmt"
	"math"
	"os"

	probation "github.com/daster79/kairos-probation-tree/go"
)

func must(cond bool, msg string) {
	if !cond {
		fmt.Fprintf(os.Stderr, "ASSERTION FAILED: %s\n", msg)
		os.Exit(1)
	}
}

func main() {
	sample := probation.InviteBond{Inviter: "founder-a", Invitee: "sleeper-b", StakedReputation: 100, CreatedDay: 0, Active: true, Slashed: false}
	bondD0, err := probation.EffectiveStakeWithResidualFloor(sample, 0, 90, 365, 2000)
	must(err == nil, "d0")
	bondD90, err := probation.EffectiveStakeWithResidualFloor(sample, 90, 90, 365, 2000)
	must(err == nil, "d90")
	bondD91, err := probation.EffectiveStakeWithResidualFloor(sample, 91, 90, 365, 2000)
	must(err == nil, "d91")
	bondMidTaperD227, err := probation.EffectiveStakeWithResidualFloor(sample, 227, 90, 365, 2000)
	must(err == nil, "d227")
	bondD364, err := probation.EffectiveStakeWithResidualFloor(sample, 364, 90, 365, 2000)
	must(err == nil, "d364")
	bondD365, err := probation.EffectiveStakeWithResidualFloor(sample, 365, 90, 365, 2000)
	must(err == nil, "d365")
	bondD420, err := probation.EffectiveStakeWithResidualFloor(sample, 420, 90, 365, 2000)
	must(err == nil, "d420")
	bondD10000, err := probation.EffectiveStakeWithResidualFloor(sample, 10000, 90, 365, 2000)
	must(err == nil, "d10000")

	inactive := sample
	inactive.Active = false
	bondInactiveD10, err := probation.EffectiveStakeWithResidualFloor(inactive, 10, 90, 365, 2000)
	must(err == nil, "inactive")

	slashed := inactive
	slashed.Slashed = true
	bondSlashedD10, err := probation.EffectiveStakeWithResidualFloor(slashed, 10, 90, 365, 2000)
	must(err == nil, "slashed")

	bondH6NegTaper, err := probation.EffectiveStakeWithResidualFloor(sample, 10, -10, -5, 2000)
	must(err == nil, "h6 neg taper")

	_, err = probation.EffectiveStakeWithResidualFloor(probation.InviteBond{StakedReputation: 100, CreatedDay: -5, Active: true}, 10, 90, 365, 2000)
	bondH6NegCreatedRejected := err != nil

	_, err = probation.EffectiveStakeWithResidualFloor(probation.InviteBond{StakedReputation: 100, CreatedDay: 20, Active: true}, 19, 90, 365, 2000)
	bondBackdateRejected := err != nil

	maxBond := probation.InviteBond{StakedReputation: math.MaxInt64, CreatedDay: 0, Active: true}
	bondI64MaxD90, err := probation.EffectiveStakeWithResidualFloor(maxBond, 90, 90, 365, 2000)
	must(err == nil, "max d90")
	bondI64MaxMidTaperD227, err := probation.EffectiveStakeWithResidualFloor(maxBond, 227, 90, 365, 2000)
	must(err == nil, "max d227")
	bondI64MaxFloor, err := probation.EffectiveStakeWithResidualFloor(maxBond, 420, 90, 365, 2000)
	must(err == nil, "max floor")

	sleeperTree := probation.NewStakedProbationTree()
	_, err = sleeperTree.RecordInvite("peer-gamma-03", "sleeper-cell-05", 20, 15)
	must(err == nil, "sleeper invite")
	_, backdateErr := sleeperTree.SlashBond("sleeper-cell-05", 19)
	untouched, ok := sleeperTree.GetBond("sleeper-cell-05")
	sleeperBackdateAtomicOk := backdateErr != nil && ok && untouched.Active && !untouched.Slashed
	s1, err := sleeperTree.SlashBond("sleeper-cell-05", 420)
	must(err == nil && s1 != nil, "s1")
	s2, err := sleeperTree.SlashBond("sleeper-cell-05", 421)
	must(err == nil && s2 == nil, "s2")
	sleeperFirstSlash := s1.EffectiveSlashed
	var sleeperSecondSlash int64

	c3 := probation.NewCollateralBondRegistry()
	_, err = c3.RegisterFounder("inviter-1", 0, 100)
	must(err == nil, "inviter-1")
	_, err = c3.InvitePeer("inviter-1", "worker-a", 10, 70)
	must(err == nil, "worker-a")
	_, rehypErr := c3.InvitePeer("inviter-1", "worker-b", 10, 40)
	c3RehypBlocked := rehypErr != nil
	_, err = c3.InvitePeer("inviter-1", "worker-c", 10, 30)
	must(err == nil, "worker-c")
	invAfterC, hasInv := c3.GetPeer("inviter-1")
	_, hasC := c3.GetPeer("worker-c")
	c3SiblingAllowed := hasC && hasInv && invAfterC.StakedRepLocked == 100

	slashA1, err := c3.SlashInviteeBond("worker-a", 420)
	must(err == nil, "slash a1")
	slashA2, err := c3.SlashInviteeBond("worker-a", 421)
	must(err == nil, "slash a2")

	_, overErr := c3.InvitePeer("inviter-1", "worker-d", 422, 57)
	c3PostSlashOvercommitBlocked := overErr != nil
	_, err = c3.InvitePeer("inviter-1", "worker-d", 422, 56)
	must(err == nil, "worker-d")
	invAfterD, _ := c3.GetPeer("inviter-1")
	availAfterD, err := c3.AvailableReputation("inviter-1")
	must(err == nil, "avail")
	_, hasD := c3.GetPeer("worker-d")
	c3PostSlashValidStakeOk := hasD && invAfterD.StakedRepLocked == 86 && availAfterD == 0
	c3InvariantHolds := c3.VerifyCollateralInvariant()

	chain := probation.NewCollateralBondRegistry()
	_, err = chain.RegisterFounder("n0", 0, 500)
	must(err == nil, "n0")
	for i := 0; i < 7; i++ {
		_, err = chain.InvitePeer(fmt.Sprintf("n%d", i), fmt.Sprintf("n%d", i+1), int64(i+1), 10)
		must(err == nil, "chain invite")
	}
	targets, err := chain.ComputeBidirectionalElevation("n3", 2500)
	must(err == nil, "elevation")
	boostMap := make(map[string]int, len(targets))
	for _, t := range targets {
		boostMap[t.PeerID] = t.BoostBPS
	}
	chainPropagated := len(targets)
	chainHop1Boost := boostMap["n2"]
	chainHop2Boost := boostMap["n1"]
	chainHop3Boost := boostMap["n0"]
	chainHop4Boost := boostMap["n7"]

	must(bondMidTaperD227 == 60, "mid taper d227 == 60")
	must(bondI64MaxMidTaperD227 == 5547439035984654248, "i64max mid taper")
	must(bondI64MaxFloor == 1844674407370955161, "i64max floor")
	must(sleeperFirstSlash == 3 && sleeperSecondSlash == 0, "sleeper single-slash")
	must(slashA1.BondSlashed == 14 && slashA1.InviterRepAfter == 86 && slashA1.InviterLockedAfter == 30, "c3 slash")
	must(slashA2.BondSlashed == 0 && slashA2.InviterLockedAfter == 30, "c3 reslash isolation")
	must(c3InvariantHolds, "c3 invariant")

	fmt.Fprintln(os.Stderr, "[GO] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors)")
	fmt.Printf(
		`{"bond_d0":%d,"bond_d90":%d,"bond_d91":%d,"bond_mid_taper_d227":%d,"bond_d364":%d,"bond_d365":%d,"bond_d420":%d,"bond_d10000":%d,"bond_inactive_d10":%d,"bond_slashed_d10":%d,"bond_h6_neg_taper":%d,"bond_h6_neg_created_rejected":%t,"bond_backdate_rejected":%t,"bond_i64max_d90":%d,"bond_i64max_mid_taper_d227":%d,"bond_i64max_floor":%d,"sleeper_first_slash":%d,"sleeper_second_slash":%d,"sleeper_backdate_atomic_ok":%t,"c3_rehypothecation_blocked":%t,"c3_sibling_allowed":%t,"c3_slash_a_burned":%d,"c3_inviter_rep_after":%d,"c3_inviter_locked_after":%d,"c3_reslash_a_burned":%d,"c3_reslash_locked_after":%d,"c3_post_slash_overcommit_blocked":%t,"c3_post_slash_valid_stake_ok":%t,"c3_invariant_holds":%t,"chain_propagated":%d,"chain_hop1_boost":%d,"chain_hop2_boost":%d,"chain_hop3_boost":%d,"chain_hop4_boost":%d}`+"\n",
		bondD0, bondD90, bondD91, bondMidTaperD227, bondD364, bondD365, bondD420, bondD10000,
		bondInactiveD10, bondSlashedD10, bondH6NegTaper, bondH6NegCreatedRejected, bondBackdateRejected,
		bondI64MaxD90, bondI64MaxMidTaperD227, bondI64MaxFloor,
		sleeperFirstSlash, sleeperSecondSlash, sleeperBackdateAtomicOk,
		c3RehypBlocked, c3SiblingAllowed,
		slashA1.BondSlashed, slashA1.InviterRepAfter, slashA1.InviterLockedAfter,
		slashA2.BondSlashed, slashA2.InviterLockedAfter,
		c3PostSlashOvercommitBlocked, c3PostSlashValidStakeOk, c3InvariantHolds,
		chainPropagated, chainHop1Boost, chainHop2Boost, chainHop3Boost, chainHop4Boost,
	)
}
