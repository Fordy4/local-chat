#include "session.h"
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>

using namespace local_chat;
namespace {
std::mutex mutex;
std::condition_variable changed;
std::string_view gate, fault;
bool arrived, released, closing;
void arm(std::string_view name, std::string_view failure = {}) {
    std::lock_guard lock(mutex);
    gate = name;
    fault = failure;
    arrived = released = closing = false;
}
void wait_for(bool & flag) {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return flag; });
}
void release() {
    std::lock_guard lock(mutex);
    released = true;
    changed.notify_all();
}
void check(bool ok, const char * what) { if (!ok) throw std::runtime_error(what); }
Event terminal(Session & session, uint64_t id) {
    for (;;) {
        if (auto event = session.poll()) {
            check(event->request == id, "Wrong request identity");
            switch (event->type) {
                case EventType::prefill: case EventType::generating:
                case EventType::answer: case EventType::reasoning: continue;
                default: return std::move(*event);
            }
        }
        std::this_thread::yield();
    }
}
Conversation counting() {
    Conversation c{{{Role::user,"Count from 1 to 200, writing every number."}},false};
    c.sampling.temperature = 0;
    return c;
}
void load(Session & session, const std::filesystem::path & path) {
    const auto event = terminal(session, session.load(path).value());
    if (event.type != EventType::loaded) throw std::runtime_error(event.text);
}
}
namespace local_chat {
void worker_checkpoint(const char * name) {
    std::unique_lock lock(mutex);
    if (name == std::string_view("closing")) closing = true;
    if (name == fault) { fault = {}; throw std::bad_alloc(); }
    if (name == gate) {
        arrived = true;
        changed.notify_all();
        if (gate != "full") changed.wait(lock, [] { return released; });
    }
    changed.notify_all();
}
}
int wmain(int argc, wchar_t ** argv) try {
    check(argc == 2, "Expected model path");
    std::filesystem::path path(argv[1]);
    for (std::string_view phase : {"before-pickup","native-progress","prefill-decoded","output-decoded","full"}) {
        arm(phase);
        Session session;
        bool generate = phase == "prefill-decoded" || phase == "output-decoded" || phase == "full";
        if (generate) load(session, path);
        auto id = (generate ? session.generate(counting()) : session.load(path)).value();
        wait_for(arrived);
        std::jthread first([&] { session.shutdown(); });
        wait_for(closing);
        std::jthread second([&] { session.shutdown(); });
        release();
        first.join();
        second.join();
        check(terminal(session,id).type == EventType::interrupted && !session.poll() &&
            !session.cancel(id) && session.state() == State::closed, "Missing or duplicate shutdown disposition");
        std::cout << phase << " interrupted and drained" << std::endl;
    }
    for (bool failure : {false,true}) {
        arm({});
        Session session;
        if (!failure) load(session,path);
        arm("before-terminal");
        auto short_run = counting();
        short_run.sampling.output_tokens = 1;
        auto id = (failure ? session.regenerate() : session.generate(std::move(short_run))).value();
        wait_for(arrived);
        check(session.cancel(id), "Late cancel refused before publication");
        release();
        // Shutdown may meet either side of terminal publication.
        session.shutdown();
        auto event = terminal(session,id);
        check(event.type == (failure ? EventType::error : EventType::finished) &&
            (!failure || !event.text.empty()) && !session.poll(), "Late stop replaced the outcome");
    }
    arm({});
    Session session;
    for (auto fault_point : {"initialize", "diagnostic", "insert"}) {
        if (std::string_view(fault_point) == "insert") load(session,path);
        arm({},fault_point);
        auto id = (std::string_view(fault_point) == "insert" ? session.generate(counting()) : session.regenerate()).value();
        auto result = terminal(session,id);
        check(result.type == EventType::error && !session.cancel(id), "Missing allocation failure disposition");
        if (std::string_view(fault_point) == "diagnostic") check(result.text.empty(), "Expected emergency diagnostic");
        check(terminal(session,session.unload().value()).type == EventType::unloaded, "Worker did not recover");
    }
    auto id = session.unload().value();
    while (session.state() != State::empty) std::this_thread::yield();
    session.shutdown();
    check(terminal(session,id).type == EventType::unloaded && !session.poll(), "Published terminal lost");
    std::cout << "Lifecycle races, allocation faults and recovery passed" << std::endl;
    return 0;
} catch (const std::exception & error) {
    std::cerr << "Lifecycle verification: " << error.what() << std::endl;
    return 1;
}
