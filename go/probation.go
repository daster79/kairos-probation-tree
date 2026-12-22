// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kairos Rails Contributors

// Package probation implements the Kairos Sleeper-Cell-Resistant Staked Probation Bond Tree (v1.0.0)
// with zero external dependencies.
package probation

import (
	"errors"
	"fmt"
	"math"
	"math/big"
	"math/bits"
	"strings"
)

const (
	BPSDenominator         = 10_000
	DefaultResidualBondBPS = 2_000
	DefaultFullBondDays    = 90
	DefaultTaperEndDays    = 365
	DefaultMaxFlagDepth    = 3
	DefaultInviteeRep      = 20
	MaxPeerIDLen           = 128
)

var (
	ErrBackdate           = errors.New("kairos-probation-tree: chronological backdate rejected")
	ErrNegativeDay        = errors.New("kairos-probation-tree: day must be non-negative")
	ErrInvalidID          = errors.New("kairos-probation-tree: invalid peer identifier")
	ErrDuplicatePeer      = errors.New("kairos-probation-tree: duplicate peer")
	ErrUnknownPeer        = errors.New("kairos-probation-tree: unknown peer")
	ErrSelfInvite         = errors.New("kairos-probation-tree: peer cannot invite itself")
	ErrInsufficientStake  = errors.New("kairos-probation-tree: insufficient unencumbered reputation to stake")
	ErrInvalidParameter   = errors.New("kairos-probation-tree: invalid parameter")
	ErrArithmeticOverflow = errors.New("kairos-probation-tree: arithmetic overflow")
)

// InviteBond represents a staked parent-to-child invitation bond.
type InviteBond struct {
	Inviter          string
	Invitee          string
	StakedReputation int64
	CreatedDay       int64
	Active           bool
	Slashed          bool
}

// BondSlashOutcome captures the single-use result of slashing an unslashed invite bond.
type BondSlashOutcome struct {
	Inviter          string
	Invitee          string
	EffectiveSlashed int64
	OriginalStake    int64
}

// TreeElevationTarget represents one peer reached during bidirectional collusion audit elevation.
type TreeElevationTarget struct {
	PeerID   string
	Depth    int
	BoostBPS int
}

// PeerCollateral captures a peer's collateralized reputation accounting snapshot.
type PeerCollateral struct {
	PeerID              string
	InvitedBy           string
	JoinedDay           int64
	Reputation          int64
	ReputationDebt      int64
	StakedRepLocked     int64
	AvailableReputation int64
	ActiveOutgoingBonds int
}

// CollateralSlashResult summarizes a bond slash operation inside CollateralBondRegistry.
type CollateralSlashResult struct {
	InviteeID             string
	InviterID             string
	BondSlashed           int64
	OriginalStakeReleased int64
	AlreadySlashed        bool
	InviterRepAfter       int64
	InviterDebtAfter      int64
	InviterLockedAfter    int64
	InviterAvailableAfter int64
}

// MulDivBPS computes floor(x * bps / 10_000) without 64-bit overflow for x >= 0.
func MulDivBPS(x int64, bps int) int64 {
	if x <= 0 || bps <= 0 {
		return 0
	}
	if bps >= BPSDenominator {
		return x
	}
	b := int64(bps)
	d := int64(BPSDenominator)
	return (x/d)*b + ((x%d)*b)/d
}

func satAddInt64(a, b int64) int64 {
	if b > 0 && a > math.MaxInt64-b {
		return math.MaxInt64
	}
	return a + b
}

func isASCIIWhitespace(b byte) bool {
	return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\f' || b == '\v'
}

func trimASCIIWhitespace(s string) string {
	start := 0
	end := len(s)
	for start < end && isASCIIWhitespace(s[start]) {
		start++
	}
	for end > start && isASCIIWhitespace(s[end-1]) {
		end--
	}
	return s[start:end]
}

