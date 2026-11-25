#include <utility>

#include "machine_service.hpp"
#include "sentinel/machine/power_policy.hpp"

namespace sentinel::service {
namespace {

constexpr std::size_t kMaximumPendingPowerRecords = 32;

}  // namespace

void MachineService::start_power_monitor() {
    if (!monitor_ || !power_writer_) {
        return;
    }
    const auto accepted =
        power_writer_->try_previous_outage(profile_.id, [this](const auto& result) {
            if (const auto* outage = std::get_if<std::optional<core::PreviousOutage>>(&result)) {
                if (*outage) {
                    power_status_.blocks_motion = true;
                    power_run_ = outage->value().run_id;
                }
            } else {
                power_journal_error(std::get<core::Failure>(result).detail);
            }
            if (monitor_) {
                monitor_->start();
            }
        });
    if (!accepted) {
        power_journal_error("could not read the last recorded outage");
        monitor_->start();
    }
}

void MachineService::on_power_sample(const core::Result<core::UpsReading>& reading) {
    if (!settings_.power) {
        return;
    }
    const bool was_blocked = power_status_.blocks_motion;
    const auto events = machine::apply_power_reading(power_status_, *settings_.power, reading);
    if (!was_blocked && power_status_.blocks_motion) {
        interrupt_for_power();
    }
    for (const auto event : events) {
        publish_power(event);
    }
    update_job();
}

void MachineService::interrupt_for_power() {
    invalidate_reference();
    power_run_ = run_operation_;
    interrupt_work_xy("UPS power interruption cancelled G54 XY setup");
    if (const auto recovery = recovery_.run()) {
        power_run_ = recovery->run_id;
        fail_recovery("UPS power interruption cancelled checkpoint recovery");
        return;
    }
    if (job_) {
        if (managed_motion_) {
            cancel_managed_motion();
            session_.send_realtime(machine::RealtimeCommand::jog_cancel);
        }
        needs_reset_ = true;
        job_->interrupt_power(Clock::now());
        return;
    }
    if (!controller_operation_) {
        return;
    }
    const auto command = controller_operation_->command;
    if (command == Command::probe_z) {
        fail_probe(Outcome::interrupted, "UPS power interruption cancelled Z probe");
    } else if (command == Command::run) {
        power_run_ = controller_operation_->operation_id;
        fail_prepared("UPS power interruption prevented job transmission");
    } else if (command == Command::jog) {
        needs_reset_ = true;
        cancel_jog();
    } else if (command == Command::home) {
        needs_reset_ = true;
        session_.send_realtime(machine::RealtimeCommand::hold);
        complete_controller(Outcome::interrupted,
                            "UPS power interruption; homing outcome is unverified");
    }
}

void MachineService::publish_power(core::PowerEvent event) {
    auto payload = power_snapshot();
    payload["event"] = core::name(event);
    payload["run_id"] = power_run_.empty() ? Json(nullptr) : Json(power_run_);
    publish("power", payload);
    if (power_records_.size() >= kMaximumPendingPowerRecords) {
        power_journal_error("power event journal queue is full");
        return;
    }
    power_records_.push_back(
        {event, std::chrono::system_clock::now(), profile_.id, power_run_, power_status_});
    flush_power_journal();
}

void MachineService::flush_power_journal() {
    if (!power_writer_ || power_writing_ || power_records_.empty()) {
        return;
    }
    auto record = std::move(power_records_.front());
    power_records_.pop_front();
    power_writing_ =
        power_writer_->try_append_power(std::move(record), [this](const io::WriteResult& failure) {
            power_writing_ = false;
            if (failure) {
                power_journal_error(failure->detail);
            }
            flush_power_journal();
        });
    if (!power_writing_) {
        power_journal_error("power event journal worker is unavailable");
    }
}

void MachineService::power_journal_error(std::string reason) {
    if (reason != power_journal_error_) {
        power_journal_error_ = std::move(reason);
        publish("power_journal_error", power_snapshot());
    }
}

bool MachineService::power_allows_motion() const {
    return !monitor_ ||
           (power_status_.health == core::MonitorHealth::available && !power_status_.blocks_motion);
}

Json MachineService::power_snapshot() const {
    const auto& status = power_status_;
    const auto health = monitor_ ? core::name(status.health) : "disabled";
    Json reading = nullptr;
    if (status.last_reading) {
        const auto& latest = *status.last_reading;
        const auto runtime = latest.runtime ? Json(latest.runtime->count()) : Json(nullptr);
        const auto charge = latest.charge_percent ? Json(*latest.charge_percent) : Json(nullptr);
        reading = {{"supply", core::name(latest.supply)},
                   {"runtime_seconds", runtime},
                   {"charge_percent", charge},
                   {"low_battery", latest.low_battery},
                   {"forced_shutdown", latest.forced_shutdown}};
    }
    return {{"monitor_health", health},
            {"blocks_motion", status.blocks_motion},
            {"level", status.level ? Json(core::name(*status.level)) : Json(nullptr)},
            {"allows_new_motion", power_allows_motion()},
            {"reading", std::move(reading)},
            {"error", status.error},
            {"journal_error", power_journal_error_},
            {"affected_run_id", power_run_.empty() ? Json(nullptr) : Json(power_run_)}};
}

}  // namespace sentinel::service
