#include <atomic>
#include <exception>
#include <utility>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>

#include "sentinel/io/journal.hpp"

namespace sentinel::io {

class JournalWorker::State {
 public:
    State(const boost::asio::any_io_executor& callbacks, core::JobSettings settings,
          FilePublisher publisher)
        : callbacks_(callbacks), journal_(std::move(settings), std::move(publisher)) {}

    ~State() { pool_.join(); }

    State(const State&) = delete;
    State& operator=(const State&) = delete;
    State(State&&) = delete;
    State& operator=(State&&) = delete;

    template <typename Operation, typename Handler>
    bool submit(Operation operation, Handler handler) {
        if (busy_->exchange(true)) {
            return false;
        }
        try {
            boost::asio::post(
                pool_, [this, operation = std::move(operation), handler = std::move(handler),
                        work = boost::asio::make_work_guard(callbacks_)]() mutable {
                    auto result = perform(operation);
                    boost::asio::post(callbacks_, [busy = busy_, result = std::move(result),
                                                   handler = std::move(handler),
                                                   work = std::move(work)]() mutable {
                        busy->store(false);
                        handler(std::move(result));
                        work.reset();
                    });
                });
        } catch (const std::exception&) {
            busy_->store(false);
            return false;
        }
        return true;
    }

 private:
    template <typename Operation>
    auto perform(Operation& operation) -> decltype(operation(std::declval<Journal&>())) {
        try {
            return operation(journal_);
        } catch (const std::exception& error) {
            return core::Failure{error.what(), {}};
        }
    }

    boost::asio::any_io_executor callbacks_;
    Journal journal_;
    std::shared_ptr<std::atomic_bool> busy_ = std::make_shared<std::atomic_bool>(false);
    boost::asio::thread_pool pool_{1};
};

JournalWorker::JournalWorker(const boost::asio::any_io_executor& callbacks,
                             core::JobSettings settings, FilePublisher publisher)
    : state_(std::make_unique<State>(callbacks, std::move(settings), std::move(publisher))) {}

JournalWorker::~JournalWorker() = default;

bool JournalWorker::try_prepare(std::string run_id, std::filesystem::path source,
                                std::size_t line_limit, PrepareHandler handler) {
    return state_->submit(
        [run_id = std::move(run_id), source = std::move(source),
         line_limit](Journal& journal) mutable {
            return journal.prepare(std::move(run_id), source, line_limit);
        },
        std::move(handler));
}

bool JournalWorker::try_prepare_recovery(std::string run_id, RecoveryOrigin origin,
                                         std::size_t line_limit, PrepareHandler handler) {
    return state_->submit(
        [run_id = std::move(run_id), origin = std::move(origin),
         line_limit](Journal& journal) mutable {
            return journal.prepare_recovery(std::move(run_id), origin, line_limit);
        },
        std::move(handler));
}

bool JournalWorker::try_assess(std::string run_id, RecoverySelection selection,
                               RecoveryHandler handler) {
    return state_->submit([run_id = std::move(run_id), selection](
                              const Journal& journal) { return journal.assess(run_id, selection); },
                          std::move(handler));
}

bool JournalWorker::try_approve_spindle(std::string operation_id, WriteHandler handler) {
    return state_->submit([operation_id = std::move(operation_id)](
                              Journal& journal) { return journal.approve_spindle(operation_id); },
                          std::move(handler));
}

bool JournalWorker::try_record_managed_plan(core::ManagedRunEvidence plan, WriteHandler handler) {
    return state_->submit(
        [plan = std::move(plan)](Journal& journal) { return journal.record_managed_plan(plan); },
        std::move(handler));
}

bool JournalWorker::try_append(core::JobRecord record, WriteHandler handler) {
    return state_->submit(
        [record = std::move(record)](Journal& journal) { return journal.append(record); },
        std::move(handler));
}

bool JournalWorker::try_append_power(core::PowerRecord record, WriteHandler handler) {
    return state_->submit([record = std::move(record)](
                              const Journal& journal) { return journal.append_power(record); },
                          std::move(handler));
}

bool JournalWorker::try_previous_outage(std::string machine_id, OutageHandler handler) {
    return state_->submit(
        [machine_id = std::move(machine_id)](const Journal& journal) {
            return journal.previous_outage(machine_id);
        },
        std::move(handler));
}

bool JournalWorker::try_inspect(std::string run_id, InspectHandler handler) {
    return state_->submit(
        [run_id = std::move(run_id)](const Journal& journal) { return journal.inspect(run_id); },
        std::move(handler));
}

}  // namespace sentinel::io
