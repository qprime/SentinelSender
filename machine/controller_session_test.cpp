#include "sentinel/machine/controller_session.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

namespace sentinel::machine {
namespace {

using namespace std::chrono_literals;
constexpr auto kShortTimeout = 20ms;
constexpr auto kWaitForTimeout = 80ms;
constexpr auto kIdle = "<Idle|MPos:0,-20,20,0>\r\n";
constexpr auto kSmallWindow = "[VER:1.1f.20170801:]\r\n[OPT:V,15,12]\r\nok\r\n";
constexpr auto kSingleLine = "[VER:1.1f.20170801:]\r\nok\r\n";

class FakeStream final : public ByteStream {
 public:
    void async_open(boost::asio::any_io_executor /*executor*/, OpenHandler handler) override {
        handler({});
    }

    void async_read(ReadHandler handler) override { reader_ = std::move(handler); }

    void async_write(std::string bytes, WriteHandler handler) override {
        written_.push_back(std::move(bytes));
        if (stall_write_) {
            writer_ = std::move(handler);
        } else {
            handler({}, written_.back().size());
        }
    }

    void close() noexcept override {}

    void feed(std::string data, boost::system::error_code error = {}) {
        auto reader = std::exchange(reader_, {});
        reader(error, std::move(data));
    }

    void finish_write(std::size_t transferred) {
        auto writer = std::exchange(writer_, {});
        stall_write_ = false;
        writer({}, transferred);
    }

    ReadHandler take_reader() { return std::exchange(reader_, {}); }

    const std::vector<std::string>& writes() const { return written_; }
    void stall() { stall_write_ = true; }

 private:
    std::vector<std::string> written_;
    bool stall_write_ = false;
    ReadHandler reader_;
    WriteHandler writer_;
};

struct Harness {
    explicit Harness(SessionOptions options = {})
        : Harness(std::make_unique<FakeStream>(), options) {}

    void drain() {
        loop.restart();
        loop.poll();
    }

    void wait_for(std::chrono::milliseconds duration) {
        loop.restart();
        loop.run_for(duration);
    }

    void feed(std::string bytes, boost::system::error_code error = {}) {
        wire->feed(std::move(bytes), error);
        drain();
    }

    void open(std::string identity = kSmallWindow) {
        session->open();
        drain();
        feed(kIdle);
        feed(std::move(identity));
        feed(kIdle);
    }

    void submit(LineId line_id, std::string line) {
        session->submit_line(line_id, std::move(line));
        drain();
    }

    template <typename Event>
    Event last() const {
        for (auto item = events.rbegin(); item != events.rend(); ++item) {
            if (const auto* event = std::get_if<Event>(&*item)) {
                return *event;
            }
        }
        throw std::logic_error("expected controller event");
    }

    std::size_t count(LineId line_id, LineResult result) const {
        return static_cast<std::size_t>(
            std::ranges::count_if(events, [line_id, result](const SessionEvent& value) {
                const auto* event = std::get_if<LineEvent>(&value);
                return event != nullptr && event->line == line_id && event->result == result;
            }));
    }

    boost::asio::io_context loop;
    std::vector<SessionEvent> events;
    FakeStream* wire = nullptr;
    std::unique_ptr<ControllerSession> session;

 private:
    Harness(std::unique_ptr<FakeStream> stream, SessionOptions options)
        : wire(stream.get()),
          session(std::make_unique<ControllerSession>(
              loop.get_executor(), std::move(stream),
              [this](SessionEvent event) { events.push_back(std::move(event)); }, options)) {}
};

}  // namespace

TEST_CASE("The first program write requires the confirmed status until dispatch") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.feed(kIdle);
    const auto confirmed = rig.last<StatusObservation>();
    REQUIRE(confirmed.request);
    rig.session->submit_first_line(
        LineId{1}, "G0X1",
        {confirmed.epoch, confirmed.sequence, confirmed.observed_at + std::chrono::seconds{1}});
    rig.drain();
    CHECK(rig.count(LineId{1}, LineResult::queued) == 0);

