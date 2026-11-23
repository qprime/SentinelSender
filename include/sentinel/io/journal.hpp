#ifndef SENTINEL_IO_JOURNAL_HPP
#define SENTINEL_IO_JOURNAL_HPP

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <boost/asio/any_io_executor.hpp>

#include "sentinel/core/program.hpp"

namespace sentinel::io {

using WriteResult = std::optional<core::Failure>;
using FilePublisher = std::function<WriteResult(const std::filesystem::path&, std::string_view)>;

[[nodiscard]] WriteResult publish_file(const std::filesystem::path& path, std::string_view bytes);

struct SavedCheckpoint {
    std::size_t sequence = 0;
    core::JobRecord record;
};

struct JournalInspection {
    std::string job_id;
    std::string status;
    std::string file_hash;
    std::filesystem::path staged;
    std::vector<SavedCheckpoint> checkpoints;
};

class Journal {
 public:
    explicit Journal(core::JobSettings settings, FilePublisher publisher = publish_file);
    [[nodiscard]] core::Result<core::PreparedJob> prepare(std::string run_id,
                                                          const std::filesystem::path& source,
                                                          std::size_t line_limit);
    [[nodiscard]] WriteResult append(const core::JobRecord& record);
    [[nodiscard]] WriteResult append_power(const core::PowerRecord& record) const;
    [[nodiscard]] core::Result<std::optional<core::PreviousOutage>> previous_outage(
        std::string_view machine_id) const;
    [[nodiscard]] core::Result<JournalInspection> inspect(std::string_view run_id) const;

 private:
    [[nodiscard]] core::Result<core::PreparedJob> publish_prepared(
        std::string run_id, const std::filesystem::path& source, const std::string& hash,
        std::string_view bytes, core::Program program);
    void rotate() const;
    [[nodiscard]] core::Result<core::Program> load_staged(const JournalInspection& result) const;
    core::JobSettings settings_;
    FilePublisher publish_;
    std::filesystem::path directory_;
    std::string id_;
    std::string file_hash_;
    std::string metadata_;
    std::string latest_checkpoint_;
    std::size_t total_lines_ = 0;
    std::size_t sequence_ = 0;
    bool terminal_ = false;
};

// One operation may be outstanding. A failed reservation performs no disk I/O.
class JournalWorker {
 public:
    using PrepareHandler = std::function<void(core::Result<core::PreparedJob>)>;
    using WriteHandler = std::function<void(WriteResult)>;
    using OutageHandler = std::function<void(core::Result<std::optional<core::PreviousOutage>>)>;
    using InspectHandler = std::function<void(core::Result<JournalInspection>)>;

    JournalWorker(const boost::asio::any_io_executor& callbacks, core::JobSettings settings);
    ~JournalWorker();

    JournalWorker(const JournalWorker&) = delete;
    JournalWorker& operator=(const JournalWorker&) = delete;
    JournalWorker(JournalWorker&&) = delete;
    JournalWorker& operator=(JournalWorker&&) = delete;

    [[nodiscard]] bool try_prepare(std::string run_id, std::filesystem::path source,
                                   std::size_t line_limit, PrepareHandler handler);
    [[nodiscard]] bool try_append(core::JobRecord record, WriteHandler handler);
    [[nodiscard]] bool try_append_power(core::PowerRecord record, WriteHandler handler);
    [[nodiscard]] bool try_previous_outage(std::string machine_id, OutageHandler handler);
    [[nodiscard]] bool try_inspect(std::string run_id, InspectHandler handler);

 private:
    class State;
    std::unique_ptr<State> state_;
};

}  // namespace sentinel::io

#endif  // SENTINEL_IO_JOURNAL_HPP
