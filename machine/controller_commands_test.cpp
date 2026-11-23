#include "sentinel/machine/controller_commands.hpp"

#include <catch2/catch_test_macros.hpp>

namespace sentinel::machine {

TEST_CASE("Interactive commands use the GRBL jog grammar and leave modal settings explicit") {
    constexpr double kJogFeed = 240;
    const auto wire = encode_command(Jog{Axis::x, -2.5, kJogFeed});
    CHECK(wire == "$J=G91G21X-2.500000F240.000000");
    CHECK_FALSE(encode_command(Jog{Axis::all, 1, kJogFeed}).has_value());
    CHECK(encode_command(WorkZero{Axis::all}) == "G10L20P0X0Y0Z0");

    const auto modes = parse_modes("G0 G54 G17 G20 G91 G94 M5 M9 T0 F10 S0");
    constexpr double kFeedMm = 254;
    CHECK(modes.units == core::Units::inch);
    CHECK(modes.distance == core::DistanceMode::incremental);
    CHECK(modes.feed_mm_per_min == kFeedMm);
    CHECK(core::is_recovery_modal(modes));
}

}  // namespace sentinel::machine