    SECTION("a newer Idle observation supersedes the checked one") {
        rig.feed("<Idle|MPos:1,-20,20,0>\r\n");
    }
    SECTION("a hold vetoes a first block waiting for the serial writer") {
        rig.session->send_realtime(RealtimeCommand::hold);
        rig.drain();
    }
    rig.wire->finish_write(1);
    rig.drain();
    CHECK(std::ranges::find(rig.wire->writes(), "G0X1\n") == rig.wire->writes().end());
    CHECK(rig.count(LineId{1}, LineResult::start_evidence_changed) == 1);
}

TEST_CASE("Connection reads status and identity before admitting program lines") {
    Harness rig;
    rig.session->open();
    rig.drain();
    rig.submit(LineId{1}, "G1 X1");
    CHECK(rig.last<LineEvent>().result == LineResult::unavailable);
    CHECK(rig.wire->writes() == std::vector<std::string>{"?"});
    rig.feed("<Run|MPos:0,0,0>\n");
    CHECK(rig.last<SessionChange>().state == SessionState::probing);
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.feed(kIdle);
    CHECK(rig.wire->writes().back() == "$I\n");
    rig.feed(kSmallWindow);
    CHECK(rig.last<SessionChange>().state == SessionState::probing);
    rig.feed(kIdle);
    CHECK(rig.last<SessionChange>().state == SessionState::ready);
}

TEST_CASE("Settings discovery reads booleans with optional GD32 descriptions") {
    Harness rig;
    rig.open(kSingleLine);
    rig.session->submit_command(LineId{1}, ReadSettings{});
    rig.drain();
    REQUIRE(rig.wire->writes().back() == "$$\n");

    std::string reply;
    auto units = core::Units::mm;
    bool homing = true;
    SECTION("bare metric and enabled homing") { reply = "$13=0\r\n$22=1\r\n"; }
    SECTION("bare inch and disabled homing") {
        reply = "$13=1\r\n$22=0\r\n";
        units = core::Units::inch;
        homing = false;
    }
    SECTION("recorded GD32 metric and enabled homing") {
        reply = "$13=0 (report inches,bool)\r\n$22=1 (home cycle,bool)\r\n";
    }
    SECTION("annotated inch and disabled homing") {
        reply = "$13=1 (report inches,bool)\r\n$22=0 (home cycle,bool)\r\n";
        units = core::Units::inch;
        homing = false;
    }
    rig.feed(reply + "ok\r\n");
    const auto settings = rig.last<SettingsObservation>();
    CHECK(settings.epoch == rig.last<StatusObservation>().epoch);
    CHECK(settings.line == LineId{1});
    CHECK(settings.report_units == units);
    CHECK(settings.homing_enabled == homing);
}

TEST_CASE("Malformed settings leave reporting units and homing unknown") {
    for (const auto* reply :
         {"$13=10\r\n$22=2\r\n", "$13=1junk\r\n$22=0junk\r\n",
          "$13=0 (unclosed\r\n$22=1 (unclosed\r\n", "$13=0 (units) junk\r\n$22=1 (homing) junk\r\n",
          "$13=0 (units) trailing)\r\n$22=1 (homing))\r\n",
          "$130=0 (travel)\r\n$220=1 (other)\r\n"}) {
        CAPTURE(reply);
        Harness rig;
        rig.open(kSingleLine);
        rig.session->submit_command(LineId{1}, ReadSettings{});
        rig.drain();
        rig.feed(std::string{reply} + "ok\r\n");
        const auto settings = rig.last<SettingsObservation>();
        CHECK_FALSE(settings.report_units);
        CHECK_FALSE(settings.homing_enabled);
    }
}

