#include "session.h"

#include "engine.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <variant>

namespace local_chat {
#ifdef LOCAL_CHAT_VERIFY_WORKER
void worker_checkpoint(const char *);
#else
static constexpr void worker_checkpoint(const char *) noexcept {}
#endif
namespace {

constexpr std::size_t queue_capacity = 64;
std::atomic_bool session_exists = false;

struct Load { std::filesystem::path path; ModelSettings settings; };
struct Unload {};
struct Regenerate {};
using Command = std::variant<std::monostate, Load, Unload, Conversation, Regenerate>;

struct BackendLease {
    BackendLease() {
        if (session_exists.exchange(true)) throw std::runtime_error("Only one native inference session may be active");
    }
    ~BackendLease() { release(); }
    void release() {
        if (std::exchange(held, false)) session_exists.store(false);
    }
private:
    bool held = true;
};

bool terminal_event(EventType type) {
    return type == EventType::finished || type == EventType::cancelled || type == EventType::loaded ||
           type == EventType::unloaded || type == EventType::error;
}

} // namespace

struct Session::Impl {
    std::mutex mutex;
    std::mutex join_mutex;
    std::condition_variable changed;
    std::optional<Command> pending;
    std::deque<Event> events;
    std::optional<Event> terminal;
    std::uint64_t serial = 0, active = 0;
    std::atomic_bool stop = false;
    bool closing = false;
    State current = State::empty;
    BackendLease lease;
    void guarded_run() noexcept {
        try { run(); }
        catch (...) {
            const std::lock_guard lock(mutex);
            if (active && !terminal) terminal.emplace(Event{EventType::error, active});
            active = 0;
            pending.reset();
            current = State::closed;
            closing = true;
            changed.notify_all();
        }
    }
    std::thread worker{[this] { guarded_run(); }};

    ~Impl() { shutdown(); }

    std::optional<std::uint64_t> submit(Command command) {
        const std::lock_guard lock(mutex);
        if (closing || active || terminal || serial == UINT64_MAX) return std::nullopt;
        pending.emplace(std::move(command));
        stop.store(false);
        active = ++serial;
        if (std::holds_alternative<Load>(*pending)) current = State::loading;
        if (std::holds_alternative<Unload>(*pending)) current = State::unloading;
        changed.notify_all();
        return active;
    }

    bool publish(Event event) {
        std::unique_lock lock(mutex);
        if (events.size() == queue_capacity) worker_checkpoint("full");
        changed.wait(lock, [&] { return closing || stop.load() || events.size() < queue_capacity; });
        if (closing || (stop.load() && events.size() == queue_capacity)) return false;
        if (event.type == EventType::prefill) current = State::prefill;
        if (event.type == EventType::generating) current = State::generating;
        worker_checkpoint("insert");
        events.push_back(std::move(event));
        return true;
    }

    void run() {
        std::unique_ptr<detail::Backend> backend;
        std::unique_ptr<detail::Engine> model;
        std::optional<Conversation> previous;
        worker_checkpoint("before-pickup");
        for (;;) {
            Command command;
            std::uint64_t request;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return closing || pending.has_value(); });
                if (!pending) break;
                command = std::move(*pending);
                pending.reset();
                request = active;
            }

            Event result{EventType::cancelled, request};
            try {
                worker_checkpoint("initialize");
                if (stop.load()) {
                    result = {EventType::cancelled, request};
                } else if (const auto * load = std::get_if<Load>(&command)) {
                    detail::validate(load->settings);
                    auto files = std::make_unique<detail::ModelFiles>(load->path);
                    if (!backend) backend = std::make_unique<detail::Backend>();
                    if (!stop.load()) {
                        model.reset();
                        previous.reset();
                        auto replacement = std::make_unique<detail::Engine>(*backend, std::move(files), load->settings, stop);
                        if (!stop.load()) {
                            result = {EventType::loaded, request, {}, replacement->info()};
                            model = std::move(replacement);
                        }
                    }
                } else if (std::holds_alternative<Unload>(command)) {
                    model.reset();
                    previous.reset();
                    result = {EventType::unloaded, request};
                } else {
                    if (!model) throw std::runtime_error("Load a model before generating");
                    auto * fresh = std::get_if<Conversation>(&command);
                    if (!fresh && !previous) throw std::runtime_error("No generation is available to regenerate");
                    bool accepted = false;
                    std::size_t answer_bytes = 0, reasoning_bytes = 0;
                    model->generate(fresh ? *fresh : *previous, stop, [&](Event event) {
                        event.request = request;
                        if (terminal_event(event.type)) {
                            if (event.statistics) {
                                event.statistics->queued_answer_bytes = answer_bytes;
                                event.statistics->queued_reasoning_bytes = reasoning_bytes;
                            }
                            result = std::move(event);
                            return true;
                        }
                        if (event.type == EventType::prefill) accepted = true;
                        auto size = event.text.size();
                        auto type = event.type;
                        if (!publish(std::move(event))) return false;
                        if (type == EventType::answer) answer_bytes += size;
                        if (type == EventType::reasoning) reasoning_bytes += size;
                        return true;
                    });
                    if (accepted && fresh) previous = std::move(*fresh);
                }
            } catch (const detail::Interrupted &) {
                result = {EventType::cancelled, request};
            } catch (const std::exception & error) {
                result = {EventType::error, request};
                try { worker_checkpoint("diagnostic"); result.text = error.what(); } catch (...) {}
            } catch (...) {
                result = {EventType::error, request};
            }

            worker_checkpoint("before-terminal");
            {
                const std::lock_guard lock(mutex);
                if (closing && result.type == EventType::cancelled) result.type = EventType::interrupted;
                active = 0;
                current = model ? State::ready : State::empty;
                terminal.emplace(std::move(result));
            }
        }
        model.reset();
        backend.reset();
        const std::lock_guard lock(mutex);
        current = State::closed;
    }

    void shutdown() {
        const std::lock_guard join_lock(join_mutex);
        {
            const std::lock_guard lock(mutex);
            closing = true;
            stop.store(true);
            changed.notify_all();
        }
        worker_checkpoint("closing");
        if (worker.joinable()) worker.join();
        lease.release();
    }
};

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() = default;

std::optional<std::uint64_t> Session::load(std::filesystem::path path, ModelSettings settings) {
    return impl_->submit(Load{std::move(path), settings});
}

std::optional<std::uint64_t> Session::unload() { return impl_->submit(Unload{}); }

std::optional<std::uint64_t> Session::generate(Conversation conversation) {
    return impl_->submit(std::move(conversation));
}

std::optional<std::uint64_t> Session::regenerate() { return impl_->submit(Regenerate{}); }

bool Session::cancel(std::uint64_t request) {
    const std::lock_guard lock(impl_->mutex);
    if (impl_->closing || !request || impl_->active != request || impl_->current == State::unloading) return false;
    impl_->stop.store(true);
    impl_->changed.notify_all();
    return true;
}

std::optional<Event> Session::poll() {
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->events.empty()) {
        auto result = std::move(impl_->events.front());
        impl_->events.pop_front();
        impl_->changed.notify_all();
        return result;
    }
    return std::exchange(impl_->terminal, std::nullopt);
}

State Session::state() const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->current;
}

void Session::shutdown() { impl_->shutdown(); }

} // namespace local_chat
