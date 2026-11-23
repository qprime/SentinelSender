#include "sentinel/core/recovery.hpp"

#include <catch2/catch_test_macros.hpp>

namespace sentinel::core {
namespace {

constexpr auto kLineLimit = 79U;

ReplayStart saved_start(std::string_view block) {
    ModalState modes;
    apply_program_modes(modes, block);
    return {1, {}, modes};
}

TEST_CASE("Soft recovery counts the length of an inch arc and retains the whole arc block",
          "[recovery]") {
    // The first cutting move after the rapid is a half-circle of radius one inch (~79.8 mm).
    auto parsed = parse_program("G0X0\nG0X1\nG3X-1Y0I-1J0F20\nG1X0\nM30\n", kLineLimit);
    auto& program = std::get<Program>(parsed);
    const auto start = saved_start("G20G90G17G94G54M3S8000G1F20");
    REQUIRE_FALSE(prepare_replay(program, start, SoftResume{40, 75}, kLineLimit).has_value());
    CHECK(!program.wire_overrides.contains(1));
    CHECK(program.lines.at(2).text == "G3X-1Y0I-1J0F20");
    CHECK(program.wire_overrides.at(2) == "G3X-1Y0I-1J0F8.000000");
    CHECK(program.wire_overrides.at(3) == "G1X0F20.000000");
    CHECK(!program.wire_overrides.contains(program.lines.size() - 1));
}

TEST_CASE("Soft recovery measures incremental inch lines and metric arcs", "[recovery]") {
    auto inches = parse_program("G0X0\nG1X0.5\nX0.5\nX0.1\n", kLineLimit);
    auto& inch_program = std::get<Program>(inches);
    REQUIRE_FALSE(prepare_replay(inch_program, saved_start("G20G91G17G94G54M5G1F20"),
                                 SoftResume{50, 15}, kLineLimit)
                      .has_value());
    CHECK(inch_program.wire_overrides.at(1) == "G1X0.5F10.000000");
    CHECK(inch_program.wire_overrides.at(2) == "X0.5F10.000000");
    CHECK(inch_program.wire_overrides.at(3) == "X0.1F20.000000");

    auto metric = parse_program("G0X0\nG2X2Y0I1J0\nG1X3\nG1X4\n", kLineLimit);
    auto& metric_program = std::get<Program>(metric);
    REQUIRE_FALSE(prepare_replay(metric_program, saved_start("G21G90G17G94G54M5G1F90"),
                                 SoftResume{50, 3}, kLineLimit)
                      .has_value());
    CHECK(metric_program.wire_overrides.at(1) == "G2X2Y0I1J0F45.000000");
    CHECK(metric_program.wire_overrides.at(2) == "G1X3F90.000000");
    CHECK_FALSE(metric_program.wire_overrides.contains(3));
}

TEST_CASE("Checkpoint replay restores implicit motion and rejects unsupported causal blocks",
          "[recovery]") {
    const auto start = saved_start("G21G91G17G94G54M3S8000G3F120");
    auto parsed = parse_program("G0X0\nX2Y0I1J0\nG1X3\n", kLineLimit);
    auto& program = std::get<Program>(parsed);
    REQUIRE_FALSE(prepare_replay(program, start, std::nullopt, kLineLimit).has_value());
    CHECK(program.wire_overrides.at(1) == "G3X2Y0I1J0");
    CHECK(program.lines.at(1).text == "X2Y0I1J0");
    auto unsafe = parse_program("G0X0\nG55G1X1\n", kLineLimit);
    CHECK(prepare_replay(std::get<Program>(unsafe), start, std::nullopt, kLineLimit).has_value());
    auto helical = parse_program("G0X0\nG2X2Y0Z-1I1J0\n", kLineLimit);
    CHECK(prepare_replay(std::get<Program>(helical), start, SoftResume{50, 10}, kLineLimit)
              .has_value());
}

}  // namespace
}  // namespace sentinel::core
