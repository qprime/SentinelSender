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

#include "sentinel/core/recovery.hpp"

namespace sentinel::io {

using WriteResult = std::optional<core::Failure>;
using FilePublisher = std::function<WriteResult(const std::filesystem::path&, std::string_view)>;

[[nodiscard]] WriteResult publish_file(const std::filesystem::path& path, std::string_view bytes);

struct SavedCheckpoint {
    std::size_t sequence = 0;
    core::JobRecord record;
    std::size_t next_source_line = 0;
};

struct JournalInspection {
    std::string job_id;
    std::string status;
    std::string file_hash;
    std::filesystem::path staged;
    std::vector<SavedCheckpoint> checkpoints;
};

struct RecoverySelection {
    std::size_t checkpoint = 0;
    std::size_t line_limit = 0;
    std::optional<core::SoftResume> soft;
};

struct RecoveryCandidate {
    std::string source_run;
    std::string file_hash;
    SavedCheckpoint chosen;
    std::size_t total_lines = 0;
    std::size_t last_source_line = 0;
    std::optional<core::SoftResume> soft;
};

struct RecoveryOrigin {
    RecoveryCandidate candidate;
    std::string plan_id;
    std::string setup_approval;
};

class Journal {
 public:
    explicit Journal(core::JobSettings settings, FilePublisher publisher = publish_file);
    [[nodiscard]] core::Result<core::PreparedJob> prepare(std::string run_id,
                                                          const std::filesystem::path& source,
                                                          std::size_t line_limit);
    [[nodiscard]] core::Result<core::PreparedJob> prepare_recovery(std::string run_id,
                                                                   const RecoveryOrigin& origin,
                                                                   std::size_t line_limit);
    [[nodiscard]] core::Result<RecoveryCandidate> assess(std::string_view run_id,
                                                         const RecoverySelection& selection) const;
    [[nodiscard]] WriteResult approve_spindle(std::string_view operation_id);
    [[nodiscard]] WriteResult record_managed_plan(const core::ManagedRunEvidence& plan);
    [[nodiscard]] WriteResult append(const core::JobRecord& record);
    [[nodiscard]] WriteResult append_power(const core::PowerRecord& record) const;
    [[nodiscard]] core::Result<std::optional<core::PreviousOutage>> previous_outage(
        std::string_view machine_id) const;
    [[nodiscard]] core::Result<JournalInspection> inspect(std::string_view run_id) const;

 private:
    struct TerminalPublication {
        std::string name;
        std::optional<std::string> record;
        std::string metadata;
    };

    struct VerifiedJournal {
        JournalInspection journal;
        core::Program program;
    };

    [[nodiscard]] core::Result<VerifiedJournal> inspect_verified(std::string_view run_id) const;
    [[nodiscard]] core::Result<core::PreparedJob> publish_prepared(
        std::string run_id, const std::filesystem::path& source, const std::string& hash,
        std::string_view bytes, core::Program program, const RecoveryOrigin* origin);
    [[nodiscard]] core::Result<core::PreparedJob> prepare_impl(std::string run_id,
                                                               const std::filesystem::path& source,
                                                               std::size_t line_limit,
                                                               const RecoveryOrigin* origin);
    [[nodiscard]] WriteResult settle_terminal();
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
    std::optional<TerminalPublication> pending_terminal_;
};

// One operation may be outstanding. A failed reservation performs no disk I/O.
class JournalWorker {
 public:
    using RecoveryHandler = std::function<void(core::Result<RecoveryCandidate>)>;
    using PrepareHandler = std::function<void(core::Result<core::PreparedJob>)>;
    using WriteHandler = std::function<void(WriteResult)>;
    using OutageHandler = std::function<void(core::Result<std::optional<core::PreviousOutage>>)>;
    using InspectHandler = std::function<void(core::Result<JournalInspection>)>;

    JournalWorker(const boost::asio::any_io_executor& callbacks, core::JobSettings settings,
                  FilePublisher publisher = publish_file);
    ~JournalWorker();

    JournalWorker(const JournalWorker&) = delete;
    JournalWorker& operator=(const JournalWorker&) = delete;
    JournalWorker(JournalWorker&&) = delete;
    JournalWorker& operator=(JournalWorker&&) = delete;

    [[nodiscard]] bool try_prepare(std::string run_id, std::filesystem::path source,
                                   std::size_t line_limit, PrepareHandler handler);
    [[nodiscard]] bool try_prepare_recovery(std::string run_id, RecoveryOrigin origin,
                                            std::size_t line_limit, PrepareHandler handler);
    [[nodiscard]] bool try_assess(std::string run_id, RecoverySelection selection,
                                  RecoveryHandler handler);
    [[nodiscard]] bool try_approve_spindle(std::string operation_id, WriteHandler handler);
    [[nodiscard]] bool try_record_managed_plan(core::ManagedRunEvidence plan, WriteHandler handler);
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
