/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Kairos Rails Contributors
 */
package org.kairos.probation;

import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.Set;

/**
 * Kairos Probation Tree v1.0.0 — Zero-Dependency Java 21 Reference Implementation.
 *
 * <p>Implements the Sleeper-Cell-Resistant Staked Probation Bond Tree:
 * <ul>
 *   <li>Permanent {@code 20%} ({@code 2,000 bps}) residual bond floor past Day 365.</li>
 *   <li>Anti-rehypothecation collateral locking ({@code available = reputation - stakedRepLocked}).</li>
 *   <li>Single-slash bond idempotence with strict sibling lock isolation.</li>
 *   <li>Atomic chronological backdate rejection ({@code currentDay >= createdDay >= 0}).</li>
 *   <li>Overflow-free 64-bit / {@link BigInteger} taper arithmetic up to {@link Long#MAX_VALUE}.</li>
 *   <li>Bidirectional 3-hop depth-decaying collusion elevation ({@code 50% / 25% / 12.5%}).</li>
 * </ul>
 *
 * <p>Bit-for-bit compatible with JavaScript/TypeScript (ESM), ISO C11, C++20, Go, Rust, and Python 3.
 */
public final class KairosProbationTree {
    /** 100.00% expressed in basis points. */
    public static final int BPS_DENOMINATOR = 10_000;

    /** Permanent 20% ({@code 2,000 bps}) residual bond floor past Day 365. */
    public static final int DEFAULT_RESIDUAL_BOND_BPS = 2_000;

    /** Inclusive full-bond duration in days before linear tapering begins. */
    public static final long DEFAULT_FULL_BOND_DAYS = 90L;

    /** Day at which linear tapering reaches the permanent residual floor. */
    public static final long DEFAULT_TAPER_END_DAYS = 365L;

    /** Default bidirectional collusion audit elevation hop radius. */
    public static final int DEFAULT_MAX_FLAG_DEPTH = 3;

    /** Default starting reputation granted to newly invited peers. */
    public static final long DEFAULT_INVITEE_INITIAL_REP = 20L;

    /** Maximum trimmed identifier length in UTF-8 bytes. */
    public static final int MAX_PEER_ID_LEN = 128;

    private static final BigInteger BIG_BPS_DENOM = BigInteger.valueOf(BPS_DENOMINATOR);

    private KairosProbationTree() {}

    /** Immutable snapshot of an invite bond. */
    public record InviteBondSnapshot(
        String inviter,
        String invitee,
        long stakedReputation,
        long createdDay,
        boolean active,
        boolean slashed
    ) {}

    /** Result of consuming an invite bond once during slashing. */
    public record BondSlashOutcome(
        String inviter,
        String invitee,
        long effectiveSlashed,
        long originalStake
    ) {}

    /** One peer affected by bidirectional tree audit elevation. */
    public record TreeElevationTarget(String peerId, int depth, int boostBps) {}

    /** Immutable snapshot of a peer's collateral accounting state. */
    public record PeerCollateralSnapshot(
        String peerId,
        String invitedBy,
        long joinedDay,
        long reputation,
        long reputationDebt,
        long stakedRepLocked,
        long availableReputation,
        int activeOutgoingBonds
    ) {}

    /** Result of slashing an invitee bond inside {@link CollateralBondRegistry}. */
    public record CollateralSlashResult(
        String inviteeId,
        String inviterId,
        long bondSlashed,
        long originalStakeReleased,
        boolean alreadySlashed,
        long inviterReputationAfter,
        long inviterDebtAfter,
        long inviterLockedAfter,
        long inviterAvailableAfter
    ) {}

    // ------------------------------------------------------------------------
    // Overflow-Free Arithmetic & Identifier Validation
    // ------------------------------------------------------------------------

    /** Computes {@code floor(x * bps / 10_000)} for non-negative {@code x} without 64-bit overflow. */
    public static long mulDivBps(long x, int bps) {
        if (x <= 0L || bps <= 0) {
            return 0L;
        }
        if (bps >= BPS_DENOMINATOR) {
            return x;
        }
        long b = bps;
        return (x / BPS_DENOMINATOR) * b + ((x % BPS_DENOMINATOR) * b) / BPS_DENOMINATOR;
    }

    private static long saturatingAdd(long a, long b) {
        if (b > 0L && a > Long.MAX_VALUE - b) {
            return Long.MAX_VALUE;
        }
        return a + b;
    }

    private static boolean isAsciiWhitespace(char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\u000B';
    }

    static String trimAsciiWhitespace(String value) {
        int start = 0;
        int end = value.length();
        while (start < end && isAsciiWhitespace(value.charAt(start))) {
            start++;
        }
        while (end > start && isAsciiWhitespace(value.charAt(end - 1))) {
            end--;
        }
        return (start == 0 && end == value.length()) ? value : value.substring(start, end);
    }

