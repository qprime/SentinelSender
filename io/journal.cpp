#include "sentinel/io/journal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include <mbedtls/sha256.h>
#include <nlohmann/json.hpp>

namespace sentinel::io {

WriteResult sync_journal_directory(const std::filesystem::path& directory);

namespace {

using Json = nlohmann::json;
using core::Failure;
using std::filesystem::path;
constexpr auto kSchema = 1;
constexpr auto kSequenceWidth = std::numeric_limits<std::size_t>::digits10 + 1;
constexpr std::size_t kDigestBytes = 32;
constexpr std::size_t kTimestampBytes = 32;
constexpr int kByteHexDigits = 2;
constexpr std::size_t kJsonBytes = std::size_t{64} * 1024;
constexpr std::size_t kMaximumIdLength = 128;
constexpr std::size_t kPowerRecords = 128;
constexpr std::size_t kPowerHistoryBytes = std::size_t{1024} * 1024;
constexpr std::string_view kRecordPrefix = "checkpoint_";
constexpr std::string_view kRecordSuffix = ".json";
constexpr std::string_view kMetadata = "job.json";
constexpr std::string_view kPowerHistory = "power-events.json";
constexpr std::string_view kStagedProgram = "program.nc";

bool valid_id(std::string_view run_id) {
    return !run_id.empty() && run_id.size() <= kMaximumIdLength &&
           run_id.find_first_not_of(
               "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
               std::string_view::npos;
}

std::string timestamp(
    std::chrono::system_clock::time_point when = std::chrono::system_clock::now()) {
    const auto time = std::chrono::system_clock::to_time_t(when);
    std::tm utc{};
    std::array<char, kTimestampBytes> buffer{};
    if (::gmtime_r(&time, &utc) == nullptr ||
        std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) {
        return {};
    }
    return buffer.data();
}

core::Result<std::string> read_file(const path& file, std::size_t maximum) {
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) {
        return Failure{"read file size: " + file.string(), error};
    }
    if (size > maximum || !std::in_range<std::streamsize>(size)) {
        return Failure{"file exceeds size limit: " + file.string(), {}};
    }
    std::ifstream input(file, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(size)) ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) {
        return Failure{"read complete file: " + file.string(), {}};
    }
    return bytes;
}

core::Result<std::string> hash_program(std::string_view bytes) {
    std::array<unsigned char, kDigestBytes> digest{};
    // Mbed TLS takes the exact bytes of the source through an unsigned char pointer.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto* input = reinterpret_cast<const unsigned char*>(bytes.data());
    if (mbedtls_sha256(input, bytes.size(), digest.data(), 0) != 0) {
        return Failure{"hash staged program", {}};
    }
    std::ostringstream hex;
    hex << "sha256:" << std::hex << std::setfill('0');
    for (const auto byte : digest) {
        hex << std::setw(kByteHexDigits) << static_cast<unsigned>(byte);
    }
    return hex.str();
}

std::string filename(std::size_t sequence) {
    std::ostringstream name;
    name << kRecordPrefix << std::setfill('0') << std::setw(kSequenceWidth) << sequence
         << kRecordSuffix;
    return name.str();
}

std::optional<std::size_t> record_number(std::string_view name) {
    if (!name.starts_with(kRecordPrefix) || !name.ends_with(kRecordSuffix)) {
        return std::nullopt;
    }
    name.remove_prefix(kRecordPrefix.size());
    name.remove_suffix(kRecordSuffix.size());
    std::size_t number = 0;
    const auto* end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end || number == 0) {
        return std::nullopt;
    }
    return number;
}

using RecordFiles = std::vector<std::pair<std::size_t, path>>;

core::Result<RecordFiles> record_files(const path& directory) {
    std::error_code error;
    RecordFiles records;
    auto next = std::filesystem::directory_iterator(directory, error);
    const auto end = std::filesystem::directory_iterator();
    while (!error && next != end) {
        const auto& file = *next;
        const auto sequence = record_number(file.path().filename().string());
        if (sequence && std::filesystem::is_regular_file(file.symlink_status(error))) {
            records.emplace_back(*sequence, file.path());
        }
        if (!error) {
            next.increment(error);
        }
    }
    if (error) {
        return Failure{"list journal records", error};
    }
    std::ranges::sort(records, std::greater<>{}, &RecordFiles::value_type::first);
    return records;
}