TEST_CASE("A settings read without a paired reply expires without publishing a report",
          "[settings]") {
    SessionOptions options;
    options.reply_timeout = kShortTimeout;
    Harness rig(options);
    rig.open();
    const LineId line{1};
    rig.session->submit_command(line, ReadSettings{.full_report = true});
    rig.drain();
    rig.feed("$20=0\r\n");
    rig.wait_for(kWaitForTimeout);
    CHECK(rig.last<SessionChange>().state == SessionState::faulted);
    CHECK(rig.last<SessionChange>().reason == SessionReason::reply_timeout);
    CHECK(rig.count(line, LineResult::uncertain) == 1);
    CHECK(std::ranges::none_of(rig.events, [](const SessionEvent& event) {
        return std::holds_alternative<SettingsObservation>(event);
    }));
}

namespace {

ProgramStartProof delayed_idle_proof(Harness& rig) {
    rig.open();
    rig.wire->stall();
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.feed(kIdle);
    const auto idle = rig.last<StatusObservation>();
    REQUIRE(idle.request);
    return {idle.epoch, idle.sequence, idle.observed_at + 1s};
}

constexpr WriteSetting kSettingsWrite{.setting_id = 130, .value = 435};

}  // namespace

TEST_CASE("A settings write defers polls through its acknowledgment", "[settings-write]") {
    Harness rig;
    const auto proof = delayed_idle_proof(rig);
    const LineId line{1};
    rig.session->submit_settings_write(line, kSettingsWrite, proof);
    rig.drain();
    CHECK(rig.count(line, LineResult::queued) == 0);
    rig.session->request_status(StatusRequestId{2});
    rig.drain();
    CHECK(rig.last<SessionNotice>().reason == SessionReason::control_unavailable);

    rig.wire->finish_write(1);
    rig.drain();
    REQUIRE(rig.wire->writes().back() == "$130=435\n");
    rig.session->request_status(StatusRequestId{3});
    rig.drain();
    CHECK(rig.wire->writes().back() == "$130=435\n");
    rig.feed("ok\n");
    CHECK(rig.count(line, LineResult::acknowledged) == 1);
    constexpr StatusRequestId kAfterWrite{4};
    rig.session->request_status(kAfterWrite);
    rig.drain();
    CHECK(rig.wire->writes().back() == "?");
    rig.feed(kIdle);
    CHECK(rig.last<StatusObservation>().request.value_or(StatusRequestId{0}).value ==
          kAfterWrite.value);
}

TEST_CASE("A settings write checks cancellation and Idle evidence at dispatch",
          "[settings-write]") {
    Harness rig;
    const auto proof = delayed_idle_proof(rig);
    const LineId line{1};
    std::stop_source cancellation;
    rig.session->submit_settings_write(line, kSettingsWrite, proof, cancellation.get_token());
    rig.drain();

    SECTION("Cancellation arrives before dispatch") { cancellation.request_stop(); }

    SECTION("A newer observation arrives before dispatch") {
        rig.feed("<Idle|MPos:1,-20,20,0>\r\n");
    }

    rig.wire->finish_write(1);
    rig.drain();
    CHECK(rig.count(line, LineResult::start_evidence_changed) == 1);
    CHECK(std::ranges::find(rig.wire->writes(), "$130=435\n") == rig.wire->writes().end());
}

TEST_CASE("Homing settles prior status and polls only after its acknowledgment", "[homing]") {
    SessionOptions options;
    options.status_timeout = kShortTimeout;
    Harness rig(options);
    rig.open(kSingleLine);
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.session->submit_command(LineId{1}, Home{});
    rig.drain();
    CHECK(rig.count(LineId{1}, LineResult::transmitted) == 0);
    CHECK(rig.wire->writes().back() == "?");
    rig.feed(kIdle);
    REQUIRE(rig.count(LineId{1}, LineResult::transmitted) == 1);
    CHECK(rig.wire->writes().back() == "$H\n");
    rig.session->request_status(StatusRequestId{2});
    rig.drain();
    CHECK(rig.last<SessionNotice>().reason == SessionReason::control_unavailable);
    rig.wait_for(kWaitForTimeout);
    CHECK(rig.last<SessionChange>().state == SessionState::ready);
    CHECK(rig.count(LineId{1}, LineResult::uncertain) == 0);
    rig.feed(kIdle);
    CHECK_FALSE(rig.last<StatusObservation>().request);
    CHECK(rig.count(LineId{1}, LineResult::acknowledged) == 0);
    rig.feed("ok\n");
    rig.session->request_status(StatusRequestId{3});
    rig.drain();
    rig.feed(kIdle);
    CHECK(rig.last<StatusObservation>().request.value_or(StatusRequestId{0}).value == 3);
    CHECK(rig.count(LineId{1}, LineResult::acknowledged) == 1);
}