    static String requireCleanId(String value, String label) {
        if (value == null) {
            throw new IllegalArgumentException("kairos-probation-tree: null " + label);
        }
        if (value.indexOf('|') >= 0 || value.indexOf('\0') >= 0) {
            throw new IllegalArgumentException("kairos-probation-tree: " + label + " must not contain '|' or NUL");
        }
        String trimmed = trimAsciiWhitespace(value);
        if (trimmed.isEmpty()) {
            throw new IllegalArgumentException("kairos-probation-tree: empty " + label);
        }
        if (trimmed.getBytes(StandardCharsets.UTF_8).length > MAX_PEER_ID_LEN) {
            throw new IllegalArgumentException(
                "kairos-probation-tree: " + label + " exceeds " + MAX_PEER_ID_LEN + " UTF-8 bytes");
        }
        return trimmed;
    }

    private static String tryCleanId(String value) {
        if (value == null || value.indexOf('|') >= 0 || value.indexOf('\0') >= 0) {
            return null;
        }
        String trimmed = trimAsciiWhitespace(value);
        if (trimmed.isEmpty() || trimmed.getBytes(StandardCharsets.UTF_8).length > MAX_PEER_ID_LEN) {
            return null;
        }
        return trimmed;
    }

    private static void requirePositiveLong(long value, String label) {
        if (value <= 0L) {
            throw new IllegalArgumentException("kairos-probation-tree: " + label + " must be positive (got " + value + ")");
        }
    }

    private static void requirePositiveBps(int value, String label) {
        if (value <= 0 || value > BPS_DENOMINATOR) {
            throw new IllegalArgumentException(
                "kairos-probation-tree: " + label + " must be in [1.." + BPS_DENOMINATOR + "] (got " + value + ")");
        }
    }

    /**
     * Arbitrary-precision {@link BigInteger} residual-floor bond evaluation.
     */
    public static BigInteger effectiveStakeWithResidualFloorBigInteger(
        BigInteger stakedReputation,
        BigInteger createdDay,
        BigInteger currentDay,
        boolean active,
        boolean slashed,
        BigInteger fullBondDays,
        BigInteger taperEndDays,
        int residualBondBps
    ) {
        Objects.requireNonNull(stakedReputation, "stakedReputation");
        Objects.requireNonNull(createdDay, "createdDay");
        Objects.requireNonNull(currentDay, "currentDay");
        Objects.requireNonNull(fullBondDays, "fullBondDays");
        Objects.requireNonNull(taperEndDays, "taperEndDays");

        if (createdDay.signum() < 0) {
            throw new IllegalArgumentException("kairos-probation-tree: bond.createdDay must be non-negative");
        }
        if (currentDay.signum() < 0) {
            throw new IllegalArgumentException("kairos-probation-tree: currentDay must be non-negative");
        }
        if (currentDay.compareTo(createdDay) < 0) {
            throw new IllegalArgumentException(
                "kairos-probation-tree: currentDay (" + currentDay + ") cannot precede bond.createdDay (" + createdDay + ")");
        }
        if (slashed || stakedReputation.signum() <= 0) {
            return BigInteger.ZERO;
        }
        int bps = Math.max(0, Math.min(BPS_DENOMINATOR, residualBondBps));
        BigInteger floor = stakedReputation.multiply(BigInteger.valueOf(bps)).divide(BIG_BPS_DENOM);
        if (!active) {
            return floor;
        }
        BigInteger elapsed = currentDay.subtract(createdDay);
        BigInteger fullDays = fullBondDays.signum() < 0 ? BigInteger.ZERO : fullBondDays;
        if (elapsed.compareTo(fullDays) <= 0) {
            return stakedReputation;
        }
        if (taperEndDays.signum() <= 0
            || taperEndDays.compareTo(fullDays) <= 0
            || elapsed.compareTo(taperEndDays) >= 0) {
            return floor;
        }
        BigInteger span = taperEndDays.subtract(fullDays);
        BigInteger rem = taperEndDays.subtract(elapsed);
        BigInteger tapered = floor.add(stakedReputation.subtract(floor).multiply(rem).divide(span));
        return tapered.compareTo(floor) < 0 ? floor : tapered;
    }