WriteResult ensure_directory(const path& directory) {
    std::error_code error;
    if (std::filesystem::is_directory(directory, error)) {
        return std::nullopt;
    }
    if (directory == directory.parent_path() || directory.parent_path().empty()) {
        return Failure{"cannot create journal root", error};
    }
    if (auto failure = ensure_directory(directory.parent_path())) {
        return failure;
    }
    std::filesystem::create_directory(directory, error);
    if (error) {
        return Failure{"create journal root", error};
    }
    return sync_journal_directory(directory.parent_path());
}

template <typename Value>
Json optional_json(const std::optional<Value>& value) {
    return value ? Json(*value) : Json(nullptr);
}

Json coordinates_json(const std::optional<core::Coordinates>& coordinates) {
    if (!coordinates) {
        return nullptr;
    }
    return {{"x_mm", coordinates->x_mm},
            {"y_mm", coordinates->y_mm},
            {"z_mm", coordinates->z_mm},
            {"a", optional_json(coordinates->a)}};
}

Json position_json(const core::PositionFrames& position) {
    return {{"verified", position.verified},
            {"machine", coordinates_json(position.machine)},
            {"work", coordinates_json(position.work)},
            {"offset", coordinates_json(position.offset)}};
}

std::string_view clearance_move_name(core::ClearanceMoveKind kind) {
    switch (kind) {
        case core::ClearanceMoveKind::raise:
            return "raise";
        case core::ClearanceMoveKind::traverse:
            return "traverse";
        case core::ClearanceMoveKind::approach:
            return "approach";
    }
    return "unknown";
}

Json clearance_moves_json(const std::vector<core::ClearanceMoveEvidence>& moves) {
    auto result = Json::array();
    for (const auto& move : moves) {
        result.push_back({{"kind", clearance_move_name(move.kind)},
                          {"target_machine", coordinates_json(move.target_machine)},
                          {"feed_mm_per_min", move.feed_mm_per_min},
                          {"confirmed_machine", coordinates_json(move.confirmed_machine)}});
    }
    return result;
}

Json managed_json(const core::ManagedRunEvidence& run) {
    const auto& options = run.options;
    return {{"kind", options.kind == core::ManagedRunKind::marker ? "marker" : "carve"},
            {"entry_work", coordinates_json(options.entry_work)},
            {"retract_z_mm", options.settings.retract_z_mm},
            {"work_offset", coordinates_json(run.work_offset)},
            {"program_end_machine", coordinates_json(run.program_end_machine)},
            {"entry_moves", clearance_moves_json(run.entry)},
            {"finish_moves", clearance_moves_json(run.finish)}};
}

Json modes_json(const core::ModalState& modes) {
    return {{"units", optional_json(modes.units)},
            {"distance", optional_json(modes.distance)},
            {"motion", optional_json(modes.motion)},
            {"plane", optional_json(modes.plane)},
            {"work_system", optional_json(modes.work_system)},
            {"feed_mm_per_min", optional_json(modes.feed_mm_per_min)},
            {"spindle_rpm", optional_json(modes.spindle_rpm)},
            {"spindle", optional_json(modes.spindle)},
            {"supported", modes.supported},
            {"feed_per_minute", modes.feed_per_minute}};
}

Json read_json(const path& file) {
    auto result = read_file(file, kJsonBytes);
    if (const auto* bytes = std::get_if<std::string>(&result)) {
        return Json::parse(*bytes, nullptr, false);
    }
    return nullptr;
}

template <typename Value>
std::optional<Value> read_optional(const Json& value, std::string_view field) {
    const auto& item = value.at(field);
    return item.is_null() ? std::nullopt : std::optional<Value>{item.get<Value>()};
}

std::size_t read_count(const Json& value, std::string_view field) {
    const auto& item = value.at(field);
    if (!item.is_number_unsigned()) {
        throw std::invalid_argument("invalid journal counter");
    }
    return item.get<std::size_t>();
}

template <typename Enum>
std::optional<Enum> read_enum(const Json& value, std::string_view field) {
    if (value.at(field).is_null()) {
        return std::nullopt;
    }
    const auto count = read_count(value, field);
    if (!std::in_range<std::underlying_type_t<Enum>>(count)) {
        throw std::invalid_argument("invalid journal mode");
    }
    return static_cast<Enum>(count);
}

