#include "sentinel/machine/controller_protocol.hpp"

#include <string>
#include <variant>

#include <catch2/catch_test_macros.hpp>

namespace sentinel::machine {

TEST_CASE("Fragmented and combined GRBL replies retain the fourth axis") {
    ControllerFramer framer;
    CHECK(framer.parse("<Idle|MPos:0.000,-20.000,").empty());
    const auto replies =
        framer.parse("20.000,0.000|Bf:35,254|WCO:-192.583,-159.325,-43.923,0.000>\r\nok\r\n");
    REQUIRE(replies.size() == 2);
    const auto& report = std::get<StatusReport>(replies.front());
    REQUIRE(report.machine_position);
    constexpr double captured_y = -20.0;
    CHECK(report.machine_position.value_or(ReportedPosition{}).y == captured_y);
    CHECK(report.machine_position.value_or(ReportedPosition{}).a == 0.0);
    REQUIRE(report.work_offset);
    CHECK(report.work_offset.value_or(ReportedPosition{}).a == 0.0);
    REQUIRE(report.free_buffer);
    constexpr std::size_t captured_receive_bytes = 254;
    CHECK(report.free_buffer.value_or(BufferReport{}).receive_bytes == captured_receive_bytes);
    CHECK_FALSE(std::get<Acknowledgment>(replies.back()).error);
}

TEST_CASE("Hold substates and missing positions are preserved") {
    const auto reply = parse_controller_reply("<Hold:1|WPos:0,2,3|WCO:0,1,invalid>");
    const auto& report = std::get<StatusReport>(reply);
    CHECK(report.state == ControllerState::hold);
    CHECK(report.substate == 1);
    CHECK_FALSE(report.machine_position);
    CHECK_FALSE(report.work_offset);
    REQUIRE(report.work_position);
    CHECK_FALSE(report.work_position.value_or(ReportedPosition{}).a);
}

TEST_CASE("An overlong reply is dropped up to the next delimiter") {
    ControllerFramer framer;
    constexpr std::size_t excessive_length = 8192;
    const auto replies = framer.parse(std::string(excessive_length, 'x') + "ok\nok\n");
    REQUIRE(replies.size() == 2);
    CHECK(std::holds_alternative<ControllerMessage>(replies.front()));
    CHECK(std::holds_alternative<Acknowledgment>(replies.back()));
}

TEST_CASE("Build information identifies Genmitsu and grblHAL independently of buffer reports") {
    ControllerCapabilities capabilities;
    update_capabilities(capabilities,
                        std::get<BuildInfo>(parse_controller_reply("[VER:GD32 V2.1.20220827:]")));
    update_capabilities(capabilities,
                        std::get<BuildInfo>(parse_controller_reply("[OPT:VZL,35,254]")));
    CHECK(capabilities.dialect == ControllerDialect::grbl_1_1);
    constexpr std::size_t captured_receive_bytes = 254;
    REQUIRE(capabilities.advertised_buffer);
    CHECK(capabilities.advertised_buffer.value_or(BufferReport{}).receive_bytes ==
          captured_receive_bytes);
    update_capabilities(capabilities, BuildInfo{"FIRMWARE", "grblHAL"});
    CHECK(capabilities.dialect == ControllerDialect::grblhal);
}

}  // namespace sentinel::machine
