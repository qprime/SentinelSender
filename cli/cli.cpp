#include "sentinel/cli/cli.hpp"

#include <chrono>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

#include <CLI/CLI.hpp>
#include <nlohmann/json.hpp>

#include "sentinel/core/commands.hpp"
#include "sentinel/io/local_ipc.hpp"

namespace sentinel::cli {
namespace {

using Json = nlohmann::json;
using core::Command;

constexpr auto kResultPoll = std::chrono::milliseconds{150};
constexpr auto kProgressInterval = std::chrono::seconds{1};

struct Arguments {
    std::string axis;
    std::string target;
    std::optional<double> feed;
    std::string managed;
    std::optional<double> entry_x_mm;
    std::optional<double> entry_y_mm;
    std::optional<double> retract_z_mm;
    double plate_offset_mm = 0;
    double distance_mm = 0;
    std::optional<std::uint64_t> cursor;
    unsigned setting_id = 0;
    double setting_value = 0;
    std::optional<double> work_x_mm;
    std::optional<double> work_y_mm;
    bool restore_work_xy = false;
    bool soft = false;
};

struct Options {
    std::string endpoint = io::default_socket().string();
    std::string request_id;
    std::string service_id;
    Arguments arguments;
    const core::CommandSpec* command = nullptr;
    bool json = false;
    bool submit = false;
};

void add_arguments(CLI::App& sub, Command command, Arguments& args) {
    switch (command) {
        case Command::settings_write:
            sub.add_option("setting_id", args.setting_id, "Numeric GRBL setting ID")->required();
            sub.add_option("value", args.setting_value, "Setting value")->required();
            break;
        case Command::jog:
            sub.add_option("axis", args.axis, "x, y, or z")->required();
            sub.add_option("distance_mm", args.distance_mm, "Signed distance in millimeters")
                ->required();
            sub.add_option("--feed", args.feed, "Feed in millimeters per minute");
            break;
        case Command::zero:
            sub.add_option("axis", args.axis, "x, y, z, or all");
            break;
        case Command::work_xy:
            sub.add_option("--x", args.work_x_mm, "Expected G54 origin machine X in mm");
            sub.add_option("--y", args.work_y_mm, "Expected G54 origin machine Y in mm");
            sub.add_flag("--restore", args.restore_work_xy, "Authorize changing the G54 XY offset");
            break;
        case Command::probe_z:
            sub.add_option("travel_mm", args.distance_mm, "Maximum downward travel in mm")
                ->required();
            sub.add_option("--feed", args.feed, "Probe feed in mm/min")->required();
            sub.add_option("--plate-offset", args.plate_offset_mm,
                           "Height of trigger above work zero in mm");
            break;
        case Command::run:
            sub.add_option("file", args.target, "Local G-code file")->required();
            sub.add_option("--managed", args.managed, "Select marker or carve");
            sub.add_option("--entry-x", args.entry_x_mm, "Entry work X in mm");
            sub.add_option("--entry-y", args.entry_y_mm, "Entry work Y in mm");
            sub.add_option("--retract-z", args.retract_z_mm, "Override the work Z clearance in mm");
            break;
        case Command::operation:
            sub.add_option("operation_id", args.target)->required();
            break;
        case Command::events:
            sub.add_option("--after", args.cursor, "Previous event sequence");
            break;
        case Command::checkpoints:
            sub.add_option("run_id", args.target)->required();
            sub.add_option("--before-sequence", args.cursor,
                           "Start before this checkpoint sequence");
            break;
        case Command::recover_plan:
            sub.add_option("run_id", args.target)->required();
            sub.add_option("--checkpoint", args.cursor, "Use this eligible checkpoint sequence");
            sub.add_flag("--soft", args.soft, "Use the configured reduced-feed distance");
            break;
        case Command::recover_setup:
        case Command::recover:
        case Command::recover_spindle:
            sub.add_option("plan_id", args.target)->required();
            break;
        default:
            break;
    }
}

void configure(CLI::App& app, Options& options) {
    app.set_version_flag("--version", "SentinelSender " SENTINEL_VERSION);
    app.add_option("--socket", options.endpoint, "Private local service socket");
    app.add_option("--request-id", options.request_id, "Reuse this ID when retrying a command");
    app.add_option("--service-id", options.service_id,
                   "Require this service instance when retrying");
    app.add_flag("--json", options.json, "Write one JSON response to stdout");
    app.add_flag("--submit", options.submit, "Return an operation ID immediately");
    app.require_subcommand(0, 1);
    for (const auto& spec : core::kCommands) {
        auto& sub = *app.add_subcommand(std::string(spec.name), std::string(spec.result));
        sub.fallthrough();
        add_arguments(sub, spec.command, options.arguments);
        sub.callback([&options, spec = &spec] { options.command = spec; });
    }
}

Json request_arguments(Command command, const Arguments& arguments) {
    auto result = Json::object();
    switch (command) {
        case Command::settings_write:
            result["setting_id"] = arguments.setting_id;
            result["value"] = arguments.setting_value;
            break;
        case Command::work_xy:
            if (arguments.work_x_mm) {
                result["x_mm"] = *arguments.work_x_mm;
            }
            if (arguments.work_y_mm) {
                result["y_mm"] = *arguments.work_y_mm;
            }
            if (arguments.restore_work_xy) {
                result["restore"] = true;
            }
            break;
        case Command::probe_z:
            result["travel_mm"] = arguments.distance_mm;
            result["plate_offset_mm"] = arguments.plate_offset_mm;
            break;
        case Command::run:
            result["file"] =
                std::filesystem::absolute(arguments.target).lexically_normal().string();
            if (!arguments.managed.empty()) {
                result["managed"] = arguments.managed;
            }
            if (arguments.entry_x_mm) {
                result["entry_x_mm"] = *arguments.entry_x_mm;
            }
            if (arguments.entry_y_mm) {
                result["entry_y_mm"] = *arguments.entry_y_mm;
            }
            if (arguments.retract_z_mm) {
                result["retract_z_mm"] = *arguments.retract_z_mm;
            }
            break;
        case Command::operation:
            result["operation_id"] = arguments.target;
            break;
        case Command::recover_setup:
        case Command::recover:
        case Command::recover_spindle:
            result["plan_id"] = arguments.target;
            break;
        case Command::checkpoints:
        case Command::recover_plan:
            result["run_id"] = arguments.target;
            break;
        case Command::jog:
            result["distance_mm"] = arguments.distance_mm;
            break;
        default:
            break;
    }
    if (!arguments.axis.empty()) {
        result["axis"] = arguments.axis;
    }
    if (arguments.feed) {
        result["feed_mm_per_min"] = *arguments.feed;
    }
    if (arguments.cursor) {
        switch (command) {
            case Command::recover_plan:
                result["checkpoint"] = *arguments.cursor;
                break;
            case Command::events:
                result["after"] = *arguments.cursor;
                break;
            default:
                result["before_sequence"] = *arguments.cursor;
                break;
        }
    }
    if (arguments.soft) {
        result["soft"] = true;
    }
    return result;
}

Json client_failure(std::string reason) {
    return {{"schema_version", core::kCommandSchema},
            {"outcome", "unavailable"},
            {"reason", std::move(reason)}};
}

Json send(io::LocalClient& client, const Json& request) {
    const auto reply = client.exchange(request.dump());
    if (const auto* failure = std::get_if<core::Failure>(&reply)) {
        auto detail = failure->detail;
        if (failure->error) {
            detail += " (" + failure->error.message() + ')';
        }
        return client_failure(std::move(detail));
    }
    auto answer = Json::parse(std::get<std::string>(reply), nullptr, false);
    if (!answer.is_object() || answer.value("schema_version", 0U) != core::kCommandSchema ||
        !answer.contains("outcome") || !answer.at("outcome").is_string()) {
        return client_failure("invalid response from machine service");
    }
    return answer;
}

Json base_request(std::string_view name, Json arguments) {
    return {{"schema_version", core::kCommandSchema},
            {"command", name},
            {"arguments", std::move(arguments)}};
}

void display_progress(io::LocalClient& client, std::ostream& errors, const std::string& run_id) {
    const auto status = send(client, base_request("status", Json::object()));
    const auto state = status.find("state");
    if (state == status.end() || !state->contains("job")) {
        return;
    }
    const auto& job = state->at("job");
    if (!job.is_object() || job.value("run_id", "") != run_id) {
        return;
    }
    errors << run_id << ' ' << job.at("state").get<std::string>() << "  "
           << job.at("progress").at("accepted") << '/' << job.at("total_lines") << " accepted\n";
}

Json wait(io::LocalClient& client, Json answer, bool show_progress, std::ostream& errors) {
    if (answer.value("outcome", "") != "accepted") {
        return answer;
    }
    const auto operation_id = answer.at("operation_id").get<std::string>();
    const auto query = base_request("operation", {{"operation_id", operation_id}});
    auto next_progress = std::chrono::steady_clock::now();
    while (answer.value("outcome", "") == "accepted") {
        const auto now = std::chrono::steady_clock::now();
        if (show_progress && now >= next_progress) {
            display_progress(client, errors, operation_id);
            next_progress = now + kProgressInterval;
        }
        std::this_thread::sleep_for(kResultPoll);
        answer = send(client, query);
    }
    if (!answer.contains("operation_id")) {
        answer["operation_id"] = operation_id;
        answer["outcome"] = "uncertain";
    }
    return answer;
}

int render(const Json& result, const Options& options, std::ostream& output, std::ostream& errors) {
    const auto outcome = result.at("outcome").get<std::string>();
    const bool success = outcome == "completed" || outcome == "accepted";
    if (options.json) {
        output << result.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
    } else if (success ||
               (options.command != nullptr && options.command->command == Command::operation &&
                result.contains("operation_id"))) {
        output << result.dump(2, ' ', false, Json::error_handler_t::replace) << '\n';
    } else {
        errors << outcome << " — " << result.value("reason", "") << '\n';
    }
    return success ? 0 : 1;
}

Json execute(const Options& options, const core::CommandSpec& spec, std::ostream& errors) {
    if (spec.command == Command::jog && options.submit) {
        return client_failure("jog requires a client connection through completion");
    }
    auto request = base_request(spec.name, request_arguments(spec.command, options.arguments));
    io::LocalClient connection(options.endpoint);
    if (core::needs_request_id(spec)) {
        auto instance = options.service_id;
        if (instance.empty()) {
            const auto status = send(connection, base_request("status", Json::object()));
            if (status.value("outcome", "") != "completed") {
                return status;
            }
            instance = status.at("service_id").get<std::string>();
        }
        request["service_id"] = instance;
        request["request_id"] =
            options.request_id.empty() ? core::new_identifier() : options.request_id;
    }
    auto result = send(connection, request);
    if (!result.contains("service_id") && request.contains("request_id")) {
        result["outcome"] = "uncertain";
        result["service_id"] = request.at("service_id");
        result["request_id"] = request.at("request_id");
    }
    if (options.submit || spec.command == Command::operation) {
        return result;
    }
    return wait(connection, std::move(result), spec.command == Command::run && !options.json,
                errors);
}

}  // namespace

int run(int argument_count, const char* const* arguments, std::ostream& output,
        std::ostream& errors) {
    CLI::App app{"SentinelSender CNC machine command line", "sentinel-sender"};
    Options options;
    configure(app, options);
    try {
        app.parse(argument_count, arguments);
    } catch (const CLI::ParseError& error) {
        return app.exit(error, output, errors);
    }
    if (options.command == nullptr) {
        output << app.help();
        return 0;
    }
    try {
        return render(execute(options, *options.command, errors), options, output, errors);
    } catch (const std::exception& error) {
        return render(client_failure(error.what()), options, output, errors);
    }
}

}  // namespace sentinel::cli