func requireCleanID(val string) (string, error) {
	if strings.ContainsRune(val, '|') || strings.ContainsRune(val, '\x00') {
		return "", ErrInvalidID
	}
	trimmed := trimASCIIWhitespace(val)
	if len(trimmed) == 0 || len(trimmed) > MaxPeerIDLen {
		return "", ErrInvalidID
	}
	return trimmed, nil
}

func clampBPS(bps int) int {
	if bps < 0 {
		return 0
	}
	if bps > BPSDenominator {
		return BPSDenominator
	}
	return bps
}

// EffectiveStakeWithResidualFloor computes remaining slashable stake across 0..math.MaxInt64
// using exact 128-bit hardware-assisted division (math/bits.Mul64 + math/bits.Div64).
func EffectiveStakeWithResidualFloor(
	bond InviteBond,
	currentDay int64,
	fullBondDays int64,
	taperEndDays int64,
	residualBondBPS int,
) (int64, error) {
	if bond.CreatedDay < 0 || currentDay < 0 {
		return 0, ErrNegativeDay
	}
	if currentDay < bond.CreatedDay {
		return 0, ErrBackdate
	}
	if bond.Slashed || bond.StakedReputation <= 0 {
		return 0, nil
	}
	bps := clampBPS(residualBondBPS)
	floorVal := MulDivBPS(bond.StakedReputation, bps)
	if !bond.Active {
		return floorVal, nil
	}
	elapsed := uint64(currentDay - bond.CreatedDay)
	var fullDays uint64
	if fullBondDays > 0 {
		fullDays = uint64(fullBondDays)
	}
	if elapsed <= fullDays {
		return bond.StakedReputation, nil
	}
	if taperEndDays <= 0 || uint64(taperEndDays) <= fullDays || elapsed >= uint64(taperEndDays) {
		return floorVal, nil
	}
	taperDays := uint64(taperEndDays)
	span := taperDays - fullDays
	rem := taperDays - elapsed
	diff := uint64(bond.StakedReputation - floorVal)
	hi, lo := bits.Mul64(diff, rem)
	q, _ := bits.Div64(hi, lo, span)
	tapered := floorVal + int64(q)
	if tapered < floorVal {
		return floorVal, nil
	}
	return tapered, nil
}

// EffectiveStakeWithResidualFloorBigInt computes remaining slashable stake with arbitrary precision.
func EffectiveStakeWithResidualFloorBigInt(
	stakedReputation *big.Int,
	createdDay *big.Int,
	currentDay *big.Int,
	active bool,
	slashed bool,
	fullBondDays *big.Int,
	taperEndDays *big.Int,
	residualBondBPS int,
) (*big.Int, error) {
	if stakedReputation == nil || createdDay == nil || currentDay == nil || fullBondDays == nil || taperEndDays == nil {
		return nil, ErrInvalidParameter
	}
	if createdDay.Sign() < 0 || currentDay.Sign() < 0 {
		return nil, ErrNegativeDay
	}
	if currentDay.Cmp(createdDay) < 0 {
		return nil, ErrBackdate
	}
	if slashed || stakedReputation.Sign() <= 0 {
		return big.NewInt(0), nil
	}
	bps := big.NewInt(int64(clampBPS(residualBondBPS)))
	denom := big.NewInt(BPSDenominator)
	floorVal := new(big.Int).Mul(stakedReputation, bps)
	floorVal.Quo(floorVal, denom)
	if !active {
		return floorVal, nil
	}
	elapsed := new(big.Int).Sub(currentDay, createdDay)
	fullDays := big.NewInt(0)
	if fullBondDays.Sign() > 0 {
		fullDays = new(big.Int).Set(fullBondDays)
	}
	if elapsed.Cmp(fullDays) <= 0 {
		return new(big.Int).Set(stakedReputation), nil
	}
	if taperEndDays.Sign() <= 0 || taperEndDays.Cmp(fullDays) <= 0 || elapsed.Cmp(taperEndDays) >= 0 {
		return floorVal, nil
	}
	span := new(big.Int).Sub(taperEndDays, fullDays)
	rem := new(big.Int).Sub(taperEndDays, elapsed)
	diff := new(big.Int).Sub(stakedReputation, floorVal)
	delta := new(big.Int).Mul(diff, rem)
	delta.Quo(delta, span)
	tapered := new(big.Int).Add(floorVal, delta)
	if tapered.Cmp(floorVal) < 0 {
		return floorVal, nil
	}
	return tapered, nil
}