std::optional<core::Coordinates> read_coordinates(const Json& item) {
    if (item.is_null()) {
        return std::nullopt;
    }
    return core::Coordinates{item.at("x_mm").get<double>(), item.at("y_mm").get<double>(),
                             item.at("z_mm").get<double>(), read_optional<double>(item, "a")};
}

core::PositionFrames read_position(const Json& data) {
    if (!data.at("verified").get<bool>()) {
        return {};
    }
    return core::resolve_frames(
        {read_coordinates(data.at("machine")), read_coordinates(data.at("work")),
         read_coordinates(data.at("offset")), false},
        true);
}

core::ModalState read_modes(const Json& data) {
    return {read_enum<core::Units>(data, "units"),
            read_enum<core::DistanceMode>(data, "distance"),
            read_enum<core::MotionMode>(data, "motion"),
            read_enum<core::Plane>(data, "plane"),
            read_optional<int>(data, "work_system"),
            read_optional<double>(data, "feed_mm_per_min"),
            read_optional<double>(data, "spindle_rpm"),
            read_enum<core::Spindle>(data, "spindle"),
            data.at("supported").get<bool>(),
            data.at("feed_per_minute").get<bool>()};
}

bool valid_progress(const core::JobProgress& progress, std::size_t total) {
    return progress.completed <= progress.accepted && progress.accepted <= progress.transmitted &&
           progress.transmitted <= total &&
           ((progress.completed == 0) == (progress.source_line == 0));
}

bool recoverable_boundary(const core::JobProgress& progress, std::size_t total) {
    return progress.completed != 0 && progress.completed < total &&
           progress.completed == progress.accepted && progress.accepted == progress.transmitted;
}