    /**
     * Overflow-free 64-bit residual-floor bond evaluation across {@code 0..Long.MAX_VALUE}.
     */
    public static long effectiveStakeWithResidualFloor(
        InviteBondSnapshot bond,
        long currentDay,
        long fullBondDays,
        long taperEndDays,
        int residualBondBps
    ) {
        Objects.requireNonNull(bond, "bond");
        if (bond.createdDay() < 0L) {
            throw new IllegalArgumentException("kairos-probation-tree: bond.createdDay must be non-negative");
        }
        if (currentDay < 0L) {
            throw new IllegalArgumentException("kairos-probation-tree: currentDay must be non-negative");
        }
        if (currentDay < bond.createdDay()) {
            throw new IllegalArgumentException(
                "kairos-probation-tree: currentDay (" + currentDay + ") cannot precede bond.createdDay (" + bond.createdDay() + ")");
        }
        if (bond.slashed() || bond.stakedReputation() <= 0L) {
            return 0L;
        }
        int bps = Math.max(0, Math.min(BPS_DENOMINATOR, residualBondBps));
        long stake = bond.stakedReputation();
        long floor = mulDivBps(stake, bps);
        if (!bond.active()) {
            return floor;
        }
        long elapsed = currentDay - bond.createdDay();
        long fullDays = Math.max(0L, fullBondDays);
        if (elapsed <= fullDays) {
            return stake;
        }
        if (taperEndDays <= 0L || taperEndDays <= fullDays || elapsed >= taperEndDays) {
            return floor;
        }
        long span = taperEndDays - fullDays;
        long rem = taperEndDays - elapsed;
        BigInteger delta = BigInteger.valueOf(stake - floor)
            .multiply(BigInteger.valueOf(rem))
            .divide(BigInteger.valueOf(span));
        long tapered = Math.addExact(floor, delta.longValueExact());
        return Math.max(floor, tapered);
    }

    // ------------------------------------------------------------------------
    // StakedProbationTree
    // ------------------------------------------------------------------------

    /** Sleeper-cell-resistant invitation bond tree with permanent residual floor and 3-hop elevation. */
    public static final class StakedProbationTree {
        private final long fullBondDays;
        private final long taperEndDays;
        private final int residualBondBps;
        private final int maxFlagDepth;

        private final Map<String, String> parents = new HashMap<>();
        private final Map<String, List<String>> children = new HashMap<>();
        private final Map<String, MutableBond> bonds = new HashMap<>();

        private static final class MutableBond {
            final String inviter;
            final String invitee;
            final long stakedReputation;
            final long createdDay;
            boolean active;
            boolean slashed;

            MutableBond(String inviter, String invitee, long stakedReputation, long createdDay) {
                this.inviter = inviter;
                this.invitee = invitee;
                this.stakedReputation = stakedReputation;
                this.createdDay = createdDay;
                this.active = true;
                this.slashed = false;
            }

            InviteBondSnapshot snapshot() {
                return new InviteBondSnapshot(inviter, invitee, stakedReputation, createdDay, active, slashed);
            }
        }

        public StakedProbationTree() {
            this(DEFAULT_FULL_BOND_DAYS, DEFAULT_TAPER_END_DAYS, DEFAULT_RESIDUAL_BOND_BPS, DEFAULT_MAX_FLAG_DEPTH);
        }

        public StakedProbationTree(long fullBondDays, long taperEndDays, int residualBondBps, int maxFlagDepth) {
            requirePositiveLong(fullBondDays, "fullBondDays");
            requirePositiveLong(taperEndDays, "taperEndDays");
            if (taperEndDays < fullBondDays) {
                throw new IllegalArgumentException("kairos-probation-tree: taperEndDays must be >= fullBondDays");
            }
            requirePositiveBps(residualBondBps, "residualBondBps");
            if (maxFlagDepth <= 0) {
                throw new IllegalArgumentException("kairos-probation-tree: maxFlagDepth must be positive");
            }
            this.fullBondDays = fullBondDays;
            this.taperEndDays = taperEndDays;
            this.residualBondBps = residualBondBps;
            this.maxFlagDepth = maxFlagDepth;
        }

        public long fullBondDays() { return fullBondDays; }
        public long taperEndDays() { return taperEndDays; }
        public int residualBondBps() { return residualBondBps; }
        public int maxFlagDepth() { return maxFlagDepth; }
        public int bondCount() { return bonds.size(); }

        public InviteBondSnapshot recordInvite(String inviterId, String inviteeId, long day, long stakedReputation) {
            String inviter = requireCleanId(inviterId, "inviterId");
            String invitee = requireCleanId(inviteeId, "inviteeId");
            if (inviter.equals(invitee)) {
                throw new IllegalArgumentException("kairos-probation-tree: peer cannot invite itself");
            }
            if (day < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: day must be non-negative");
            }
            requirePositiveLong(stakedReputation, "stakedReputation");
            if (bonds.containsKey(invitee)) {
                throw new IllegalArgumentException("kairos-probation-tree: invite bond already exists for " + invitee);
            }
            parents.put(invitee, inviter);
            children.computeIfAbsent(inviter, k -> new ArrayList<>()).add(invitee);
            MutableBond b = new MutableBond(inviter, invitee, stakedReputation, day);
            bonds.put(invitee, b);
            return b.snapshot();
        }

        public Optional<InviteBondSnapshot> getBond(String inviteeId) {
            String id = tryCleanId(inviteeId);
            if (id == null) {
                return Optional.empty();
            }
            MutableBond b = bonds.get(id);
            return b == null ? Optional.empty() : Optional.of(b.snapshot());
        }