// StakedProbationTree tracks parent-child invite bonds, residual-floor slashing, and 3-hop elevation.
type StakedProbationTree struct {
	FullBondDays    int64
	TaperEndDays    int64
	ResidualBondBPS int
	MaxFlagDepth    int

	parents  map[string]string
	children map[string][]string
	bonds    map[string]*InviteBond
}

// NewStakedProbationTree creates a StakedProbationTree with default Kairos parameters.
func NewStakedProbationTree() *StakedProbationTree {
	return &StakedProbationTree{
		FullBondDays:    DefaultFullBondDays,
		TaperEndDays:    DefaultTaperEndDays,
		ResidualBondBPS: DefaultResidualBondBPS,
		MaxFlagDepth:    DefaultMaxFlagDepth,
		parents:         make(map[string]string),
		children:        make(map[string][]string),
		bonds:           make(map[string]*InviteBond),
	}
}

// NewStakedProbationTreeWithConfig creates a StakedProbationTree with validated custom parameters.
func NewStakedProbationTreeWithConfig(fullBondDays, taperEndDays int64, residualBondBPS, maxFlagDepth int) (*StakedProbationTree, error) {
	if fullBondDays <= 0 || taperEndDays <= 0 || taperEndDays < fullBondDays {
		return nil, ErrInvalidParameter
	}
	if residualBondBPS <= 0 || residualBondBPS > BPSDenominator || maxFlagDepth <= 0 {
		return nil, ErrInvalidParameter
	}
	return &StakedProbationTree{
		FullBondDays:    fullBondDays,
		TaperEndDays:    taperEndDays,
		ResidualBondBPS: residualBondBPS,
		MaxFlagDepth:    maxFlagDepth,
		parents:         make(map[string]string),
		children:        make(map[string][]string),
		bonds:           make(map[string]*InviteBond),
	}, nil
}

// RecordInvite records a new active invite bond between inviter and invitee.
func (t *StakedProbationTree) RecordInvite(inviterID, inviteeID string, day, stakedRep int64) (InviteBond, error) {
	inviter, err := requireCleanID(inviterID)
	if err != nil {
		return InviteBond{}, err
	}
	invitee, err := requireCleanID(inviteeID)
	if err != nil {
		return InviteBond{}, err
	}
	if inviter == invitee {
		return InviteBond{}, ErrSelfInvite
	}
	if day < 0 {
		return InviteBond{}, ErrNegativeDay
	}
	if stakedRep <= 0 {
		return InviteBond{}, ErrInvalidParameter
	}
	if _, exists := t.bonds[invitee]; exists {
		return InviteBond{}, ErrDuplicatePeer
	}
	t.parents[invitee] = inviter
	t.children[inviter] = append(t.children[inviter], invitee)
	b := &InviteBond{
		Inviter:          inviter,
		Invitee:          invitee,
		StakedReputation: stakedRep,
		CreatedDay:       day,
		Active:           true,
		Slashed:          false,
	}
	t.bonds[invitee] = b
	return *b, nil
}

// GetBond returns a copy of the invitee's bond if present.
func (t *StakedProbationTree) GetBond(inviteeID string) (InviteBond, bool) {
	id, err := requireCleanID(inviteeID)
	if err != nil {
		return InviteBond{}, false
	}
	b, ok := t.bonds[id]
	if !ok {
		return InviteBond{}, false
	}
	return *b, true
}

