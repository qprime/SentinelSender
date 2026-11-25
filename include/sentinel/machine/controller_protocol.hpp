#ifndef SENTINEL_MACHINE_CONTROLLER_PROTOCOL_HPP
#define SENTINEL_MACHINE_CONTROLLER_PROTOCOL_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace sentinel::machine {

enum class ControllerState : std::uint8_t {
    idle,
    run,
    hold,
    jog,
    alarm,
    door,
    home,
    check,
    sleep,
    unknown
};
enum class ControllerDialect : std::uint8_t { unknown, grbl_1_1, grblhal };

struct ReportedPosition {
    double x;
    double y;
    double z;
    std::optional<double> a;
};

struct BufferReport {
    std::size_t planner_blocks;
    std::size_t receive_bytes;
};

struct StatusReport {
    ControllerState state = ControllerState::unknown;
    std::string state_text;
    std::optional<unsigned> substate;
    std::optional<ReportedPosition> machine_position;
    std::optional<ReportedPosition> work_position;
    std::optional<ReportedPosition> work_offset;
    std::optional<BufferReport> free_buffer;
    std::string raw;
    bool probe_triggered = false;
};

struct ProbeReport {
    ReportedPosition machine;
    bool triggered = false;
};

struct Acknowledgment {
    std::optional<unsigned> error;
};

struct Alarm {
    unsigned code;
};

struct Startup {
    std::string text;
};

struct BuildInfo {
    std::string key;
    std::string value;
};

struct ControllerMessage {
    std::string text;
};

using ControllerReply =
    std::variant<Acknowledgment, StatusReport, Alarm, Startup, BuildInfo, ControllerMessage>;

struct ControllerCapabilities {
    ControllerDialect dialect = ControllerDialect::unknown;
    std::string version;
    std::string options;
    std::optional<BufferReport> advertised_buffer;
};

class ControllerFramer {
 public:
    [[nodiscard]] std::vector<ControllerReply> parse(std::string_view bytes);
    void reset();

 private:
    std::string frame_;
    bool discarding_ = false;
};

[[nodiscard]] std::optional<ProbeReport> parse_probe_report(std::string_view text);
[[nodiscard]] ControllerReply parse_controller_reply(std::string_view text);
void update_capabilities(ControllerCapabilities& capabilities, const BuildInfo& info);

}  // namespace sentinel::machine

#endif  // SENTINEL_MACHINE_CONTROLLER_PROTOCOL_HPP