TEST_CASE("A status timeout cancels an unsent home and cannot resurrect it", "[homing]") {
    SessionOptions options;
    options.status_timeout = kShortTimeout;
    Harness rig(options);
    rig.open(kSingleLine);
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.session->submit_command(LineId{1}, Home{});
    rig.drain();
    rig.wait_for(kWaitForTimeout);
    CHECK(rig.count(LineId{1}, LineResult::cancelled) == 1);
    rig.feed(kIdle);
    rig.session->submit_command(LineId{2}, Home{});
    rig.drain();
    CHECK(rig.count(LineId{2}, LineResult::unavailable) == 1);
    CHECK(std::ranges::find(rig.wire->writes(), "$H\n") == rig.wire->writes().end());
    rig.session->request_status(StatusRequestId{2});
    rig.drain();
    rig.feed(kIdle);
    CHECK_FALSE(rig.last<StatusObservation>().request);
}

TEST_CASE("A hold cancels a home queued behind status instead of leaving it resumable",
          "[homing]") {
    Harness rig;
    rig.open(kSingleLine);
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.session->submit_command(LineId{1}, Home{});
    rig.drain();
    rig.session->send_realtime(RealtimeCommand::hold);
    rig.drain();
    CHECK(rig.count(LineId{1}, LineResult::cancelled) == 1);
    CHECK(rig.wire->writes().back() == "!");
    rig.feed(kIdle);
    rig.session->send_realtime(RealtimeCommand::resume);
    rig.drain();
    CHECK(std::ranges::find(rig.wire->writes(), "$H\n") == rig.wire->writes().end());
}

TEST_CASE("Reset retires both queued and silently executing homing commands", "[homing]") {
    Harness rig;
    rig.open(kSingleLine);
    auto expected = LineResult::uncertain;
    auto transmitted = 1U;
    SECTION("queued behind status") {
        expected = LineResult::cancelled;
        transmitted = 0U;
        rig.session->request_status(StatusRequestId{1});
        rig.drain();
    }
    SECTION("already transmitted") {}
    rig.session->submit_command(LineId{1}, Home{});
    rig.drain();
    rig.session->send_realtime(RealtimeCommand::reset);
    rig.drain();
    CHECK(rig.wire->writes().back() == "\x18");
    rig.feed("Grbl 1.1f ['$' for help]\r\n");
    CHECK(rig.last<SessionChange>().reason == SessionReason::controller_reset);
    CHECK(rig.count(LineId{1}, expected) == 1);
    CHECK(rig.count(LineId{1}, LineResult::transmitted) == transmitted);
}

TEST_CASE("Send credit follows paired replies and includes each terminator") {
    Harness rig;
    rig.open();
    rig.submit(LineId{1}, "G1 X1");
    rig.submit(LineId{2}, "G1 X2");
    rig.feed("<Run|Bf:30,254>\n");
    rig.submit(LineId{3}, "G1 X3");
    CHECK(rig.last<LineEvent>().result == LineResult::backpressure);
    rig.feed("ok\n");
    CHECK(rig.last<LineEvent>().line == LineId{1});
    rig.submit(LineId{3}, "G1 X3");
    CHECK(rig.last<LineEvent>().result == LineResult::transmitted);
    rig.feed("error:2\n");
    const auto rejected = std::ranges::find_if(rig.events, [](const SessionEvent& event) {
        const auto* line = std::get_if<LineEvent>(&event);
        return line != nullptr && line->line == LineId{2} && line->result == LineResult::rejected;
    });
    REQUIRE(rejected != rig.events.end());
    CHECK(std::get<LineEvent>(*rejected).controller_error == 2);
    CHECK(rig.count(LineId{3}, LineResult::uncertain) == 1);
    rig.feed("ok\n");
    CHECK(rig.count(LineId{3}, LineResult::late_acknowledged) == 1);
    rig.submit(LineId{4}, "G1 X4");
    CHECK(rig.last<LineEvent>().result == LineResult::unavailable);
}