// GetChildren returns a defensive copy of the peer's direct invitees.
func (t *StakedProbationTree) GetChildren(peerID string) []string {
	id, err := requireCleanID(peerID)
	if err != nil {
		return nil
	}
	kids := t.children[id]
	out := make([]string, len(kids))
	copy(out, kids)
	return out
}

// SlashBond consumes an unslashed bond at most once and atomically rejects chronological backdates.
func (t *StakedProbationTree) SlashBond(inviteeID string, currentDay int64) (*BondSlashOutcome, error) {
	if currentDay < 0 {
		return nil, ErrNegativeDay
	}
	id, err := requireCleanID(inviteeID)
	if err != nil {
		return nil, nil
	}
	b, ok := t.bonds[id]
	if !ok || b.Slashed {
		return nil, nil
	}
	eff, err := EffectiveStakeWithResidualFloor(*b, currentDay, t.FullBondDays, t.TaperEndDays, t.ResidualBondBPS)
	if err != nil {
		return nil, err
	}
	b.Slashed = true
	b.Active = false
	return &BondSlashOutcome{
		Inviter:          b.Inviter,
		Invitee:          b.Invitee,
		EffectiveSlashed: eff,
		OriginalStake:    b.StakedReputation,
	}, nil
}

// ComputeBidirectionalElevation runs a bidirectional BFS across parent and child links up to MaxFlagDepth.
func (t *StakedProbationTree) ComputeBidirectionalElevation(originID string, initialBoostBPS int) ([]TreeElevationTarget, error) {
	origin, err := requireCleanID(originID)
	if err != nil {
		return nil, err
	}
	type hop struct {
		id    string
		depth int
	}
	targets := make([]TreeElevationTarget, 0)
	visited := map[string]bool{origin: true}
	queue := []hop{{id: origin, depth: 0}}

	for head := 0; head < len(queue); head++ {
		cur := queue[head]
		if cur.depth >= t.MaxFlagDepth {
			continue
		}
		nextDepth := cur.depth + 1
		boost := 0
		if initialBoostBPS > 0 && nextDepth < 31 {
			boost = initialBoostBPS >> nextDepth
		}
		if boost <= 0 {
			continue
		}
		neighbors := make([]string, 0, 1+len(t.children[cur.id]))
		if p, ok := t.parents[cur.id]; ok {
			neighbors = append(neighbors, p)
		}
		neighbors = append(neighbors, t.children[cur.id]...)
		for _, nb := range neighbors {
			if visited[nb] {
				continue
			}
			visited[nb] = true
			targets = append(targets, TreeElevationTarget{PeerID: nb, Depth: nextDepth, BoostBPS: boost})
			queue = append(queue, hop{id: nb, depth: nextDepth})
		}
	}
	return targets, nil
}

// CollateralBondRegistry enforces anti-rehypothecation collateral locking and sibling lock isolation.
type CollateralBondRegistry struct {
	tree               *StakedProbationTree
	defaultInviteeRep  int64
	peers              map[string]*peerState
}

type peerState struct {
	peerID              string
	invitedBy           string
	joinedDay           int64
	reputation          int64
	reputationDebt      int64
	stakedRepLocked     int64
	activeOutgoingBonds int
}

func (p *peerState) available() int64 {
	if p.reputationDebt > 0 {
		return 0
	}
	avail := p.reputation - p.stakedRepLocked
	if avail < 0 {
		return 0
	}
	return avail
}

func (p *peerState) snapshot() PeerCollateral {
	return PeerCollateral{
		PeerID:              p.peerID,
		InvitedBy:           p.invitedBy,
		JoinedDay:           p.joinedDay,
		Reputation:          p.reputation,
		ReputationDebt:      p.reputationDebt,
		StakedRepLocked:     p.stakedRepLocked,
		AvailableReputation: p.available(),
		ActiveOutgoingBonds: p.activeOutgoingBonds,
	}
}

