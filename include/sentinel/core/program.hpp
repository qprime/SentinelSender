#ifndef SENTINEL_CORE_PROGRAM_HPP
#define SENTINEL_CORE_PROGRAM_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include "sentinel/core/power.hpp"

namespace sentinel::core {

struct Failure {
    std::string detail;
    std::error_code error;
};

template <typename Value>
using Result = std::variant<Value, Failure>;

enum class Units : std::uint8_t { mm, inch };
enum class DistanceMode : std::uint8_t { absolute, incremental };
enum class MotionMode : std::uint8_t { rapid, linear, clockwise, counterclockwise };
enum class Plane : std::uint8_t { xy, zx, yz };
enum class Spindle : std::uint8_t { off, clockwise, counterclockwise };

struct ModalState {
    std::optional<Units> units;
    std::optional<DistanceMode> distance;
    std::optional<MotionMode> motion;
    std::optional<Plane> plane;
    std::optional<int> work_system;
    std::optional<double> feed_mm_per_min;
    std::optional<double> spindle_rpm;
    std::optional<Spindle> spindle;
    bool supported = true;
    bool feed_per_minute = false;

    bool operator==(const ModalState&) const = default;
};

struct Coordinates {
    double x_mm = 0;
    double y_mm = 0;
    double z_mm = 0;
    std::optional<double> a;
};

struct PositionFrames {
    std::optional<Coordinates> machine;
    std::optional<Coordinates> work;
    std::optional<Coordinates> offset;
    bool verified = false;
};

struct ExtendedCoordinates {
    double x = 0;
    double y = 0;
    double z = 0;
    std::optional<double> a;
};

[[nodiscard]] Coordinates normalize_coordinates(const ExtendedCoordinates& positions, Units units);
[[nodiscard]] PositionFrames resolve_frames(PositionFrames observed, bool setup_verified);
[[nodiscard]] bool is_recovery_modal(const ModalState& state);

struct ProgramLine {
    std::size_t source_line;
    std::string text;
};

struct Program {
    std::vector<ProgramLine> lines;
    std::map<std::size_t, std::string> wire_overrides;
};

[[nodiscard]] Result<Program> parse_program(std::string_view bytes, std::size_t line_limit);
void apply_program_modes(ModalState& state, std::string_view line);

struct Envelope {
    Coordinates minimum;
    Coordinates maximum;
};

struct SoftResume {
    double feed_percent = 0;
    double distance_mm = 0;
};

struct RecoverySettings {
    double clearance_z_mm = 0;
    double traverse_feed_mm_per_min = 0;
    double approach_feed_mm_per_min = 0;
    double tolerance_mm = 0;
    std::chrono::milliseconds spindle_warmup{};
    std::optional<SoftResume> soft = std::nullopt;
    std::optional<double> spindle_off_min_z_mm = std::nullopt;
};

struct ManagedRunSettings {
    static constexpr double kDefaultRetractMm = 10;
    static constexpr double kDefaultTraverseMmPerMin = 300;
    static constexpr double kDefaultApproachMmPerMin = 60;

    double retract_z_mm = kDefaultRetractMm;
    double traverse_feed_mm_per_min = kDefaultTraverseMmPerMin;
    double approach_feed_mm_per_min = kDefaultApproachMmPerMin;
};

enum class ManagedRunKind : std::uint8_t { marker, carve };

struct ManagedRunOptions {
    ManagedRunKind kind = ManagedRunKind::marker;
    Coordinates entry_work;
    ManagedRunSettings settings;
};

enum class ClearanceMoveKind : std::uint8_t { raise, traverse, approach };

struct ClearanceMoveEvidence {
    ClearanceMoveKind kind = ClearanceMoveKind::raise;
    Coordinates target_machine;
    double feed_mm_per_min = 0;
    std::optional<Coordinates> confirmed_machine = std::nullopt;
};

struct ManagedRunEvidence {
    ManagedRunOptions options;
    Coordinates work_offset;
    Coordinates program_end_machine;
    std::vector<ClearanceMoveEvidence> entry;
    std::vector<ClearanceMoveEvidence> finish;
};

struct MachineProfile {
    std::string id;
    std::string name;
    std::string controller;
    std::optional<std::filesystem::path> port;
    unsigned baud = 0;
    std::optional<Envelope> envelope;
    bool envelope_verified = false;
    std::optional<RecoverySettings> recovery = std::nullopt;
    ManagedRunSettings managed_run{};
};

struct JobSettings {
    static constexpr std::chrono::seconds kDefaultCheckpointInterval{300};
    static constexpr std::size_t kDefaultRetention = 8;
    static constexpr std::size_t kDefaultProgramBytes = std::size_t{512} * 1024 * 1024;

    std::filesystem::path journal_root;
    std::filesystem::path machine_profile;
    std::chrono::seconds checkpoint_interval{kDefaultCheckpointInterval};
    std::size_t retained_records = kDefaultRetention;
    std::size_t maximum_program_bytes = kDefaultProgramBytes;
    std::optional<NutSettings> power;
};

struct PreparedJob {
    std::string id;
    std::filesystem::path source;
    std::filesystem::path staged;
    std::string file_hash;
    Program program;
};

enum class JobState : std::uint8_t {
    running,
    draining,
    hold_requested,
    held,
    resuming,
    stopping,
    power_interrupting,
    finishing,
    finalizing,
    completed,
    stopped,
    aborted,
    interrupted,
    failed,
    uncertain
};

struct JobProgress {
    std::size_t transmitted = 0;
    std::size_t accepted = 0;
    std::size_t completed = 0;
    std::size_t source_line = 0;
};

struct JobSnapshot {
    JobState state = JobState::running;
    JobProgress progress;
    std::string reason;
    std::optional<PowerHold> power_hold = std::nullopt;
};

struct JobRecord {
    JobSnapshot snapshot;
    std::uint64_t epoch = 0;
    PositionFrames position;
    ModalState modes;
    bool resume_eligible = false;
    bool terminal = false;
    std::optional<ManagedRunEvidence> managed = std::nullopt;
};

[[nodiscard]] std::string_view job_status(JobState state);

}  // namespace sentinel::core

#endif  // SENTINEL_CORE_PROGRAM_HPP
