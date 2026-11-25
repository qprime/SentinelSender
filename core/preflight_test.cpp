#include "sentinel/core/preflight.hpp"

#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace sentinel::core {
namespace {

constexpr std::size_t kLineLimit = 79;
constexpr double kArcToleranceMm = 0.002;
constexpr double kReportErrorMm = 0.0005;
constexpr double kReportedZMm = -5;
constexpr Envelope kBounds{{0, 0, -10, {}}, {20, 20, 0, {}}};

std::optional<Failure> check(std::string_view text, Coordinates machine,
                             Coordinates offset = {5, 5, -5, {}}) {
    auto program = parse_program(text, kLineLimit);
    REQUIRE(std::holds_alternative<Program>(program));
    ModalState modes;
    apply_program_modes(modes, "G0G54G17G21G90G94M5");
    return check_program_travel(std::get<Program>(program),
                                {.machine = machine,
                                 .work_offset = offset,
                                 .modes = modes,
                                 .arc_tolerance_mm = kArcToleranceMm},
                                kBounds);
}

TEST_CASE("Managed preflight rejects an unreachable work-zero return before execution") {
    const auto parsed = parse_program("G0Z2\nG1X8Y5F60\n", kLineLimit);
    REQUIRE(std::holds_alternative<Program>(parsed));
    ModalState modes;
    apply_program_modes(modes, "G0G54G17G21G90G94M5");
    const PreflightStart start{.machine = {5, 5, -5, {}},
                               .work_offset = {-1, 5, -5, {}},
                               .modes = modes,
                               .steps_per_mm = {100, 100, 100}};
    const ManagedRunOptions options{ManagedRunKind::carve, {6, 0, 0, {}}, {.retract_z_mm = 3}};
    const auto checked = plan_managed_run(std::get<Program>(parsed), start, kBounds, options, {});
    REQUIRE(std::holds_alternative<Failure>(checked));
    CHECK(std::get<Failure>(checked).detail.starts_with("managed finish:"));
}

TEST_CASE("Generated paths reject step rounding through the installed limit") {
    constexpr TravelPrecision precision{{100, 100, 100}, 0.0005, kReportErrorMm};
    constexpr Envelope upper_bound{{0, 0, -20, {}}, {20, 20, -1.003, {}}};
    constexpr Envelope lower_bound{{0, 0, -1.997, {}}, {20, 20, 0, {}}};
    const Coordinates start{5, 5, -1.5, {}};
    const ClearanceMoveEvidence raise{ClearanceMoveKind::raise, {5, 5, -1.004, {}}, 60};
    CHECK(check_clearance_move(start, raise, upper_bound, precision));
    constexpr double kRoundedOutsideMm = 0.496;
    constexpr double kWithinLimitMm = 0.48;
    CHECK(check_probe_travel(start, kRoundedOutsideMm, lower_bound, precision));
    CHECK_FALSE(check_probe_travel(start, kWithinLimitMm, lower_bound, precision));
}

TEST_CASE("Travel preflight follows initial and programmed frame and distance modes") {
    const Coordinates start{5, 5, -5, {}};
    CHECK_FALSE(check("G91\nG0X2\nX-1\nG90G20\nG1Y.5F1\nG21\nM5\nM2\n", start));
    const auto failure = check("; setup\nG0 X1\n\n G91 X17\n", start);
    REQUIRE(failure);
    CHECK(failure.value_or(Failure{}).detail.find("source line 4: axis X") != std::string::npos);
    const auto first = check("G90G0X0\n", {-1, 5, -5, {}});
    REQUIRE(first);
    CHECK(first.value_or(Failure{}).detail.find("starting machine position: axis X") !=
          std::string::npos);
}

TEST_CASE("Travel preflight checks a directed arc's extrema, including full circles") {
    const Coordinates start{5, 5, -5, {}};
    CHECK_FALSE(check("G3 X0 Y12 I0 J6 F100\n", start));
    const auto outside = check("G2 X0 Y12 I0 J6 F100\n", start);
    REQUIRE(outside);
    CHECK(outside.value_or(Failure{}).detail.find(
              "axis X outside the verified machine envelope during arc sweep") !=
          std::string::npos);
    const auto circle = check("G2 X0 Y0 I0 J6 F100\n", start);
    REQUIRE(circle);
    CHECK(circle.value_or(Failure{}).detail.find("during arc sweep") != std::string::npos);
    CHECK(check("G17G2 X0 Y4 Z1 I0 J2 F100\n", start));
    CHECK_FALSE(check("G18G3 X0 Z4 I0 K2 F100\n", start));
    CHECK_FALSE(check("G19G2 Y4 Z0 J2 K0 F100\n", start));
}

TEST_CASE("Travel preflight rejects unsupported and ambiguous blocks on their source line") {
    const Coordinates start{5, 5, -5, {}};
    for (const auto* text : {"G53G0X1", "G55", "G92X0", "G28", "G2X1Y1R5", "G0G1X1", "G0X1X2",
                             "G4P1X2", "G1A0", "G0X1E-1"}) {
        CAPTURE(text);
        const auto failure = check(std::string{"(comment)\n\n"} + text + '\n', start);
        REQUIRE(failure);
        CHECK(failure.value_or(Failure{}).detail.starts_with("source line 3:"));
    }
    CHECK_FALSE(check("G54G40G94\nG4P5\nG0X1\nM2\n", start));
    CHECK(check("M2\nG0X1\n", start));
}

PreflightStart reported_start(double x_mm = 0) {
    ModalState modes;
    apply_program_modes(modes, "G0G54G17G21G90G94M5");
    return {.machine = {x_mm, 0, kReportedZMm, {}},
            .work_offset = {0, 0, kReportedZMm, {}},
            .modes = modes,
            .position_uncertainty_mm = kReportErrorMm,
            .offset_uncertainty_mm = kReportErrorMm,
            .arc_tolerance_mm = kArcToleranceMm};
}

TEST_CASE("Travel preflight accounts for accumulated controller roundoff") {
    constexpr int moves_to_limit = 1000;
    const Envelope bounds{{-0.1, -5, -10, {}}, {10, 5, 0, {}}};
    std::string text{"G91\n"};
    for (int line = 0; line < moves_to_limit; ++line) {
        text += "G0X0.01\n";
    }
    const auto parsed = parse_program(text, kLineLimit);
    const auto failure = check_program_travel(std::get<Program>(parsed), reported_start(), bounds);
    REQUIRE(failure);
    CHECK(failure.value_or(Failure{}).detail.starts_with("source line 1001: axis X"));
}

TEST_CASE("Travel preflight accounts for rounded absolute targets and starting coordinates") {
    const Envelope bounds{{0, -5, -10, {}}, {10, 5, 0, {}}};
    const auto absolute = parse_program("G0X10\n", kLineLimit);
    const auto target_failure =
        check_program_travel(std::get<Program>(absolute), reported_start(1), bounds);
    CHECK(target_failure.value_or(Failure{}).detail.starts_with("source line 1: axis X"));
    constexpr double beyond_report_resolution = 2500;
    constexpr double test_steps_per_mm = 100;
    auto start = reported_start(bounds.maximum.x_mm);
    start.steps_per_mm = {beyond_report_resolution, test_steps_per_mm, test_steps_per_mm};
    const auto y_only = parse_program("G0Y1\n", kLineLimit);
    const auto failure = check_program_travel(std::get<Program>(y_only), start, bounds);
    CHECK(failure.value_or(Failure{}).detail.starts_with("starting machine position: axis X"));
    start.machine.x_mm = 0;
    start.steps_per_mm.front() = test_steps_per_mm;
    CHECK_FALSE(check_program_travel(std::get<Program>(y_only), start, bounds));
}

TEST_CASE("Travel preflight bounds uncertain and coarse arc interpolation") {
    auto start = reported_start();
    const Envelope near_start{{-0.1, -5, -10, {}}, {10, 5, 0, {}}};
    const auto partial = parse_program("G3X0Y0.0001I-1J0F100\n", kLineLimit);
    const auto wrapped = check_program_travel(std::get<Program>(partial), start, near_start);
    CHECK(wrapped.value_or(Failure{}).detail ==
          "source line 1: axis X outside the verified machine envelope during arc sweep");

    constexpr double coarse_tolerance = 10;
    start.arc_tolerance_mm = coarse_tolerance;
    const Envelope circle_bounds{{-20.5, -15, -10, {}}, {5, 15, 0, {}}};
    const auto circle = parse_program("G3X0Y0I-10J0F100\n", kLineLimit);
    const auto failed = check_program_travel(std::get<Program>(circle), start, circle_bounds);
    CHECK(failed.value_or(Failure{}).detail ==
          "source line 1: cannot verify arc interpolation at the controller's arc tolerance ($12)");

    constexpr double tolerance_overflowing_segment_count = 0.00000001;
    start.arc_tolerance_mm = tolerance_overflowing_segment_count;
    const auto overflow = check_program_travel(std::get<Program>(circle), start, circle_bounds);
    CHECK(overflow.value_or(Failure{}).detail == failed.value_or(Failure{}).detail);
}

}  // namespace
}  // namespace sentinel::core