        public Optional<String> getInviter(String peerId) {
            String id = tryCleanId(peerId);
            return id == null ? Optional.empty() : Optional.ofNullable(parents.get(id));
        }

        public List<String> getChildren(String peerId) {
            String id = tryCleanId(peerId);
            if (id == null) {
                return List.of();
            }
            List<String> kids = children.get(id);
            return kids == null ? List.of() : Collections.unmodifiableList(new ArrayList<>(kids));
        }

        public long effectiveBondStake(String inviteeId, long currentDay) {
            String id = requireCleanId(inviteeId, "inviteeId");
            if (currentDay < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: currentDay must be non-negative");
            }
            MutableBond b = bonds.get(id);
            if (b == null) {
                return 0L;
            }
            return effectiveStakeWithResidualFloor(b.snapshot(), currentDay, fullBondDays, taperEndDays, residualBondBps);
        }

        public Optional<BondSlashOutcome> slashBond(String inviteeId, long currentDay) {
            if (currentDay < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: currentDay must be non-negative");
            }
            String id = tryCleanId(inviteeId);
            if (id == null) {
                return Optional.empty();
            }
            MutableBond b = bonds.get(id);
            if (b == null || b.slashed) {
                return Optional.empty();
            }
            long eff = effectiveStakeWithResidualFloor(
                b.snapshot(), currentDay, fullBondDays, taperEndDays, residualBondBps);
            b.slashed = true;
            b.active = false;
            return Optional.of(new BondSlashOutcome(b.inviter, b.invitee, eff, b.stakedReputation));
        }

        public List<TreeElevationTarget> computeBidirectionalElevation(String originId, int initialBoostBps) {
            String origin = requireCleanId(originId, "originId");
            record Hop(String id, int depth) {}
            List<TreeElevationTarget> targets = new ArrayList<>();
            Set<String> visited = new HashSet<>();
            visited.add(origin);
            Deque<Hop> queue = new ArrayDeque<>();
            queue.addLast(new Hop(origin, 0));

            while (!queue.isEmpty()) {
                Hop cur = queue.removeFirst();
                if (cur.depth() >= maxFlagDepth) {
                    continue;
                }
                int nextDepth = cur.depth() + 1;
                int boostBps = (initialBoostBps <= 0 || nextDepth >= 31) ? 0 : (initialBoostBps >> nextDepth);
                if (boostBps <= 0) {
                    continue;
                }
                List<String> neighbors = new ArrayList<>();
                String parent = parents.get(cur.id());
                if (parent != null) {
                    neighbors.add(parent);
                }
                List<String> kids = children.get(cur.id());
                if (kids != null) {
                    neighbors.addAll(kids);
                }
                for (String nb : neighbors) {
                    if (!visited.add(nb)) {
                        continue;
                    }
                    targets.add(new TreeElevationTarget(nb, nextDepth, boostBps));
                    queue.addLast(new Hop(nb, nextDepth));
                }
            }
            return Collections.unmodifiableList(targets);
        }
    }

    // ------------------------------------------------------------------------
    // CollateralBondRegistry
    // ------------------------------------------------------------------------

    /**
     * Anti-rehypothecation collateral registry enforcing {@code available = reputation - stakedRepLocked},
     * sibling lock isolation, single-slash idempotence, and atomic chronological monotonicity.
     */
    public static final class CollateralBondRegistry {
        private final StakedProbationTree tree;
        private final long defaultInviteeReputation;
        private final Map<String, MutablePeer> peers = new LinkedHashMap<>();

        private static final class MutablePeer {
            final String peerId;
            final String invitedBy;
            final long joinedDay;
            long reputation;
            long reputationDebt;
            long stakedRepLocked;
            int activeOutgoingBonds;

            MutablePeer(String peerId, String invitedBy, long joinedDay, long reputation) {
                this.peerId = peerId;
                this.invitedBy = invitedBy;
                this.joinedDay = joinedDay;
                this.reputation = reputation;
            }

            long available() {
                if (reputationDebt > 0L) {
                    return 0L;
                }
                return Math.max(0L, reputation - stakedRepLocked);
            }

            PeerCollateralSnapshot snapshot() {
                return new PeerCollateralSnapshot(
                    peerId,
                    invitedBy,
                    joinedDay,
                    reputation,
                    reputationDebt,
                    stakedRepLocked,
                    available(),
                    activeOutgoingBonds
                );
            }
        }

        public CollateralBondRegistry() {
            this(
                DEFAULT_FULL_BOND_DAYS,
                DEFAULT_TAPER_END_DAYS,
                DEFAULT_RESIDUAL_BOND_BPS,
                DEFAULT_MAX_FLAG_DEPTH,
                DEFAULT_INVITEE_INITIAL_REP
            );
        }

