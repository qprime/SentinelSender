#ifndef SENTINEL_IO_JOB_CONFIG_HPP
#define SENTINEL_IO_JOB_CONFIG_HPP

#include <filesystem>

#include "sentinel/core/program.hpp"

namespace sentinel::io {

[[nodiscard]] core::Result<core::JobSettings> load_job_settings(const std::filesystem::path& path);
[[nodiscard]] core::Result<core::MachineProfile> load_machine_profile(
    const std::filesystem::path& path);

}  // namespace sentinel::io

#endif  // SENTINEL_IO_JOB_CONFIG_HPP
