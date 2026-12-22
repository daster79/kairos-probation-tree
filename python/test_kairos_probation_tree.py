# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kairos Rails Contributors

import json
import unittest
from pathlib import Path

from kairos_probation_tree import (
    BPS_DENOMINATOR,
    CollateralBondRegistry,
    DEFAULT_FULL_BOND_DAYS,
    DEFAULT_RESIDUAL_BOND_BPS,
    DEFAULT_TAPER_END_DAYS,
    StakedProbationTree,
    effective_stake_with_residual_floor,
    emit_conformance_json,
)

I64_MAX = (1 << 63) - 1


class TestKairosProbationTree(unittest.TestCase):
    def test_taper_schedule_and_permanent_floor(self) -> None:
        self.assertEqual(BPS_DENOMINATOR, 10_000)
        self.assertEqual(DEFAULT_RESIDUAL_BOND_BPS, 2_000)
        self.assertEqual(DEFAULT_FULL_BOND_DAYS, 90)
        self.assertEqual(DEFAULT_TAPER_END_DAYS, 365)

        expected = {
            0: 100,
            90: 100,
            91: 99,
            227: 60,
            364: 20,
            365: 20,
            420: 20,
            10_000: 20,
        }
        for day, want in expected.items():
            self.assertEqual(
                effective_stake_with_residual_floor(100, 0, day, True, False, 90, 365, 2_000),
                want,
                f"day={day}",
            )
        self.assertEqual(effective_stake_with_residual_floor(100, 0, 10, False, False), 20)
        self.assertEqual(effective_stake_with_residual_floor(100, 0, 10, False, True), 0)
        self.assertEqual(effective_stake_with_residual_floor(0, 0, 10, True, False), 0)

    def test_int64_max_overflow_free(self) -> None:
        self.assertEqual(effective_stake_with_residual_floor(I64_MAX, 0, 90, True, False), I64_MAX)
        self.assertEqual(
            effective_stake_with_residual_floor(I64_MAX, 0, 227, True, False),
            5547439035984654248,
        )
        self.assertEqual(
            effective_stake_with_residual_floor(I64_MAX, 0, 420, True, False),
            1844674407370955161,
        )

    def test_backdate_and_negative_bounds(self) -> None:
        with self.assertRaises(ValueError):
            effective_stake_with_residual_floor(100, 20, 19, True, False)
        with self.assertRaises(ValueError):
            effective_stake_with_residual_floor(100, -5, 10, True, False)
        self.assertEqual(effective_stake_with_residual_floor(100, 0, 10, True, False, -10, -5, 2_000), 20)

    def test_sleeper_single_slash_and_atomic_backdate(self) -> None:
        tree = StakedProbationTree()
        tree.record_invite("peer-gamma-03", "sleeper-cell-05", 20, 15)
        with self.assertRaises(ValueError):
            tree.slash_bond("sleeper-cell-05", 19)
        bond = tree.get_bond("sleeper-cell-05")
        self.assertIsNotNone(bond)
        assert bond is not None
        self.assertTrue(bond.active)
        self.assertFalse(bond.slashed)

        s1 = tree.slash_bond("sleeper-cell-05", 420)
        self.assertIsNotNone(s1)
        assert s1 is not None
        self.assertEqual(s1.effective_slashed, 3)
        self.assertIsNone(tree.slash_bond("sleeper-cell-05", 421))

    def test_c3_anti_rehypothecation_and_sibling_lock_isolation(self) -> None:
        reg = CollateralBondRegistry()
        reg.register_founder("inviter-1", 0, 100)
        reg.invite_peer("inviter-1", "worker-a", 10, 70)
        with self.assertRaises(RuntimeError):
            reg.invite_peer("inviter-1", "worker-b", 10, 40)
        reg.invite_peer("inviter-1", "worker-c", 10, 30)

        with self.assertRaises(ValueError):
            reg.slash_invitee_bond("worker-a", 9)

        s1 = reg.slash_invitee_bond("worker-a", 420)
        self.assertEqual(s1.bond_slashed, 14)
        self.assertEqual(s1.inviter_rep_after, 86)
        self.assertEqual(s1.inviter_locked_after, 30)

        s2 = reg.slash_invitee_bond("worker-a", 421)
        self.assertEqual(s2.bond_slashed, 0)
        self.assertEqual(s2.inviter_locked_after, 30)
        self.assertTrue(s2.already_slashed)

        with self.assertRaises(RuntimeError):
            reg.invite_peer("inviter-1", "worker-d", 422, 57)
        reg.invite_peer("inviter-1", "worker-d", 422, 56)
        self.assertTrue(reg.verify_collateral_invariant())

    def test_canonical_vectors_file_parity(self) -> None:
        vec_path = Path(__file__).resolve().parent.parent / "vectors" / "probation_tree_vectors.json"
        expected = json.loads(vec_path.read_text(encoding="utf-8"))["expected_canonical_conformance_output"]
        actual = json.loads(emit_conformance_json())
        self.assertEqual(actual, expected)


if __name__ == "__main__":
    unittest.main()