TEST_CASE("A recognized dialect without a window uses one outstanding line") {
    Harness rig;
    rig.open(kSingleLine);
    CHECK_FALSE(rig.last<CapabilityObservation>().receive_window);
    rig.submit(LineId{1}, "G1 X1");
    rig.submit(LineId{2}, "G1 X2");
    CHECK(rig.last<LineEvent>().result == LineResult::backpressure);
    rig.feed("ok\n");
    rig.submit(LineId{2}, "G1 X2");
    CHECK(rig.last<LineEvent>().result == LineResult::transmitted);
}

TEST_CASE("An early reply preserves the order of transmission and acknowledgment") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.submit(LineId{1}, "G1 X1");
    CHECK(rig.last<LineEvent>().result == LineResult::queued);
    rig.feed("ok\n");
    CHECK(rig.last<LineEvent>().result == LineResult::acknowledged);
    CHECK(rig.count(LineId{1}, LineResult::transmitted) == 1);
    rig.wire->finish_write(std::string_view{"G1 X1\n"}.size());
    rig.drain();
    CHECK(rig.count(LineId{1}, LineResult::transmitted) == 1);
}

TEST_CASE("Hold and status pass a delayed arc reply during planner saturation") {
    Harness rig;
    rig.open("[VER:GD32 V2.1.20220827:]\r\n[OPT:VZL,35,254]\r\nok\r\n");
    rig.submit(LineId{1}, "G2 X10 Y0 I5 J0");
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.feed("<Run|MPos:1,0,0,0|Bf:0,238>\r\n");
    CHECK(rig.last<StatusObservation>().request.value_or(StatusRequestId{0}).value == 1);
    rig.session->send_realtime(RealtimeCommand::hold);
    rig.drain();
    CHECK(rig.wire->writes().back() == "!");
    rig.session->request_status(StatusRequestId{2});
    rig.drain();
    rig.feed("<Hold:0|MPos:1,0,0,0>\r\n");
    CHECK(rig.last<StatusObservation>().report.substate == 0);
    CHECK(rig.count(LineId{1}, LineResult::acknowledged) == 0);
    rig.feed("ok\n");
    CHECK(rig.count(LineId{1}, LineResult::acknowledged) == 1);
}

TEST_CASE("A queued hold takes priority at the next write boundary") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.submit(LineId{1}, "G1 X1");
    rig.submit(LineId{2}, "G1 X2");
    rig.session->send_realtime(RealtimeCommand::hold);
    rig.drain();
    CHECK(rig.wire->writes().back() == "G1 X1\n");
    rig.wire->finish_write(std::string_view{"G1 X1\n"}.size());
    rig.drain();
    CHECK(rig.wire->writes().back() == "!");
    rig.feed("ok\n");
    CHECK(rig.wire->writes().back() == "!");
}

TEST_CASE("Reply timeout exposes the unresolved line and still accepts status requests") {
    SessionOptions options;
    options.reply_timeout = kShortTimeout;
    Harness rig(options);
    rig.open();
    rig.submit(LineId{1}, "G1 X1");
    rig.wait_for(kWaitForTimeout);
    CHECK(rig.last<SessionChange>().reason == SessionReason::reply_timeout);
    CHECK(rig.count(LineId{1}, LineResult::uncertain) == 1);
    rig.session->request_status(StatusRequestId{3});
    rig.drain();
    rig.feed("<Hold:0|MPos:1,0,0>\n");
    REQUIRE(rig.last<StatusObservation>().request);
    CHECK(rig.last<StatusObservation>().request.value_or(StatusRequestId{0}).value == 3);
    rig.feed("ok\n");
    CHECK(rig.count(LineId{1}, LineResult::late_acknowledged) == 1);
    rig.submit(LineId{2}, "G1 X2");
    CHECK(rig.last<LineEvent>().result == LineResult::unavailable);
}