// NewCollateralBondRegistry creates a CollateralBondRegistry with default Kairos parameters.
func NewCollateralBondRegistry() *CollateralBondRegistry {
	return &CollateralBondRegistry{
		tree:              NewStakedProbationTree(),
		defaultInviteeRep: DefaultInviteeRep,
		peers:             make(map[string]*peerState),
	}
}

// RegisterFounder registers a genesis founder peer with initial unencumbered reputation.
func (r *CollateralBondRegistry) RegisterFounder(peerID string, day, initialRep int64) (PeerCollateral, error) {
	id, err := requireCleanID(peerID)
	if err != nil {
		return PeerCollateral{}, err
	}
	if day < 0 || initialRep < 0 {
		return PeerCollateral{}, ErrInvalidParameter
	}
	if _, exists := r.peers[id]; exists {
		return PeerCollateral{}, ErrDuplicatePeer
	}
	p := &peerState{
		peerID:     id,
		joinedDay:  day,
		reputation: initialRep,
	}
	r.peers[id] = p
	return p.snapshot(), nil
}

// InvitePeer locks stakeRep from inviter's available reputation and registers invitee.
func (r *CollateralBondRegistry) InvitePeer(inviterID, inviteeID string, day, stakeRep int64) (PeerCollateral, error) {
	invKey, err := requireCleanID(inviterID)
	if err != nil {
		return PeerCollateral{}, err
	}
	id, err := requireCleanID(inviteeID)
	if err != nil {
		return PeerCollateral{}, err
	}
	if invKey == id {
		return PeerCollateral{}, ErrSelfInvite
	}
	if day < 0 {
		return PeerCollateral{}, ErrNegativeDay
	}
	if stakeRep <= 0 {
		return PeerCollateral{}, ErrInvalidParameter
	}
	inviter, ok := r.peers[invKey]
	if !ok {
		return PeerCollateral{}, ErrUnknownPeer
	}
	if day < inviter.joinedDay {
		return PeerCollateral{}, ErrBackdate
	}
	if _, exists := r.peers[id]; exists {
		return PeerCollateral{}, ErrDuplicatePeer
	}
	available := inviter.reputation - inviter.stakedRepLocked
	if inviter.reputationDebt > 0 || stakeRep > available {
		return PeerCollateral{}, fmt.Errorf("%w (available=%d, requested=%d)", ErrInsufficientStake, available, stakeRep)
	}
	if inviter.stakedRepLocked > math.MaxInt64-stakeRep {
		return PeerCollateral{}, ErrArithmeticOverflow
	}
	if _, err := r.tree.RecordInvite(inviter.peerID, id, day, stakeRep); err != nil {
		return PeerCollateral{}, err
	}
	inviter.stakedRepLocked += stakeRep
	inviter.activeOutgoingBonds++

	child := &peerState{
		peerID:     id,
		invitedBy:  inviter.peerID,
		joinedDay:  day,
		reputation: r.defaultInviteeRep,
	}
	r.peers[id] = child
	return child.snapshot(), nil
}