std::optional<SavedCheckpoint> read_checkpoint(const RecordFiles::value_type& file,
                                               const JournalInspection& job,
                                               const core::Program& program) {
    try {
        const auto data = read_json(file.second);
        if (!data.is_object() || data.at("schema_version") != kSchema ||
            data.at("job_id") != job.job_id || data.at("file_hash") != job.file_hash ||
            read_count(data, "sequence") != file.first || !data.at("resume_eligible").get<bool>() ||
            data.at("terminal").get<bool>() || data.at("status") != "running") {
            return std::nullopt;
        }
        const core::JobProgress progress{
            read_count(data, "transmitted_lines"), read_count(data, "line_number"),
            read_count(data, "completed_lines"), read_count(data, "source_line")};
        const auto epoch = read_count(data, "epoch");
        const auto total = program.lines.size();
        const auto position = read_position(data.at("position"));
        const auto modes = read_modes(data.at("modes"));
        if (!recoverable_boundary(progress, total) || epoch == 0 ||
            program.lines.at(progress.completed - 1).source_line != progress.source_line ||
            !position.verified || !core::is_recovery_modal(modes)) {
            return std::nullopt;
        }
        return SavedCheckpoint{
            file.first,
            {{core::JobState::draining, progress, {}}, epoch, position, modes, true, false},
            program.lines.at(progress.completed).source_line};
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

Json make_record(const core::JobRecord& record, std::string_view run_id, std::string_view hash,
                 std::size_t sequence, std::string_view now) {
    const auto& progress = record.snapshot.progress;
    Json result{
        {"schema_version", kSchema},
        {"job_id", run_id},
        {"file_hash", hash},
        {"sequence", sequence},
        {"timestamp", now},
        {"epoch", record.epoch},
        {"event", record.snapshot.state == core::JobState::held ? "pause" : "checkpoint"},
        {"status", core::job_status(record.snapshot.state)},
        {"reason", record.snapshot.reason},
        {"power_hold", record.snapshot.power_hold ? Json(core::name(*record.snapshot.power_hold))
                                                  : Json(nullptr)},
        {"transmitted_lines", progress.transmitted},
        {"line_number", progress.accepted},
        {"completed_lines", progress.completed},
        {"source_line", progress.source_line},
        {"position", position_json(record.position)},
        {"modes", modes_json(record.modes)},
        {"resume_eligible", record.resume_eligible},
        {"terminal", record.terminal}};
    if (record.managed) {
        result["managed_run"] = managed_json(*record.managed);
    }
    return result;
}

Json power_reading(const std::optional<core::UpsReading>& reading) {
    if (!reading) {
        return nullptr;
    }
    const auto runtime = reading->runtime ? Json(reading->runtime->count()) : Json(nullptr);
    return {{"supply", core::name(reading->supply)},
            {"runtime_seconds", runtime},
            {"charge_percent", optional_json(reading->charge_percent)},
            {"low_battery", reading->low_battery},
            {"forced_shutdown", reading->forced_shutdown}};
}

Json power_json(const core::PowerRecord& record) {
    const auto& status = record.status;
    return {{"schema_version", kSchema},
            {"timestamp", timestamp(record.observed_at)},
            {"machine_id", record.machine_id},
            {"run_id", record.run_id.empty() ? Json(nullptr) : Json(record.run_id)},
            {"event", core::name(record.event)},
            {"monitor_health", core::name(status.health)},
            {"blocks_motion", status.blocks_motion},
            {"reading", power_reading(status.last_reading)},
            {"level", status.level ? Json(core::name(*status.level)) : Json(nullptr)},
            {"error", status.error}};
}

core::Result<Json> read_power_history(const path& file) {
    std::error_code error;
    const auto exists = std::filesystem::exists(file, error);
    if (error) {
        return Failure{"inspect power journal", error};
    }
    if (!exists) {
        return Json::array();
    }
    const auto read = read_file(file, kPowerHistoryBytes);
    if (const auto* bytes = std::get_if<std::string>(&read)) {
        auto history = Json::parse(*bytes, nullptr, false);
        if (!history.is_array() || history.size() > kPowerRecords) {
            return Failure{"invalid power journal history", {}};
        }
        return history;
    }
    return std::get<Failure>(read);
}

}  // namespace

Journal::Journal(core::JobSettings settings, FilePublisher publisher)
    : settings_(std::move(settings)), publish_(std::move(publisher)) {}

core::Result<core::PreparedJob> Journal::prepare(std::string run_id, const path& source,
                                                 std::size_t line_limit) {
    return prepare_impl(std::move(run_id), source, line_limit, nullptr);
}

core::Result<core::PreparedJob> Journal::prepare_recovery(std::string run_id,
                                                          const RecoveryOrigin& origin,
                                                          std::size_t line_limit) {
    if (!valid_id(origin.candidate.source_run)) {
        return Failure{"invalid recovery source run", {}};
    }
    return prepare_impl(std::move(run_id),
                        settings_.journal_root / origin.candidate.source_run / kStagedProgram,
                        line_limit, &origin);
}

core::Result<core::PreparedJob> Journal::prepare_impl(std::string run_id, const path& source,
                                                      std::size_t line_limit,
                                                      const RecoveryOrigin* origin) {
    if (auto failure = settle_terminal()) {
        return *failure;
    }
    if (!valid_id(run_id) || settings_.journal_root.empty() || settings_.retained_records == 0 ||
        (!id_.empty() && !terminal_)) {
        return Failure{"invalid journal settings, run ID, or active run", {}};
    }
    auto read = read_file(source, settings_.maximum_program_bytes);
    const auto* bytes = std::get_if<std::string>(&read);
    if (bytes == nullptr) {
        return std::get<Failure>(std::move(read));
    }
    auto hashed = hash_program(*bytes);
    const auto* hash = std::get_if<std::string>(&hashed);
    if (hash == nullptr) {
        return std::get<Failure>(std::move(hashed));
    }
    if (origin != nullptr && *hash != origin->candidate.file_hash) {
        return Failure{"staged program identity mismatch", {}};
    }
    auto parsed = core::parse_program(*bytes, line_limit);
    if (auto* failure = std::get_if<Failure>(&parsed)) {
        return std::move(*failure);
    }
    auto program = std::get<core::Program>(std::move(parsed));
    if (origin != nullptr) {
        const auto& record = origin->candidate.chosen.record;
        if (!record.position.work) {
            return Failure{"recovery checkpoint is missing its work position", {}};
        }
        const core::ReplayStart start{record.snapshot.progress.completed, *record.position.work,
                                      record.modes};
        if (auto failure =
                core::prepare_replay(program, start, origin->candidate.soft, line_limit)) {
            return *failure;
        }
    }
    return publish_prepared(std::move(run_id), source, *hash, *bytes, std::move(program), origin);
}

core::Result<core::PreparedJob> Journal::publish_prepared(std::string run_id, const path& source,
                                                          const std::string& hash,
                                                          std::string_view bytes,
                                                          core::Program program,
                                                          const RecoveryOrigin* origin) {
    std::error_code error;
    const auto root = std::filesystem::absolute(settings_.journal_root, error).lexically_normal();
    if (error) {
        return Failure{"resolve journal root", error};
    }
    const auto original = std::filesystem::absolute(source, error);
    if (error) {
        return Failure{"resolve program path", error};
    }
    if (auto failure = ensure_directory(root)) {
        return *failure;
    }
    const auto directory = root / run_id;
    if (!std::filesystem::create_directory(directory, error)) {
        return Failure{"create new run directory", error};
    }
    if (auto failure = sync_journal_directory(root)) {
        return *failure;
    }
    const auto staged = directory / kStagedProgram;
    if (auto failure = publish_(staged, bytes)) {
        return *failure;
    }
    const auto started = timestamp();
    if (started.empty()) {
        return Failure{"format journal creation time", {}};
    }
    Json metadata{{"schema_version", kSchema},
                  {"job_id", run_id},
                  {"file_hash", hash},
                  {"file_path", original.string()},
                  {"staged_program", kStagedProgram},
                  {"total_lines", program.lines.size()},
                  {"started_at", started},
                  {"status", "running"},
                  {"last_checkpoint", nullptr},
                  {"latest_record", nullptr}};
    if (origin != nullptr) {
        const auto& candidate = origin->candidate;
        const auto& soft = candidate.soft;
        metadata["recovery"] = {{"source_run", candidate.source_run},
                                {"checkpoint", candidate.chosen.sequence},
                                {"next_source_line", candidate.chosen.next_source_line},
                                {"plan_id", origin->plan_id},
                                {"setup_approval", origin->setup_approval},
                                {"reposition_approval", run_id},
                                {"spindle_approval", nullptr},
                                {"soft", soft ? Json{{"feed_percent", soft->feed_percent},
                                                     {"distance_mm", soft->distance_mm}}
                                              : Json(nullptr)}};
    }
    const auto serialized = metadata.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (auto failure = publish_(directory / kMetadata, serialized)) {
        return *failure;
    }
    directory_ = directory;
    id_ = run_id;
    file_hash_ = hash;
    total_lines_ = program.lines.size();
    metadata_ = serialized;
    sequence_ = 0;
    latest_checkpoint_.clear();
    terminal_ = false;
    return core::PreparedJob{std::move(run_id), original, staged, hash, std::move(program)};
}

WriteResult Journal::approve_spindle(std::string_view operation_id) {
    if (id_.empty() || terminal_ || pending_terminal_ || !valid_id(operation_id)) {
        return Failure{"invalid spindle approval or recovery run", {}};
    }
    auto metadata = Json::parse(metadata_);
    if (!metadata.contains("recovery") ||
        !metadata.at("recovery").at("spindle_approval").is_null()) {
        return Failure{"recovery requires a single spindle approval", {}};
    }
    metadata["recovery"]["spindle_approval"] = {{"operation_id", operation_id},
                                                {"timestamp", timestamp()}};
    auto serialized = metadata.dump();
    if (auto failure = publish_(directory_ / kMetadata, serialized)) {
        return failure;
    }
    metadata_ = std::move(serialized);
    return std::nullopt;
}

WriteResult Journal::record_managed_plan(const core::ManagedRunEvidence& plan) {
    if (id_.empty() || terminal_ || pending_terminal_ || sequence_ != 0) {
        return Failure{"managed run plan must precede execution", {}};
    }
    auto metadata = Json::parse(metadata_);
    metadata["managed_run"] = managed_json(plan);
    auto serialized = metadata.dump();
    if (auto failure = publish_(directory_ / kMetadata, serialized)) {
        return failure;
    }
    metadata_ = std::move(serialized);
    return std::nullopt;
}

WriteResult Journal::append(const core::JobRecord& record) {
    if (id_.empty() || terminal_ || pending_terminal_ || record.epoch == 0 ||
        !valid_progress(record.snapshot.progress, total_lines_) ||
        sequence_ == std::numeric_limits<std::size_t>::max()) {
        return Failure{"invalid journal progress or run", {}};
    }
    const auto now = timestamp();
    if (now.empty()) {
        return Failure{"format journal record time", {}};
    }
    if (record.resume_eligible &&
        (record.terminal || record.snapshot.state != core::JobState::draining ||
         !recoverable_boundary(record.snapshot.progress, total_lines_) ||
         !record.position.verified || !core::is_recovery_modal(record.modes))) {
        return Failure{"recoverable record lacks boundary evidence", {}};
    }
    const auto sequence = ++sequence_;
    const auto name = filename(sequence);
    const auto content = make_record(record, id_, file_hash_, sequence, now);
    auto serialized = content.dump(-1, ' ', false, Json::error_handler_t::replace);
    auto metadata = Json::parse(metadata_);
    const auto checkpoint = record.resume_eligible ? name : latest_checkpoint_;
    metadata["last_checkpoint"] = checkpoint.empty() ? Json(nullptr) : Json(checkpoint);
    metadata["latest_record"] = name;
    const auto state = record.snapshot.state;
    metadata["status"] =
        record.terminal || state == core::JobState::held ? core::job_status(state) : "running";
    if (record.terminal) {
        pending_terminal_ = TerminalPublication{name, std::move(serialized), metadata.dump()};
        return settle_terminal();
    }
    if (auto failure = publish_(directory_ / name, serialized)) {
        return failure;
    }
    if (auto failure = publish_(directory_ / kMetadata, metadata.dump())) {
        return failure;
    }
    latest_checkpoint_ = checkpoint;
    rotate();
    return std::nullopt;
}

WriteResult Journal::settle_terminal() {
    if (!pending_terminal_) {
        return std::nullopt;
    }
    auto& publication = *pending_terminal_;
    if (publication.record) {
        if (auto failure = publish_(directory_ / publication.name, *publication.record)) {
            return failure;
        }
        // Keep the numbered record immutable if its metadata publication fails.
        publication.record.reset();
    }
    if (auto failure = publish_(directory_ / kMetadata, publication.metadata)) {
        return failure;
    }
    terminal_ = true;
    pending_terminal_.reset();
    rotate();
    return std::nullopt;
}

WriteResult Journal::append_power(const core::PowerRecord& record) const {
    std::error_code error;
    const auto root = std::filesystem::absolute(settings_.journal_root, error);
    if (error) {
        return Failure{"resolve power journal root", error};
    }
    if (auto failure = ensure_directory(root)) {
        return failure;
    }
    const auto file = root / kPowerHistory;
    auto previous = read_power_history(file);
    if (auto* history = std::get_if<Json>(&previous)) {
        if (history->size() == kPowerRecords) {
            history->erase(history->begin());
        }
        history->push_back(power_json(record));
        return publish_(file, history->dump(-1, ' ', false, Json::error_handler_t::replace));
    }
    return std::get<Failure>(std::move(previous));
}

core::Result<std::optional<core::PreviousOutage>> Journal::previous_outage(
    std::string_view machine_id) const {
    const auto history = read_power_history(settings_.journal_root / kPowerHistory);
    const auto* records = std::get_if<Json>(&history);
    if (records == nullptr) {
        return std::get<Failure>(history);
    }
    for (auto entry = records->rbegin(); entry != records->rend(); ++entry) {
        if (!entry->is_object() || entry->value("machine_id", "") != machine_id) {
            continue;
        }
        if (!entry->value("blocks_motion", false)) {
            break;
        }
        const auto run = entry->find("run_id");
        const auto run_id = run != entry->end() && run->is_string() ? run->get<std::string>() : "";
        return std::optional<core::PreviousOutage>{{run_id}};
    }
    return std::nullopt;
}

void Journal::rotate() const {
    const auto listed = record_files(directory_);
    const auto* records = std::get_if<RecordFiles>(&listed);
    if (records == nullptr) {
        return;
    }
    bool removed = false;
    for (std::size_t index = settings_.retained_records; index < records->size(); ++index) {
        const auto& file = records->at(index).second;
        if (file.filename() != latest_checkpoint_) {
            std::error_code error;
            removed = std::filesystem::remove(file, error) || removed;
        }
    }
    if (removed) {
        // A cleanup failure can retain extra records. Publication already succeeded.
        static_cast<void>(sync_journal_directory(directory_));
    }
}

core::Result<JournalInspection> Journal::inspect(std::string_view run_id) const {
    auto verified = inspect_verified(run_id);
    if (auto* result = std::get_if<VerifiedJournal>(&verified)) {
        return std::move(result->journal);
    }
    return std::get<Failure>(std::move(verified));
}

core::Result<Journal::VerifiedJournal> Journal::inspect_verified(std::string_view run_id) const {
    if (!valid_id(run_id) || settings_.journal_root.empty()) {
        return Failure{"invalid journal settings or run ID", {}};
    }
    const auto directory = settings_.journal_root / run_id;
    try {
        const auto metadata = read_json(directory / kMetadata);
        if (!metadata.is_object() || metadata.at("schema_version") != kSchema ||
            metadata.at("job_id") != run_id) {
            return Failure{"missing or unsupported journal metadata", {}};
        }
        JournalInspection result{std::string(run_id),
                                 metadata.at("status").get<std::string>(),
                                 metadata.at("file_hash").get<std::string>(),
                                 directory / kStagedProgram,
                                 {}};
        auto staged = load_staged(result);
        auto* program = std::get_if<core::Program>(&staged);
        if (program == nullptr) {
            return std::get<Failure>(std::move(staged));
        }
        if (program->lines.size() != read_count(metadata, "total_lines")) {
            return Failure{"staged program line count mismatch", {}};
        }
        const auto listed = record_files(directory);
        const auto* files = std::get_if<RecordFiles>(&listed);
        if (files == nullptr) {
            return std::get<Failure>(listed);
        }
        for (const auto& file : *files) {
            if (auto checkpoint = read_checkpoint(file, result, *program)) {
                result.checkpoints.push_back(*checkpoint);
            }
        }
        if (!result.checkpoints.empty()) {
            if (auto failure = sync_journal_directory(directory)) {
                return *failure;
            }
        }
        return VerifiedJournal{std::move(result), std::move(*program)};
    } catch (const std::exception& error) {
        return Failure{"read journal metadata: " + std::string(error.what()), {}};
    }
}

core::Result<RecoveryCandidate> Journal::assess(std::string_view run_id,
                                                const RecoverySelection& selection) const {
    auto inspected = inspect_verified(run_id);
    auto* verified = std::get_if<VerifiedJournal>(&inspected);
    if (verified == nullptr) {
        return std::get<Failure>(std::move(inspected));
    }
    const auto& run = verified->journal;
    auto& program = verified->program;
    const auto checkpoint = std::ranges::find_if(run.checkpoints, [&selection](const auto& saved) {
        return selection.checkpoint == 0 || saved.sequence == selection.checkpoint;
    });
    if (checkpoint == run.checkpoints.end()) {
        return Failure{"no eligible completed checkpoint matches the selection", {}};
    }
    const auto& record = checkpoint->record;
    if (!record.position.work) {
        return Failure{"recovery checkpoint is missing its work position", {}};
    }
    const core::ReplayStart start{record.snapshot.progress.completed, *record.position.work,
                                  record.modes};
    if (auto failure = core::prepare_replay(program, start, selection.soft, selection.line_limit)) {
        return *failure;
    }
    return RecoveryCandidate{run.job_id,
                             run.file_hash,
                             *checkpoint,
                             program.lines.size(),
                             program.lines.back().source_line,
                             selection.soft};
}

core::Result<core::Program> Journal::load_staged(const JournalInspection& result) const {
    const auto staged = read_file(result.staged, settings_.maximum_program_bytes);
    const auto* bytes = std::get_if<std::string>(&staged);
    if (bytes == nullptr) {
        return std::get<Failure>(staged);
    }
    const auto hashed = hash_program(*bytes);
    if (const auto* hash = std::get_if<std::string>(&hashed);
        hash != nullptr && *hash == result.file_hash) {
        return core::parse_program(*bytes, std::numeric_limits<std::size_t>::max());
    }
    return Failure{"staged program identity mismatch", {}};
}

}  // namespace sentinel::io
