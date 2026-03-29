from __future__ import annotations

from grblsim.controller import GrblController, GrblState
from grblsim.interpreter import interpret
from grblsim.response import ResponseType


def _drain_payloads(ctrl: GrblController) -> list[str]:
    return [r.payload for r in ctrl.response_queue.drain()]


def _drain_types(ctrl: GrblController) -> list[ResponseType]:
    return [r.response_type for r in ctrl.response_queue.drain()]


class TestBanner:
    def test_reset_emits_banner(self) -> None:
        ctrl = GrblController()
        ctrl.reset()
        types = _drain_types(ctrl)
        assert types == [ResponseType.BANNER]

    def test_banner_contains_grbl(self) -> None:
        ctrl = GrblController()
        ctrl.reset()
        payloads = _drain_payloads(ctrl)
        assert "Grbl" in payloads[0]


class TestMotion:
    def test_g0_updates_position_responds_ok(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10 Y20 Z-5"))
        assert ctrl.position.mpos.x == 10.0
        assert ctrl.position.mpos.y == 20.0
        assert ctrl.position.mpos.z == -5.0
        assert _drain_payloads(ctrl) == ["ok"]

    def test_g1_updates_position(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G1 X50 F2500"))
        assert ctrl.position.mpos.x == 50.0
        assert ctrl.modal.feed_rate == 2500.0

    def test_g2_arc_jumps_to_endpoint(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G2 X60 Y50 I5 J0 F1500"))
        assert ctrl.position.mpos.x == 60.0
        assert ctrl.position.mpos.y == 50.0
        assert _drain_payloads(ctrl) == ["ok"]


class TestModalState:
    def test_units_updated(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G20"))
        assert ctrl.modal.units == "G20"

    def test_distance_mode_updated(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G91"))
        assert ctrl.modal.distance_mode == "G91"

    def test_coordinate_system_updated(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G55"))
        assert ctrl.modal.coordinate_system == "G55"

    def test_feed_rate_updated(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("F2500"))
        assert ctrl.modal.feed_rate == 2500.0

    def test_spindle_speed_updated(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("S18000"))
        assert ctrl.modal.spindle_speed == 18000.0

    def test_m3_spindle_on(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("M3 S18000"))
        assert ctrl.modal.spindle_state == "M3"
        assert ctrl.modal.spindle_speed == 18000.0

    def test_m4_tracked_distinctly(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("M4 S12000"))
        assert ctrl.modal.spindle_state == "M4"

    def test_m5_spindle_off(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("M3 S18000"))
        ctrl.execute(interpret("M5"))
        assert ctrl.modal.spindle_state == "M5"


class TestErrors:
    def test_unknown_gcode_returns_error(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G99"))
        payloads = _drain_payloads(ctrl)
        assert payloads == ["error:20"]

    def test_empty_line_receives_ok(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret(""))
        assert _drain_payloads(ctrl) == ["ok"]

    def test_comment_only_receives_ok(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("; just a comment"))
        assert _drain_payloads(ctrl) == ["ok"]


class TestStatusReport:
    def test_status_report_mode_0(self) -> None:
        ctrl = GrblController(report_mode=0)
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.query_status()
        payloads = _drain_payloads(ctrl)
        assert len(payloads) == 1
        assert "MPos:" in payloads[0]
        assert "WPos:" not in payloads[0]

    def test_status_report_mode_1(self) -> None:
        ctrl = GrblController(report_mode=1)
        ctrl.query_status()
        payloads = _drain_payloads(ctrl)
        assert "WPos:" in payloads[0]
        assert "MPos:" not in payloads[0]

    def test_status_report_mode_2(self) -> None:
        ctrl = GrblController(report_mode=2)
        ctrl.query_status()
        payloads = _drain_payloads(ctrl)
        assert "MPos:" in payloads[0]
        assert "WPos:" in payloads[0]


class TestFeedHoldResume:
    def test_feed_hold_from_run(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.feed_hold()
        assert ctrl.state == GrblState.HOLD

    def test_resume_from_hold(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.feed_hold()
        ctrl.cycle_resume()
        assert ctrl.state == GrblState.RUN


class TestSoftReset:
    def test_soft_reset_clears_state(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.soft_reset()
        assert ctrl.state == GrblState.IDLE
        types = _drain_types(ctrl)
        assert ResponseType.BANNER in types


class TestSystemCommands:
    def test_soft_limit_enters_alarm(self) -> None:
        ctrl = GrblController()
        ctrl.position.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        ctrl.execute(interpret("G0 X200"))
        ctrl.response_queue.drain()
        assert ctrl.state == GrblState.ALARM

    def test_dollar_x_unlocks_alarm(self) -> None:
        ctrl = GrblController()
        ctrl.position.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        ctrl.execute(interpret("G0 X200"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("$X"))
        assert ctrl.state == GrblState.IDLE

    def test_dollar_h_homes_and_returns_idle(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X50 Y50"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("$H"))
        assert ctrl.state == GrblState.IDLE
        assert ctrl.position.mpos.x == 0.0
        assert ctrl.position.mpos.y == 0.0

    def test_dollar_h_does_not_modify_wcs(self) -> None:
        ctrl = GrblController()
        from grblsim.position import SimPosition

        ctrl.position.set_wcs_offset("G54", SimPosition(10.0, 20.0, 30.0))
        ctrl.execute(interpret("$H"))
        ctrl.response_queue.drain()
        assert ctrl.position.work_position.x == -10.0

    def test_dollar_i_returns_build_info(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("$I"))
        payloads = _drain_payloads(ctrl)
        ver_lines = [p for p in payloads if p.startswith("[VER:")]
        opt_lines = [p for p in payloads if p.startswith("[OPT:")]
        assert len(ver_lines) == 1
        assert len(opt_lines) == 1
        assert payloads[-1] == "ok"

    def test_alarm_rejects_commands_with_error_9(self) -> None:
        ctrl = GrblController()
        ctrl.position.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        ctrl.execute(interpret("G0 X200"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 X10"))
        payloads = _drain_payloads(ctrl)
        assert payloads == ["error:9"]


class TestSoftLimits:
    def test_motion_exceeding_envelope_triggers_alarm(self) -> None:
        ctrl = GrblController()
        ctrl.position.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        ctrl.execute(interpret("G0 X200"))
        payloads = _drain_payloads(ctrl)
        assert any("ALARM:2" in p for p in payloads)
        assert ctrl.state == GrblState.ALARM

    def test_no_envelope_no_alarm(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X99999"))
        payloads = _drain_payloads(ctrl)
        assert payloads == ["ok"]
        assert ctrl.state != GrblState.ALARM

    def test_position_unchanged_on_soft_limit(self) -> None:
        ctrl = GrblController()
        ctrl.position.set_envelope(0.0, 100.0, 0.0, 100.0, -50.0, 0.0)
        ctrl.execute(interpret("G0 X50"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("$X"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 X200"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 50.0


class TestIncrementalMode:
    def test_g91_adds_to_current_position(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10 Y20"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G91"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 X5 Y-3"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 15.0
        assert ctrl.position.mpos.y == 17.0

    def test_g91_partial_axes(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10 Y20 Z-5"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G91"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 Z2"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 10.0
        assert ctrl.position.mpos.y == 20.0
        assert ctrl.position.mpos.z == -3.0

    def test_g90_restores_absolute(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G91"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G90"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G0 X50"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 50.0


class TestImplicitMotionMode:
    def test_bare_axis_words_use_modal_motion(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X10"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("X20 Y30"))
        assert _drain_payloads(ctrl) == ["ok"]
        assert ctrl.position.mpos.x == 20.0
        assert ctrl.position.mpos.y == 30.0

    def test_bare_axis_words_use_g1_modal(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G1 X10 F500"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("Y20"))
        assert _drain_payloads(ctrl) == ["ok"]
        assert ctrl.modal.motion_mode == "G1"
        assert ctrl.position.mpos.y == 20.0


class TestG28IntermediatePosition:
    def test_g28_moves_to_intermediate_then_home(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G28 X50 Y50"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 0.0
        assert ctrl.position.mpos.y == 0.0

    def test_g28_without_params_goes_directly_home(self) -> None:
        ctrl = GrblController()
        ctrl.execute(interpret("G0 X100 Y100"))
        ctrl.response_queue.drain()
        ctrl.execute(interpret("G28"))
        ctrl.response_queue.drain()
        assert ctrl.position.mpos.x == 0.0
        assert ctrl.position.mpos.y == 0.0
