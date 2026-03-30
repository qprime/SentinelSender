from sentinel.executor.grbl import GrblConnection, Position


class TestParseStatus:
    def test_both_mpos_and_wpos(self) -> None:
        response = "<Idle|MPos:1.000,2.000,-3.000|WPos:0.500,1.500,-3.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Idle"
        assert status.machine_position == Position(1.0, 2.0, -3.0)
        assert status.work_position == Position(0.5, 1.5, -3.0)

    def test_mpos_only(self) -> None:
        response = "<Idle|MPos:10.000,20.000,-5.000|Bf:15,128|Ln:0>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Idle"
        assert status.machine_position == Position(10.0, 20.0, -5.0)
        assert status.work_position is None

    def test_wpos_only(self) -> None:
        response = "<Run|WPos:5.000,10.000,-2.000|Bf:15,128|Ln:42>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Run"
        assert status.machine_position is None
        assert status.work_position == Position(5.0, 10.0, -2.0)

    def test_no_position_fields(self) -> None:
        response = "<Idle|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is None

    def test_malformed_response(self) -> None:
        status = GrblConnection._parse_status("not a status")
        assert status is None

    def test_empty_response(self) -> None:
        status = GrblConnection._parse_status("")
        assert status is None

    def test_hold_state(self) -> None:
        response = "<Hold|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Hold"

    def test_negative_positions(self) -> None:
        response = "<Idle|MPos:-100.500,-200.750,-50.250|WPos:-50.500,-100.750,-50.250>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.machine_position == Position(-100.5, -200.75, -50.25)
        assert status.work_position == Position(-50.5, -100.75, -50.25)

    def test_alarm_state(self) -> None:
        response = "<Alarm|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Alarm"

    def test_hold_substate_zero(self) -> None:
        response = "<Hold:0|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Hold:0"

    def test_hold_substate_one(self) -> None:
        response = "<Hold:1|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Hold:1"

    def test_door_substate(self) -> None:
        response = "<Door:0|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Door:0"

    def test_state_without_substate_still_works(self) -> None:
        response = "<Run|MPos:0.000,0.000,0.000|Bf:15,128>"
        status = GrblConnection._parse_status(response)
        assert status is not None
        assert status.state == "Run"