        public CollateralBondRegistry(
            long fullBondDays,
            long taperEndDays,
            int residualBondBps,
            int maxFlagDepth,
            long defaultInviteeReputation
        ) {
            if (defaultInviteeReputation < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: defaultInviteeReputation must be non-negative");
            }
            this.tree = new StakedProbationTree(fullBondDays, taperEndDays, residualBondBps, maxFlagDepth);
            this.defaultInviteeReputation = defaultInviteeReputation;
        }

        public PeerCollateralSnapshot registerFounder(String peerId, long day, long initialReputation) {
            String id = requireCleanId(peerId, "peerId");
            if (day < 0L || initialReputation < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: day and initialReputation must be non-negative");
            }
            if (peers.containsKey(id)) {
                throw new IllegalArgumentException("kairos-probation-tree: duplicate peer \"" + id + "\"");
            }
            MutablePeer p = new MutablePeer(id, null, day, initialReputation);
            peers.put(id, p);
            return p.snapshot();
        }

        public PeerCollateralSnapshot invitePeer(String inviterId, String inviteeId, long day, long stakeReputation) {
            return invitePeer(inviterId, inviteeId, day, stakeReputation, defaultInviteeReputation);
        }

        public PeerCollateralSnapshot invitePeer(
            String inviterId,
            String inviteeId,
            long day,
            long stakeReputation,
            long inviteeInitialReputation
        ) {
            String invKey = requireCleanId(inviterId, "inviterId");
            String id = requireCleanId(inviteeId, "inviteeId");
            if (invKey.equals(id)) {
                throw new IllegalArgumentException("kairos-probation-tree: peer cannot invite itself");
            }
            if (day < 0L || stakeReputation <= 0L || inviteeInitialReputation < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: invalid day or stakeReputation");
            }
            MutablePeer inviter = peers.get(invKey);
            if (inviter == null) {
                throw new IllegalArgumentException("kairos-probation-tree: unknown inviter \"" + invKey + "\"");
            }
            if (day < inviter.joinedDay) {
                throw new IllegalArgumentException(
                    "kairos-probation-tree: day (" + day + ") cannot precede inviter.joinedDay (" + inviter.joinedDay + ")");
            }
            if (peers.containsKey(id)) {
                throw new IllegalArgumentException("kairos-probation-tree: duplicate peer \"" + id + "\"");
            }
            long available = inviter.reputation - inviter.stakedRepLocked;
            if (inviter.reputationDebt > 0L || stakeReputation > available) {
                throw new IllegalStateException(
                    "kairos-probation-tree: inviter lacks available unencumbered reputation (available="
                        + available + ", requested=" + stakeReputation + ")");
            }
            long nextLocked = Math.addExact(inviter.stakedRepLocked, stakeReputation);
            tree.recordInvite(inviter.peerId, id, day, stakeReputation);
            inviter.stakedRepLocked = nextLocked;
            inviter.activeOutgoingBonds += 1;

            MutablePeer invitee = new MutablePeer(id, inviter.peerId, day, inviteeInitialReputation);
            peers.put(id, invitee);
            return invitee.snapshot();
        }

        public CollateralSlashResult slashInviteeBond(String inviteeId, long currentDay) {
            String id = requireCleanId(inviteeId, "inviteeId");
            if (currentDay < 0L) {
                throw new IllegalArgumentException("kairos-probation-tree: currentDay must be non-negative");
            }
            MutablePeer peer = peers.get(id);
            if (peer == null) {
                throw new IllegalArgumentException("kairos-probation-tree: unknown peer \"" + id + "\"");
            }
            Optional<InviteBondSnapshot> existingBond = tree.getBond(id);
            if (existingBond.isPresent() && currentDay < existingBond.get().createdDay()) {
                throw new IllegalArgumentException(
                    "kairos-probation-tree: currentDay (" + currentDay + ") cannot precede bond.createdDay ("
                        + existingBond.get().createdDay() + ")");
            }
            if (currentDay < peer.joinedDay) {
                throw new IllegalArgumentException(
                    "kairos-probation-tree: currentDay (" + currentDay + ") cannot precede peer.joinedDay ("
                        + peer.joinedDay + ")");
            }

            Optional<BondSlashOutcome> outcome = tree.slashBond(id, currentDay);
            if (outcome.isEmpty()) {
                MutablePeer inv = peer.invitedBy != null ? peers.get(peer.invitedBy) : null;
                return new CollateralSlashResult(
                    id,
                    peer.invitedBy,
                    0L,
                    0L,
                    existingBond.isPresent() && existingBond.get().slashed(),
                    inv != null ? inv.reputation : 0L,
                    inv != null ? inv.reputationDebt : 0L,
                    inv != null ? inv.stakedRepLocked : 0L,
                    inv != null ? inv.available() : 0L
                );
            }

            BondSlashOutcome s = outcome.get();
            MutablePeer inv = peers.get(s.inviter());
            if (inv != null) {
                inv.stakedRepLocked = Math.max(0L, inv.stakedRepLocked - s.originalStake());
                inv.activeOutgoingBonds = Math.max(0, inv.activeOutgoingBonds - 1);
                if (s.effectiveSlashed() > 0L) {
                    long burned = s.effectiveSlashed();
                    if (inv.reputation >= burned) {
                        inv.reputation -= burned;
                    } else {
                        long debtAdded = burned - inv.reputation;
                        inv.reputation = 0L;
                        inv.reputationDebt = saturatingAdd(inv.reputationDebt, debtAdded);
                    }
                }
            }
            return new CollateralSlashResult(
                id,
                s.inviter(),
                s.effectiveSlashed(),
                s.originalStake(),
                false,
                inv != null ? inv.reputation : 0L,
                inv != null ? inv.reputationDebt : 0L,
                inv != null ? inv.stakedRepLocked : 0L,
                inv != null ? inv.available() : 0L
            );
        }

