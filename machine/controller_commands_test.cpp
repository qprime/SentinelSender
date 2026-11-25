#include "sentinel/machine/controller_commands.hpp"

#include <catch2/catch_test_macros.hpp>

namespace sentinel::machine {

TEST_CASE("Interactive commands use the GRBL jog grammar and leave modal settings explicit") {
    constexpr double kJogFeed = 240;
    const auto wire = encode_command(Jog{Axis::x, -2.5, kJogFeed});
    CHECK(wire == "$J=G91G21X-2.500000F240.000000");
    CHECK_FALSE(encode_command(Jog{Axis::all, 1, kJogFeed}).has_value());
    CHECK(encode_command(WorkZero{Axis::all}) == "G10L20P0X0Y0Z0");

    const auto modes = parse_modes(
        {.words = "G0 G54 G17 G20 G91 G94 M5 M9 T0 F10 S0", .firmware = "1.1f.20170801:"});
    constexpr double kFeedMm = 254;
    CHECK(modes.units == core::Units::inch);
    CHECK(modes.distance == core::DistanceMode::incremental);
    CHECK(modes.feed_mm_per_min == kFeedMm);
    CHECK(core::is_recovery_modal(modes));
}

TEST_CASE("Work XY restore encodes a stationary G54 write in the active units") {
    constexpr double kOneInchMm = 25.4;
    const SetWorkXy metric{-kOneInchMm, kOneInchMm, core::Units::mm};
    const SetWorkXy inch{-kOneInchMm, kOneInchMm, core::Units::inch};
    CHECK(encode_command(metric) == "G21G10L20P1X-25.400000Y25.400000");
    CHECK(encode_command(inch) == "G20G10L20P1X-1.000000Y1.000000");
    CHECK(requires_idle_proof(metric));
    CHECK_FALSE(controller_allows(metric, ControllerState::run));
}

TEST_CASE("Only the observed GD32 report slot accepts an omitted program-flow number") {
    constexpr auto kFirmware = "GD32 V2.1.20220827:";
    constexpr auto kReport = "G0 G54 G17 G21 G90 G94 M5 M M9 T0 F0 S0";
    const auto modes = parse_modes({.words = kReport, .firmware = kFirmware});
    CHECK(core::is_recovery_modal(modes));
    CHECK(modes.spindle == core::Spindle::off);
    CHECK(modes.work_system == 54);
    CHECK_FALSE(
        core::is_recovery_modal(parse_modes({.words = kReport, .firmware = "1.1f.20170801:"})));
    CHECK_FALSE(
        core::is_recovery_modal(parse_modes({.words = kReport, .firmware = "GD32 V2.1.other:"})));
    for (const auto* report :
         {"G0 G54 G17 G21 G90 G94 M M9 T0 F0 S0", "G0 G54 G17 G21 G90 G94 M5 M M M9 T0 F0 S0",
          "G0 G54 G17 G21 G90 G94 M5 M9 M T0 F0 S0",
          "G0 G54 G17 G21 G90 G94 M5 M M9 G43.1 T0 F0 S0",
          "G0 G54 G17 G21 G90 G94 M3 M5 M M9 T0 F0 S0", "G0 G54 G17 G21 G90 G94 M5M5 M M9 T0 F0 S0",
          "G0 G54 G17 G21 G90 G94 M0 M5 M M9 T0 F0 S0"}) {
        CHECK_FALSE(core::is_recovery_modal(parse_modes({.words = report, .firmware = kFirmware})));
    }
    auto program_modes = modes;
    core::apply_program_modes(program_modes, "M");
    CHECK_FALSE(core::is_recovery_modal(program_modes));
}

}  // namespace sentinel::machine
