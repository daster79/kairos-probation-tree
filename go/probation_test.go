// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

package probation

import (
	"errors"
	"math"
	"math/big"
	"testing"
)

func TestTaperAndResidualFloor(t *testing.T) {
	bond := InviteBond{
		Inviter:          "founder-a",
		Invitee:          "sleeper-b",
		StakedReputation: 100,
		CreatedDay:       0,
		Active:           true,
		Slashed:          false,
	}
	cases := []struct {
		day  int64
		want int64
	}{
		{0, 100},
		{90, 100},
		{91, 99},
		{227, 60},
		{364, 20},
		{365, 20},
		{420, 20},
		{10000, 20},
	}
	for _, tc := range cases {
		got, err := EffectiveStakeWithResidualFloor(bond, tc.day, 90, 365, 2000)
		if err != nil {
			t.Fatalf("day %d unexpected err: %v", tc.day, err)
		}
		if got != tc.want {
			t.Fatalf("day %d: got %d, want %d", tc.day, got, tc.want)
		}
	}
}

func TestInt64MaxOverflowFreeAndBigIntParity(t *testing.T) {
	maxBond := InviteBond{Inviter: "f", Invitee: "w", StakedReputation: math.MaxInt64, CreatedDay: 0, Active: true}
	d90, err := EffectiveStakeWithResidualFloor(maxBond, 90, 90, 365, 2000)
	if err != nil || d90 != math.MaxInt64 {
		t.Fatalf("i64max d90: got %d err=%v", d90, err)
	}
	mid, err := EffectiveStakeWithResidualFloor(maxBond, 227, 90, 365, 2000)
	if err != nil || mid != 5547439035984654248 {
		t.Fatalf("i64max d227: got %d err=%v", mid, err)
	}
	flr, err := EffectiveStakeWithResidualFloor(maxBond, 420, 90, 365, 2000)
	if err != nil || flr != 1844674407370955161 {
		t.Fatalf("i64max floor: got %d err=%v", flr, err)
	}

	bigMid, err := EffectiveStakeWithResidualFloorBigInt(
		big.NewInt(math.MaxInt64), big.NewInt(0), big.NewInt(227),
		true, false, big.NewInt(90), big.NewInt(365), 2000,
	)
	if err != nil || bigMid.Int64() != mid {
		t.Fatalf("bigint parity failed: got %v want %d err=%v", bigMid, mid, err)
	}
}

func TestC3AntiRehypothecationAndSiblingIsolation(t *testing.T) {
	reg := NewCollateralBondRegistry()
	if _, err := reg.RegisterFounder("inviter-1", 0, 100); err != nil {
		t.Fatal(err)
	}
	if _, err := reg.InvitePeer("inviter-1", "worker-a", 10, 70); err != nil {
		t.Fatal(err)
	}
	if _, err := reg.InvitePeer("inviter-1", "worker-b", 10, 40); !errors.Is(err, ErrInsufficientStake) {
		t.Fatalf("expected ErrInsufficientStake, got %v", err)
	}
	if _, err := reg.InvitePeer("inviter-1", "worker-c", 10, 30); err != nil {
		t.Fatal(err)
	}
	if _, err := reg.SlashInviteeBond("worker-a", 9); !errors.Is(err, ErrBackdate) {
		t.Fatalf("expected ErrBackdate, got %v", err)
	}
	s1, err := reg.SlashInviteeBond("worker-a", 420)
	if err != nil {
		t.Fatal(err)
	}
	if s1.BondSlashed != 14 || s1.InviterRepAfter != 86 || s1.InviterLockedAfter != 30 {
		t.Fatalf("unexpected slash 1: %+v", s1)
	}
	s2, err := reg.SlashInviteeBond("worker-a", 421)
	if err != nil {
		t.Fatal(err)
	}
	if s2.BondSlashed != 0 || s2.InviterLockedAfter != 30 || !s2.AlreadySlashed {
		t.Fatalf("unexpected slash 2: %+v", s2)
	}
	if _, err := reg.InvitePeer("inviter-1", "worker-d", 422, 57); !errors.Is(err, ErrInsufficientStake) {
		t.Fatalf("expected post-slash overcommit rejection, got %v", err)
	}
	if _, err := reg.InvitePeer("inviter-1", "worker-d", 422, 56); err != nil {
		t.Fatal(err)
	}
	if !reg.VerifyCollateralInvariant() {
		t.Fatal("collateral conservation invariant failed")
	}
}