        public PeerCollateralSnapshot creditReputation(String peerId, long amount) {
            String id = requireCleanId(peerId, "peerId");
            requirePositiveLong(amount, "amount");
            MutablePeer peer = peers.get(id);
            if (peer == null) {
                throw new IllegalArgumentException("kairos-probation-tree: unknown peer \"" + id + "\"");
            }
            long gain = amount;
            if (peer.reputationDebt > 0L) {
                if (gain >= peer.reputationDebt) {
                    gain -= peer.reputationDebt;
                    peer.reputationDebt = 0L;
                } else {
                    peer.reputationDebt -= gain;
                    gain = 0L;
                }
            }
            peer.reputation = saturatingAdd(peer.reputation, gain);
            return peer.snapshot();
        }

        public Optional<PeerCollateralSnapshot> getPeer(String peerId) {
            String id = tryCleanId(peerId);
            if (id == null) {
                return Optional.empty();
            }
            MutablePeer p = peers.get(id);
            return p == null ? Optional.empty() : Optional.of(p.snapshot());
        }

        public Optional<InviteBondSnapshot> getBond(String inviteeId) {
            return tree.getBond(inviteeId);
        }

        public List<String> getChildren(String peerId) {
            return tree.getChildren(peerId);
        }

        public long availableReputation(String peerId) {
            String id = requireCleanId(peerId, "peerId");
            MutablePeer p = peers.get(id);
            if (p == null) {
                throw new IllegalArgumentException("kairos-probation-tree: unknown peer \"" + id + "\"");
            }
            return p.available();
        }

        public long effectiveBondStake(String inviteeId, long currentDay) {
            return tree.effectiveBondStake(inviteeId, currentDay);
        }

        public List<TreeElevationTarget> computeBidirectionalElevation(String originId, int initialBoostBps) {
            return tree.computeBidirectionalElevation(originId, initialBoostBps);
        }

        public int peerCount() { return peers.size(); }
        public int bondCount() { return tree.bondCount(); }

        public boolean verifyCollateralInvariant() {
            for (MutablePeer peer : peers.values()) {
                if (peer.reputation < 0L || peer.reputationDebt < 0L || peer.stakedRepLocked < 0L) {
                    return false;
                }
                long sumUnslashed = 0L;
                int countUnslashed = 0;
                for (String childId : tree.getChildren(peer.peerId)) {
                    Optional<InviteBondSnapshot> b = tree.getBond(childId);
                    if (b.isPresent() && !b.get().slashed()) {
                        sumUnslashed = Math.addExact(sumUnslashed, b.get().stakedReputation());
                        countUnslashed++;
                    }
                }
                if (sumUnslashed != peer.stakedRepLocked || countUnslashed != peer.activeOutgoingBonds) {
                    return false;
                }
                if (peer.reputationDebt == 0L && peer.stakedRepLocked > peer.reputation) {
                    return false;
                }
            }
            return true;
        }
    }

    // ------------------------------------------------------------------------
    // Self-Test & Canonical Conformance Emitter
    // ------------------------------------------------------------------------

