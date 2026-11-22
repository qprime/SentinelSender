#include <cerrno>
#include <cstdlib>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

#include "sentinel/io/journal.hpp"

namespace sentinel::io {
namespace {

core::Failure system_failure(std::string message) {
    return {std::move(message), std::error_code(errno, std::generic_category())};
}

int sync_descriptor(int descriptor) {
    auto result = ::fsync(descriptor);
    while (result < 0 && errno == EINTR) {
        result = ::fsync(descriptor);
    }
    return result;
}

WriteResult write_bytes(int descriptor, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto written = ::write(descriptor, bytes.data(), bytes.size());
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return system_failure("write journal temporary file");
        }
        bytes.remove_prefix(static_cast<std::size_t>(written));
    }
    if (sync_descriptor(descriptor) != 0) {
        return system_failure("sync journal temporary file");
    }
    return std::nullopt;
}

}  // namespace

WriteResult sync_journal_directory(const std::filesystem::path& directory) {
    // POSIX open is variadic even when O_CREAT is absent.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const auto descriptor = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        return system_failure("open journal directory for sync");
    }
    WriteResult error;
    if (sync_descriptor(descriptor) != 0) {
        error = system_failure("sync journal directory");
    }
    if (::close(descriptor) != 0 && !error) {
        error = system_failure("close journal directory");
    }
    return error;
}

WriteResult publish_file(const std::filesystem::path& path, std::string_view bytes) {
    auto temporary = (path.parent_path() / ".sender-write-XXXXXX").string();
    const auto descriptor = ::mkstemp(temporary.data());
    if (descriptor < 0) {
        return system_failure("create journal temporary file");
    }
    auto failure = write_bytes(descriptor, bytes);
    if (::close(descriptor) != 0 && !failure) {
        failure = system_failure("close journal temporary file");
    }
    std::error_code filesystem_error;
    if (!failure) {
        std::filesystem::rename(temporary, path, filesystem_error);
        if (!filesystem_error) {
            return sync_journal_directory(path.parent_path());
        }
        failure = core::Failure{"publish journal file", filesystem_error};
    }
    std::filesystem::remove(temporary, filesystem_error);
    return failure;
}

}  // namespace sentinel::io