TEST_CASE("Reset invalidates old position and pending commands before a new epoch") {
    Harness rig;
    rig.open();
    const auto old_epoch = rig.last<StatusObservation>().epoch;
    rig.submit(LineId{1}, "G1 X1");
    rig.feed("Grbl 1.1f ['$' for help]\r\n<Idle|MPos:1,2,3>\r\n");
    CHECK(rig.last<SessionChange>().reason == SessionReason::controller_reset);
    CHECK(rig.count(LineId{1}, LineResult::uncertain) == 1);
    CHECK(rig.last<StatusObservation>()
              .report.machine_position.value_or(ReportedPosition{1.0, 0.0, 0.0, std::nullopt})
              .x == 0.0);
    rig.open();
    CHECK(rig.last<StatusObservation>().epoch > old_epoch);
}

TEST_CASE("Prior transport callbacks cannot cross a reconnect") {
    Harness rig;
    rig.open();
    auto late_read = rig.wire->take_reader();
    rig.session->close();
    rig.drain();
    rig.open();
    const auto sequence = rig.last<StatusObservation>().sequence;
    late_read(boost::asio::error::eof, "");
    rig.drain();
    CHECK(rig.last<StatusObservation>().sequence == sequence);
    CHECK(rig.last<SessionChange>().state == SessionState::ready);
    rig.feed("", boost::asio::error::eof);
    CHECK(rig.last<SessionChange>().state == SessionState::faulted);
}

TEST_CASE("An incomplete write preserves the potentially transmitted line") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.submit(LineId{1}, "G1 X1");
    rig.wire->finish_write(1);
    rig.drain();
    CHECK(rig.last<SessionChange>().reason == SessionReason::io_error);
    CHECK(rig.count(LineId{1}, LineResult::uncertain) == 1);
}

TEST_CASE("An unsupported controller can be identified without receiving program lines") {
    Harness rig;
    rig.session->open();
    rig.drain();
    rig.feed(kIdle);
    rig.feed("[VER:other:]\r\nok\r\n");
    CHECK(rig.last<SessionChange>().reason == SessionReason::unsupported_firmware);
    rig.submit(LineId{1}, "G1 X1");
    CHECK(rig.last<LineEvent>().result == LineResult::unavailable);
    CHECK(rig.wire->writes() == std::vector<std::string>{"?", "$I\n"});
}

TEST_CASE("A timed-out status stays uncorrelated for that epoch") {
    SessionOptions options;
    options.status_timeout = kShortTimeout;
    Harness rig(options);
    rig.open();
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.wait_for(kWaitForTimeout);
    CHECK(rig.last<SessionNotice>().reason == SessionReason::status_timeout);
    rig.session->request_status(StatusRequestId{2});
    rig.drain();
    rig.feed(kIdle);
    CHECK_FALSE(rig.last<StatusObservation>().request);
}

TEST_CASE("Program lines reject commands with control bytes or settings") {
    Harness rig;
    rig.open();
    rig.submit(LineId{1}, "G1 X1\n!");
    CHECK(rig.last<LineEvent>().result == LineResult::invalid);
    rig.submit(LineId{2}, " $20=1");
    CHECK(rig.last<LineEvent>().result == LineResult::invalid);
    CHECK(rig.wire->writes().back() == "?");
}