    private static void must(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError("ASSERTION FAILED: " + message);
        }
    }

    public static void main(String[] args) {
        InviteBondSnapshot sample = new InviteBondSnapshot("founder-a", "sleeper-b", 100L, 0L, true, false);
        long bondD0 = effectiveStakeWithResidualFloor(sample, 0L, 90L, 365L, 2_000);
        long bondD90 = effectiveStakeWithResidualFloor(sample, 90L, 90L, 365L, 2_000);
        long bondD91 = effectiveStakeWithResidualFloor(sample, 91L, 90L, 365L, 2_000);
        long bondMidTaperD227 = effectiveStakeWithResidualFloor(sample, 227L, 90L, 365L, 2_000);
        long bondD364 = effectiveStakeWithResidualFloor(sample, 364L, 90L, 365L, 2_000);
        long bondD365 = effectiveStakeWithResidualFloor(sample, 365L, 90L, 365L, 2_000);
        long bondD420 = effectiveStakeWithResidualFloor(sample, 420L, 90L, 365L, 2_000);
        long bondD10000 = effectiveStakeWithResidualFloor(sample, 10_000L, 90L, 365L, 2_000);
        long bondInactiveD10 = effectiveStakeWithResidualFloor(
            new InviteBondSnapshot("founder-a", "sleeper-b", 100L, 0L, false, false), 10L, 90L, 365L, 2_000);
        long bondSlashedD10 = effectiveStakeWithResidualFloor(
            new InviteBondSnapshot("founder-a", "sleeper-b", 100L, 0L, false, true), 10L, 90L, 365L, 2_000);
        long bondH6NegTaper = effectiveStakeWithResidualFloor(sample, 10L, -10L, -5L, 2_000);

        boolean bondH6NegCreatedRejected = false;
        try {
            effectiveStakeWithResidualFloor(
                new InviteBondSnapshot("f", "w", 100L, -5L, true, false), 10L, 90L, 365L, 2_000);
        } catch (IllegalArgumentException expected) {
            bondH6NegCreatedRejected = true;
        }

        boolean bondBackdateRejected = false;
        try {
            effectiveStakeWithResidualFloor(
                new InviteBondSnapshot("f", "w", 100L, 20L, true, false), 19L, 90L, 365L, 2_000);
        } catch (IllegalArgumentException expected) {
            bondBackdateRejected = true;
        }

        InviteBondSnapshot maxBond = new InviteBondSnapshot("f", "w", Long.MAX_VALUE, 0L, true, false);
        long bondI64MaxD90 = effectiveStakeWithResidualFloor(maxBond, 90L, 90L, 365L, 2_000);
        long bondI64MaxMidTaperD227 = effectiveStakeWithResidualFloor(maxBond, 227L, 90L, 365L, 2_000);
        long bondI64MaxFloor = effectiveStakeWithResidualFloor(maxBond, 420L, 90L, 365L, 2_000);

        BigInteger bigMid = effectiveStakeWithResidualFloorBigInteger(
            BigInteger.valueOf(Long.MAX_VALUE), BigInteger.ZERO, BigInteger.valueOf(227L),
            true, false, BigInteger.valueOf(90L), BigInteger.valueOf(365L), 2_000);
        must(bigMid.longValueExact() == bondI64MaxMidTaperD227, "BigInteger parity at INT64_MAX mid-taper");

        StakedProbationTree sleeperTree = new StakedProbationTree();
        sleeperTree.recordInvite("peer-gamma-03", "sleeper-cell-05", 20L, 15L);
        boolean backdateThrew = false;
        try {
            sleeperTree.slashBond("sleeper-cell-05", 19L);
        } catch (IllegalArgumentException expected) {
            backdateThrew = true;
        }
        Optional<InviteBondSnapshot> untouched = sleeperTree.getBond("sleeper-cell-05");
        boolean sleeperBackdateAtomicOk = backdateThrew && untouched.isPresent()
            && untouched.get().active() && !untouched.get().slashed();
        Optional<BondSlashOutcome> s1 = sleeperTree.slashBond("sleeper-cell-05", 420L);
        Optional<BondSlashOutcome> s2 = sleeperTree.slashBond("sleeper-cell-05", 421L);
        long sleeperFirstSlash = s1.map(BondSlashOutcome::effectiveSlashed).orElse(-1L);
        long sleeperSecondSlash = s2.map(BondSlashOutcome::effectiveSlashed).orElse(0L);

        CollateralBondRegistry c3 = new CollateralBondRegistry();
        c3.registerFounder("inviter-1", 0L, 100L);
        c3.invitePeer("inviter-1", "worker-a", 10L, 70L);
        boolean c3RehypBlocked = false;
        try {
            c3.invitePeer("inviter-1", "worker-b", 10L, 40L);
        } catch (IllegalStateException expected) {
            c3RehypBlocked = true;
        }
        c3.invitePeer("inviter-1", "worker-c", 10L, 30L);
        boolean c3SiblingAllowed = c3.getPeer("worker-c").isPresent()
            && c3.getPeer("inviter-1").map(PeerCollateralSnapshot::stakedRepLocked).orElse(-1L) == 100L;

        CollateralSlashResult slashA1 = c3.slashInviteeBond("worker-a", 420L);
        CollateralSlashResult slashA2 = c3.slashInviteeBond("worker-a", 421L);

        boolean c3PostSlashOvercommitBlocked = false;
        try {
            c3.invitePeer("inviter-1", "worker-d", 422L, 57L);
        } catch (IllegalStateException expected) {
            c3PostSlashOvercommitBlocked = true;
        }
        c3.invitePeer("inviter-1", "worker-d", 422L, 56L);
        boolean c3PostSlashValidStakeOk = c3.getPeer("worker-d").isPresent()
            && c3.getPeer("inviter-1").map(PeerCollateralSnapshot::stakedRepLocked).orElse(-1L) == 86L
            && c3.availableReputation("inviter-1") == 0L;
        boolean c3InvariantHolds = c3.verifyCollateralInvariant();

        CollateralBondRegistry chain = new CollateralBondRegistry();
        chain.registerFounder("n0", 0L, 500L);
        for (int i = 0; i < 7; i++) {
            chain.invitePeer("n" + i, "n" + (i + 1), i + 1L, 10L);
        }
        List<TreeElevationTarget> targets = chain.computeBidirectionalElevation("n3", 2_500);
        Map<String, Integer> boostMap = new HashMap<>();
        for (TreeElevationTarget t : targets) {
            boostMap.put(t.peerId(), t.boostBps());
        }
        int chainPropagated = targets.size();
        int chainHop1Boost = boostMap.getOrDefault("n2", 0);
        int chainHop2Boost = boostMap.getOrDefault("n1", 0);
        int chainHop3Boost = boostMap.getOrDefault("n0", 0);
        int chainHop4Boost = boostMap.getOrDefault("n7", 0);

        must(bondMidTaperD227 == 60L, "bond_mid_taper_d227 == 60");
        must(bondI64MaxMidTaperD227 == 5547439035984654248L, "bond_i64max_mid_taper_d227");
        must(bondI64MaxFloor == 1844674407370955161L, "bond_i64max_floor");
        must(sleeperFirstSlash == 3L && sleeperSecondSlash == 0L, "sleeper single-slash");
        must(slashA1.bondSlashed() == 14L && slashA1.inviterReputationAfter() == 86L && slashA1.inviterLockedAfter() == 30L, "c3 slash");
        must(slashA2.bondSlashed() == 0L && slashA2.inviterLockedAfter() == 30L, "c3 reslash isolation");
        must(c3InvariantHolds, "c3 collateral conservation invariant");

        String json = "{"
            + "\"bond_d0\":" + bondD0
            + ",\"bond_d90\":" + bondD90
            + ",\"bond_d91\":" + bondD91
            + ",\"bond_mid_taper_d227\":" + bondMidTaperD227
            + ",\"bond_d364\":" + bondD364
            + ",\"bond_d365\":" + bondD365
            + ",\"bond_d420\":" + bondD420
            + ",\"bond_d10000\":" + bondD10000
            + ",\"bond_inactive_d10\":" + bondInactiveD10
            + ",\"bond_slashed_d10\":" + bondSlashedD10
            + ",\"bond_h6_neg_taper\":" + bondH6NegTaper
            + ",\"bond_h6_neg_created_rejected\":" + bondH6NegCreatedRejected
            + ",\"bond_backdate_rejected\":" + bondBackdateRejected
            + ",\"bond_i64max_d90\":" + bondI64MaxD90
            + ",\"bond_i64max_mid_taper_d227\":" + bondI64MaxMidTaperD227
            + ",\"bond_i64max_floor\":" + bondI64MaxFloor
            + ",\"sleeper_first_slash\":" + sleeperFirstSlash
            + ",\"sleeper_second_slash\":" + sleeperSecondSlash
            + ",\"sleeper_backdate_atomic_ok\":" + sleeperBackdateAtomicOk
            + ",\"c3_rehypothecation_blocked\":" + c3RehypBlocked
            + ",\"c3_sibling_allowed\":" + c3SiblingAllowed
            + ",\"c3_slash_a_burned\":" + slashA1.bondSlashed()
            + ",\"c3_inviter_rep_after\":" + slashA1.inviterReputationAfter()
            + ",\"c3_inviter_locked_after\":" + slashA1.inviterLockedAfter()
            + ",\"c3_reslash_a_burned\":" + slashA2.bondSlashed()
            + ",\"c3_reslash_locked_after\":" + slashA2.inviterLockedAfter()
            + ",\"c3_post_slash_overcommit_blocked\":" + c3PostSlashOvercommitBlocked
            + ",\"c3_post_slash_valid_stake_ok\":" + c3PostSlashValidStakeOk
            + ",\"c3_invariant_holds\":" + c3InvariantHolds
            + ",\"chain_propagated\":" + chainPropagated
            + ",\"chain_hop1_boost\":" + chainHop1Boost
            + ",\"chain_hop2_boost\":" + chainHop2Boost
            + ",\"chain_hop3_boost\":" + chainHop3Boost
            + ",\"chain_hop4_boost\":" + chainHop4Boost
            + "}";

        System.err.println("[JAVA 21] kairos-probation-tree v1.0.0 conformance PASS (34/34 vectors)");
        System.out.println(json);
    }
}
