#include "sentinel/core/program.hpp"

#include <catch2/catch_test_macros.hpp>

namespace sentinel::core {
namespace {

constexpr std::size_t kLineLimit = 79;

TEST_CASE("G-code preparation preserves physical line numbers and wire text") {
    const auto result = parse_program(
        "\xEF\xBB\xBF; relief\r\n\r\n g21 (metric) g90\r\n g1 x3 ; move\n", kLineLimit);
    const auto program = std::get<Program>(result);
    REQUIRE(program.lines.size() == 2);
    CHECK(program.lines.at(0).source_line == 3);
    CHECK(program.lines.at(0).text == "G21G90");
    CHECK(program.lines.at(1).source_line == 4);
    CHECK(program.lines.at(1).text == "G1X3");
    CHECK(std::holds_alternative<Failure>(parse_program("G1 X1?\n", kLineLimit)));
    CHECK(std::holds_alternative<Failure>(parse_program("G1 (unterminated\n", kLineLimit)));
    CHECK(std::holds_alternative<Failure>(parse_program("G1X123", 4)));
}

TEST_CASE("Linear coordinates and feeds are normalized while rotary values are preserved") {
    constexpr auto kInchesInMillimeters = 25.4;
    constexpr auto kWorkAngle = 60.0;
    constexpr auto kFeedInMillimeters = 254.0;
    const auto machine = normalize_coordinates({2, 1, 0, 90}, Units::inch);
    const auto offset = normalize_coordinates({1, 1, 0, 30}, Units::inch);
    const auto frames = resolve_frames({machine, std::nullopt, offset, false}, true);
    CHECK(frames.verified);
    CHECK(frames.work.value_or(Coordinates{}).x_mm == kInchesInMillimeters);
    CHECK(frames.work.value_or(Coordinates{}).a == kWorkAngle);
    const auto unverified = resolve_frames({machine, std::nullopt, offset, false}, false);
    CHECK_FALSE(unverified.verified);
    CHECK_FALSE(unverified.work.has_value());
    CHECK_FALSE(resolve_frames({machine, std::nullopt, std::nullopt, false}, true).verified);

    ModalState modes;
    apply_program_modes(modes, "G20G90G17G94G54G01F10S12000M3");
    CHECK(modes.feed_mm_per_min == kFeedInMillimeters);
    CHECK(is_recovery_modal(modes));
    apply_program_modes(modes, "G1Z1A90");
    CHECK_FALSE(is_recovery_modal(modes));
}

}  // namespace
}  // namespace sentinel::core
