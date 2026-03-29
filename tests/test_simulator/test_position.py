from __future__ import annotations

from grblsim.position import PositionTracker, SimPosition


class TestMoveAndMPos:
    def test_initial_position_is_zero(self) -> None:
        pt = PositionTracker()
        assert pt.mpos == SimPosition(0.0, 0.0, 0.0)

    def test_move_updates_mpos(self) -> None:
        pt = PositionTracker()
        assert pt.move_to(10.0, 20.0, -5.0)
        assert pt.mpos == SimPosition(10.0, 20.0, -5.0)

    def test_partial_move_preserves_unspecified_axes(self) -> None:
        pt = PositionTracker()
        pt.move_to(10.0, 20.0, -5.0)
        pt.move_to(30.0, None, None)
        assert pt.mpos == SimPosition(30.0, 20.0, -5.0)


class TestWPos:
    def test_wpos_equals_mpos_with_zero_offsets(self) -> None:
        pt = PositionTracker()
        pt.move_to(10.0, 20.0, -5.0)
        assert pt.work_position == SimPosition(10.0, 20.0, -5.0)

    def test_wpos_accounts_for_wcs_offset(self) -> None:
        pt = PositionTracker()
        pt.set_wcs_offset("G54", SimPosition(100.0, 200.0, 50.0))
        pt.move_to(110.0, 220.0, 45.0)
        assert pt.work_position == SimPosition(10.0, 20.0, -5.0)

    def test_wcs_selection_changes_wpos(self) -> None:
        pt = PositionTracker()
        pt.set_wcs_offset("G54", SimPosition(100.0, 0.0, 0.0))
        pt.set_wcs_offset("G55", SimPosition(200.0, 0.0, 0.0))
        pt.move_to(150.0, 0.0, 0.0)

        assert pt.work_position == SimPosition(50.0, 0.0, 0.0)
        pt.select_wcs("G55")
        assert pt.work_position == SimPosition(-50.0, 0.0, 0.0)


class TestHome:
    def test_home_zeros_mpos(self) -> None:
        pt = PositionTracker()
        pt.move_to(100.0, 200.0, -50.0)
        pt.home()
        assert pt.mpos == SimPosition(0.0, 0.0, 0.0)

    def test_home_preserves_wcs_offsets(self) -> None:
        pt = PositionTracker()
        pt.set_wcs_offset("G54", SimPosition(10.0, 20.0, 30.0))
        pt.move_to(100.0, 200.0, -50.0)
        pt.home()
        assert pt.work_position == SimPosition(-10.0, -20.0, -30.0)


class TestFormatStatusPositions:
    def test_report_mode_0_mpos_only(self) -> None:
        pt = PositionTracker()
        pt.move_to(1.0, 2.0, 3.0)
        result = pt.format_status_positions(0)
        assert result == "MPos:1.000,2.000,3.000"

    def test_report_mode_1_wpos_only(self) -> None:
        pt = PositionTracker()
        pt.move_to(1.0, 2.0, 3.0)
        result = pt.format_status_positions(1)
        assert result == "WPos:1.000,2.000,3.000"

    def test_report_mode_2_both(self) -> None:
        pt = PositionTracker()
        pt.move_to(1.0, 2.0, 3.0)
        result = pt.format_status_positions(2)
        assert result == "MPos:1.000,2.000,3.000|WPos:1.000,2.000,3.000"

    def test_three_decimal_places(self) -> None:
        pt = PositionTracker()
        pt.move_to(1.12345, 0.0, 0.0)
        result = pt.format_status_positions(0)
        assert result == "MPos:1.123,0.000,0.000"


class TestEnvelope:
    def test_move_within_envelope_succeeds(self) -> None:
        pt = PositionTracker()
        pt.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        assert pt.move_to(50.0, 50.0, -25.0)

    def test_move_outside_envelope_rejected(self) -> None:
        pt = PositionTracker()
        pt.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        assert not pt.move_to(150.0, 50.0, -25.0)
        assert pt.mpos == SimPosition(0.0, 0.0, 0.0)

    def test_no_envelope_all_moves_accepted(self) -> None:
        pt = PositionTracker()
        assert pt.move_to(99999.0, -99999.0, 99999.0)