TEST_CASE("An explicit reset waits for a controller restart banner") {
    SessionOptions options;
    options.transport_timeout = kShortTimeout;
    Harness rig(options);
    rig.open();
    rig.session->send_realtime(RealtimeCommand::reset);
    rig.drain();
    CHECK(rig.last<SessionChange>().state == SessionState::suspended);
    CHECK(rig.wire->writes().back() == "\x18");
    SECTION("controller restarted") {
        rig.feed("Grbl 1.1f ['$' for help]\r\n");
        CHECK(rig.last<SessionChange>().reason == SessionReason::controller_reset);
    }
    SECTION("controller gave no evidence") {
        rig.wait_for(kWaitForTimeout);
        CHECK(rig.last<SessionChange>().reason == SessionReason::timeout);
    }
    CHECK(rig.last<SessionChange>().state == SessionState::faulted);
}

TEST_CASE(
    "A door interruption retires unsent program input and keeps in-flight replies uncertain") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.submit(LineId{1}, "G1 X1");
    rig.submit(LineId{2}, "G1 X2");
    REQUIRE(rig.count(LineId{2}, LineResult::queued) == 1);
    REQUIRE(rig.count(LineId{2}, LineResult::transmitted) == 0);

    rig.feed("<Door:1|MPos:1,0,0>\r\n");
    REQUIRE(rig.last<StatusObservation>().report.state == ControllerState::door);
    CHECK(rig.count(LineId{2}, LineResult::cancelled) == 1);
    CHECK(rig.count(LineId{1}, LineResult::uncertain) == 1);
    rig.wire->finish_write(std::string_view{"G1 X1\n"}.size());
    rig.drain();
    rig.feed("ok\n");
    rig.feed("<Idle|MPos:1,0,0>\r\n");
    CHECK(rig.count(LineId{2}, LineResult::transmitted) == 0);
    CHECK(std::ranges::find(rig.wire->writes(), "G1 X2\n") == rig.wire->writes().end());
    CHECK(rig.count(LineId{1}, LineResult::late_acknowledged) == 1);
    rig.submit(LineId{3}, "G1 X3");
    CHECK(rig.count(LineId{3}, LineResult::unavailable) == 1);

    rig.session->release_idle_gate();
    rig.submit(LineId{3}, "G1 X3");
    CHECK(rig.count(LineId{3}, LineResult::transmitted) == 1);
}

TEST_CASE("A door interruption retires a cycle start waiting behind a stalled write") {
    Harness rig;
    rig.open();
    rig.feed("<Hold:0|MPos:1,0,0>\r\n");
    rig.wire->stall();
    rig.session->request_status(StatusRequestId{1});
    rig.drain();
    rig.session->send_realtime(RealtimeCommand::resume);
    rig.drain();
    REQUIRE(rig.wire->writes().back() == "?");

    rig.feed("<Door:0|MPos:1,0,0>\r\n");
    REQUIRE(rig.last<StatusObservation>().report.state == ControllerState::door);
    rig.wire->finish_write(1);
    rig.drain();
    rig.feed(kIdle);
    CHECK(std::ranges::find(rig.wire->writes(), "~") == rig.wire->writes().end());
}

TEST_CASE("Operator hold keeps admitted program lines available to resume") {
    Harness rig;
    rig.open();
    rig.wire->stall();
    rig.submit(LineId{1}, "G1 X1");
    rig.submit(LineId{2}, "G1 X2");
    rig.session->send_realtime(RealtimeCommand::hold);
    rig.drain();
    rig.feed("<Hold:0|MPos:1,0,0>\r\n");
    rig.wire->finish_write(std::string_view{"G1 X1\n"}.size());
    rig.drain();
    CHECK(rig.wire->writes().back() == "!");
    CHECK(rig.count(LineId{2}, LineResult::transmitted) == 0);
    CHECK(rig.count(LineId{2}, LineResult::cancelled) == 0);
    rig.feed("ok\n");

    rig.session->send_realtime(RealtimeCommand::resume);
    rig.drain();
    CHECK(rig.wire->writes().back() == "~");
    rig.feed("<Run|MPos:1,0,0>\r\n");
    CHECK(rig.count(LineId{2}, LineResult::transmitted) == 1);
}

}  // namespace sentinel::machine