// SlashInviteeBond slashes invitee's bond at currentDay with single-slash idempotence and sibling lock isolation.
func (r *CollateralBondRegistry) SlashInviteeBond(inviteeID string, currentDay int64) (CollateralSlashResult, error) {
	id, err := requireCleanID(inviteeID)
	if err != nil {
		return CollateralSlashResult{}, err
	}
	if currentDay < 0 {
		return CollateralSlashResult{}, ErrNegativeDay
	}
	peer, ok := r.peers[id]
	if !ok {
		return CollateralSlashResult{}, ErrUnknownPeer
	}
	existingBond, hasBond := r.tree.GetBond(id)
	if hasBond && currentDay < existingBond.CreatedDay {
		return CollateralSlashResult{}, ErrBackdate
	}
	if currentDay < peer.joinedDay {
		return CollateralSlashResult{}, ErrBackdate
	}

	outcome, err := r.tree.SlashBond(id, currentDay)
	if err != nil {
		return CollateralSlashResult{}, err
	}
	if outcome == nil {
		res := CollateralSlashResult{
			InviteeID:      id,
			InviterID:      peer.invitedBy,
			AlreadySlashed: hasBond && existingBond.Slashed,
		}
		if inv, ok := r.peers[peer.invitedBy]; ok {
			res.InviterRepAfter = inv.reputation
			res.InviterDebtAfter = inv.reputationDebt
			res.InviterLockedAfter = inv.stakedRepLocked
			res.InviterAvailableAfter = inv.available()
		}
		return res, nil
	}

	res := CollateralSlashResult{
		InviteeID:             id,
		InviterID:             outcome.Inviter,
		BondSlashed:           outcome.EffectiveSlashed,
		OriginalStakeReleased: outcome.OriginalStake,
		AlreadySlashed:        false,
	}
	if inv, ok := r.peers[outcome.Inviter]; ok {
		if inv.stakedRepLocked >= outcome.OriginalStake {
			inv.stakedRepLocked -= outcome.OriginalStake
		} else {
			inv.stakedRepLocked = 0
		}
		if inv.activeOutgoingBonds > 0 {
			inv.activeOutgoingBonds--
		}
		if outcome.EffectiveSlashed > 0 {
			if inv.reputation >= outcome.EffectiveSlashed {
				inv.reputation -= outcome.EffectiveSlashed
			} else {
				debtAdded := outcome.EffectiveSlashed - inv.reputation
				inv.reputation = 0
				inv.reputationDebt = satAddInt64(inv.reputationDebt, debtAdded)
			}
		}
		res.InviterRepAfter = inv.reputation
		res.InviterDebtAfter = inv.reputationDebt
		res.InviterLockedAfter = inv.stakedRepLocked
		res.InviterAvailableAfter = inv.available()
	}
	return res, nil
}

// GetPeer returns a peer's collateral snapshot if registered.
func (r *CollateralBondRegistry) GetPeer(peerID string) (PeerCollateral, bool) {
	id, err := requireCleanID(peerID)
	if err != nil {
		return PeerCollateral{}, false
	}
	p, ok := r.peers[id]
	if !ok {
		return PeerCollateral{}, false
	}
	return p.snapshot(), true
}

// AvailableReputation returns unencumbered reputation available for new invite bonds.
func (r *CollateralBondRegistry) AvailableReputation(peerID string) (int64, error) {
	id, err := requireCleanID(peerID)
	if err != nil {
		return 0, err
	}
	p, ok := r.peers[id]
	if !ok {
		return 0, ErrUnknownPeer
	}
	return p.available(), nil
}

// ComputeBidirectionalElevation computes depth-decaying audit elevation targets from originID.
func (r *CollateralBondRegistry) ComputeBidirectionalElevation(originID string, initialBoostBPS int) ([]TreeElevationTarget, error) {
	return r.tree.ComputeBidirectionalElevation(originID, initialBoostBPS)
}

// VerifyCollateralInvariant asserts sum(unslashed outgoing stakes) == stakedRepLocked <= reputation.
func (r *CollateralBondRegistry) VerifyCollateralInvariant() bool {
	for peerID, peer := range r.peers {
		if peer.reputation < 0 || peer.reputationDebt < 0 || peer.stakedRepLocked < 0 {
			return false
		}
		var sumUnslashed int64
		countUnslashed := 0
		for _, childID := range r.tree.GetChildren(peerID) {
			b, ok := r.tree.GetBond(childID)
			if ok && !b.Slashed {
				if sumUnslashed > math.MaxInt64-b.StakedReputation {
					return false
				}
				sumUnslashed += b.StakedReputation
				countUnslashed++
			}
		}
		if sumUnslashed != peer.stakedRepLocked || countUnslashed != peer.activeOutgoingBonds {
			return false
		}
		if peer.reputationDebt == 0 && peer.stakedRepLocked > peer.reputation {
			return false
		}
	}
	return true
}
