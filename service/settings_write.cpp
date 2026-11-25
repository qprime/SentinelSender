#include <algorithm>
#include <array>
#include <utility>

#include "machine_service.hpp"

namespace sentinel::service {
namespace {

constexpr std::string_view kGenmitsuId = "genmitsu-4040";
constexpr std::string_view kGenmitsuFirmware = "GD32 V2.1.20220827:";
constexpr unsigned kSoftLimits = 20;
constexpr auto kIdleDeadline = std::chrono::seconds{2};

constexpr auto kApprovedTravel = std::to_array<machine::WriteSetting>({
    {130, 435},
    {131, 400},
    {132, 75},
});

std::array<std::optional<double>, kApprovedTravel.size()> observed_travel_mm(
    const machine::SettingsObservation& report) {
    std::array<std::optional<double>, kApprovedTravel.size()> travel;
    std::ranges::transform(kApprovedTravel, travel.begin(), [&report](const auto& approved) {
        return report.value(approved.setting_id);
    });
    return travel;
}

}  // namespace

bool MachineService::supports_settings_write() const {
    return profile_.id == kGenmitsuId && profile_.controller == "grbl" &&
           capabilities_.dialect == machine::ControllerDialect::grbl_1_1 &&
           capabilities_.version == kGenmitsuFirmware;
}

Json MachineService::controller_settings_write(const Request& request, ClientId client) {
    constexpr auto command = Command::settings_write;
    using machine::ControllerState;
    using machine::SessionState;

    const bool identified = link_ == SessionState::ready || link_ == SessionState::suspended;
    if (profile_.id != kGenmitsuId || profile_.controller != "grbl" ||
        link_reason_ == machine::SessionReason::unsupported_firmware ||
        (identified && !supports_settings_write())) {
        return admission_error(
            command, {.outcome = "unavailable",
                      .reason = "settings writes require the supported Genmitsu lab controller",
                      .reason_code = "unsupported_controller"});
    }
    if (shutting_down_ || job_ || controller_operation_ || recovery_.active() ||
        settings_pending_ || settings_write_) {
        return admission_error(command, {.outcome = "rejected",
                                         .reason = "the machine is busy or shutting down",
                                         .reason_code = "busy"});
    }
    if (unresolved_setting_) {
        return admission_error(command,
                               {.outcome = "unavailable",
                                .reason = "controller settings are awaiting reconciliation",
                                .reason_code = "settings_unverified"});
    }
    const auto setting_id = request.arguments.at("setting_id").get<unsigned>();
    const auto requested = request.arguments.at("value").get<double>();
    const auto* const travel =
        std::ranges::find(kApprovedTravel, setting_id, &machine::WriteSetting::setting_id);
    if (setting_id != kSoftLimits && travel == kApprovedTravel.end()) {
        return admission_error(command, {.outcome = "rejected",
                                         .reason = "this GRBL setting is read-only in Sender",
                                         .reason_code = "unsupported_setting"});
    }
    const bool valid_value =
        setting_id == kSoftLimits ? requested == 0 || requested == 1 : requested == travel->value;
    if (!valid_value) {
        return admission_error(command, {.outcome = "rejected",
                                         .reason = "value is outside the supported setting values",
                                         .reason_code = "invalid_value"});
    }
    if (!usable_controller() || !fresh_status()) {
        return admission_error(command,
                               {.outcome = "unavailable",
                                .reason = "waiting for a fresh supported controller status",
                                .reason_code = "controller_unavailable"});
    }
    if (link_ != SessionState::ready || status_->report.state != ControllerState::idle ||
        needs_reset_) {
        return admission_error(command,
                               {.outcome = "rejected",
                                .reason = "settings writes require a ready Idle controller",
                                .reason_code = "busy"});
    }
    if (setting_id == kSoftLimits && requested == 1 && !homed_) {
        return admission_error(command, {.outcome = "rejected",
                                         .reason = "enabling soft limits requires a verified home",
                                         .reason_code = "home_required"});
    }

    auto result = accept(request, client);
    settings_write_ = SettingsWrite{.operation_id = result.at("operation_id").get<std::string>(),
                                    .command = {setting_id, static_cast<unsigned>(requested)},
                                    .epoch = epoch_,
                                    .previous = std::nullopt,
                                    .cancellation = {},
                                    .idle_deadline = {}};
    begin_settings_read(Clock::now(), true);
    return result;
}

void MachineService::observe_settings_write_report(SettingsWrite& write,
                                                   const machine::SettingsObservation& observed) {
    if (observed.epoch != write.epoch) {
        return;
    }
    const auto value = observed.value(write.command.setting_id);
    if (!value) {
        interrupt_settings_write(Outcome::failed,
                                 "controller settings report lacks the target value");
        return;
    }
    const bool enabling = write.command.setting_id == kSoftLimits && write.command.value == 1;
    if (write.phase == SettingsWritePhase::verifying) {
        const bool travel_changed = observed_travel_mm(observed) != write.previous_travel_mm;
        if (travel_changed) {
            invalidate_reference();
            status_.reset();
            next_poll_ = Clock::now();
        }
        if (*value != write.command.value) {
            finish_settings_write(Outcome::failed,
                                  "controller readback differs from the requested value", value);
        } else if (enabling && (!homed_ || !observed.homing_enabled.value_or(false))) {
            finish_settings_write(Outcome::failed,
                                  "soft limits were enabled but motion reference is unverified",
                                  value);
        } else {
            finish_settings_write(Outcome::completed, {}, value);
        }
        return;
    }
    if (write.phase != SettingsWritePhase::reading_previous) {
        return;
    }
    write.previous = value;
    write.previous_travel_mm = observed_travel_mm(observed);
    if (enabling && (!observed.homing_enabled.value_or(false) || !homed_ ||
                     !std::ranges::all_of(kApprovedTravel, [&observed](const auto& travel) {
                         return observed.value(travel.setting_id) == travel.value;
                     }))) {
        finish_settings_write(
            Outcome::failed, "enabling soft limits requires verified home and approved XYZ travel");
        return;
    }

    const auto now = Clock::now();
    write.phase = SettingsWritePhase::awaiting_idle;
    write.proof_after = next_status_;
    write.idle_deadline = now + kIdleDeadline;
    next_poll_ = now;
}

void MachineService::observe_settings_write_idle(const machine::StatusObservation& status) {
    if (!settings_write_ || settings_write_->phase != SettingsWritePhase::awaiting_idle ||
        status.epoch != settings_write_->epoch || !status.request ||
        status.request->value < settings_write_->proof_after) {
        return;
    }
    auto& write = *settings_write_;
    if (status.report.state != machine::ControllerState::idle || !fresh_status() ||
        link_ != machine::SessionState::ready ||
        (write.command.setting_id == kSoftLimits && write.command.value == 1 && !homed_)) {
        finish_settings_write(Outcome::failed, "controller state changed before settings dispatch");
        return;
    }
    write.phase = SettingsWritePhase::writing;
    session_.submit_settings_write(
        kSettingsWriteLine, write.command,
        {status.epoch, status.sequence, status.observed_at + kFreshStatus},
        write.cancellation.get_token());
}

void MachineService::on_settings_write_line(SettingsWrite& write, const machine::LineEvent& line) {
    using machine::LineResult;
    switch (line.result) {
        case LineResult::queued:
        case LineResult::transmitted:
        case LineResult::uncertain:
            // The link event supplies the reason when a dispatched write loses its reply.
            return;
        case LineResult::acknowledged:
            write.phase = SettingsWritePhase::verifying;
            begin_settings_read(Clock::now(), true);
            return;
        case LineResult::rejected:
            finish_settings_write(Outcome::failed,
                                  "controller rejected the settings write with error " +
                                      std::to_string(line.controller_error.value_or(0)));
            return;
        default:
            finish_settings_write(Outcome::unavailable,
                                  "controller did not dispatch the settings write");
            return;
    }
}

void MachineService::interrupt_settings_write(Outcome before_write, std::string reason) {
    if (!settings_write_) {
        return;
    }
    settings_write_->cancellation.request_stop();
    const auto phase = settings_write_->phase;
    const bool may_have_changed =
        phase == SettingsWritePhase::writing || phase == SettingsWritePhase::verifying;
    if (may_have_changed) {
        unresolved_setting_ = settings_write_->command.setting_id;
        invalidate_reference();
        status_.reset();
        next_poll_ = Clock::now();
    }
    finish_settings_write(may_have_changed ? Outcome::uncertain : before_write, std::move(reason));
}

void MachineService::finish_settings_write(Outcome outcome, std::string reason,
                                           std::optional<double> observed) {
    if (!settings_write_) {
        return;
    }
    const auto write = std::move(*settings_write_);
    settings_write_.reset();
    finish(write.operation_id, outcome, std::move(reason),
           {{"machine_id", profile_.id},
            {"epoch", write.epoch},
            {"setting_id", write.command.setting_id},
            {"previous", write.previous ? Json(*write.previous) : Json(nullptr)},
            {"requested", write.command.value},
            {"observed", observed ? Json(*observed) : Json(nullptr)}});
}

}  // namespace sentinel::service
