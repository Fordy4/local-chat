#include "../app/chat.h"
#include "../app/storage-record.h"
#include <atomic>
#include <iostream>
#include <thread>

// Verification-only substitution at the metadata boundary. Use the real
// worker, sampling chain and database without modifying the model file.
#define common_init_sampler_from_model read_native_sampling_settings
#include "local-chat-utils.cpp"
#undef common_init_sampler_from_model
namespace { std::atomic<int> failure_mode{0}; }
void common_init_sampler_from_model(const llama_model *model, common_params_sampling &params) {
    read_native_sampling_settings(model, params);
    if (const int mode = failure_mode.load()) {
        params.mirostat = mode;
        params.mirostat_tau = 1e30f;
        params.mirostat_eta = 1e30f;
    }
}

namespace {
using namespace ui;
void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}
void settle(Chat &chat) {
    while (chat.busy()) {
        chat.drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    if (!chat.storage_error.empty()) throw std::runtime_error(chat.storage_error);
}
void finish(Chat &chat) {
    chat.shutdown();
    if (!chat.storage_error.empty()) throw std::runtime_error(chat.storage_error);
}
void verify(const Path &dir, const Path &model) {
    check(dir.is_absolute() && !exists(dir) && exists(dir.parent_path()), "Pass a fresh test data directory");
    int id;
    std::string original, failed;
    {
        Chat chat;
        chat.open_storage(dir); settle(chat);
        chat.preferences.model.context = 512;
        chat.preferences.sampling.output_tokens = 4;
        chat.preferences.sampling.temperature = 0.8f;
        chat.preferences.sampling.seed = 42;
        chat.choose(model); settle(chat);
        chat.current().draft = "Say hello.";
        chat.send(); settle(chat);
        auto &t = chat.current();
        check(t.turns.size() == 2 && t.turns.back().terminal &&
              t.turns.back().terminal->type == lc::EventType::finished, "Baseline completion failed");
        id = t.id;
        for (int mode : {1, 2}) {
            original = record::pack(*t.turns.back().terminal);
            failure_mode = mode;
            chat.send(true); settle(chat);
            auto &attempt = t.turns.back().unsuccessful_regeneration;
            check(attempt && attempt->type == lc::EventType::error &&
                  attempt->text.find("Mirostat") != std::string::npos, "Missing native Mirostat error terminal");
            std::cout << "Mode " << mode << ": " << attempt->text << '\n';
            check(t.turns.size() == 2 && record::pack(*t.turns.back().terminal) == original,
                  "Failed regeneration altered accepted output");
            failed = record::pack(*attempt);
            failure_mode = 0;
            if (mode == 1) {
                chat.send(true); settle(chat);
                check(!t.turns.back().unsuccessful_regeneration && t.turns.back().terminal->type == lc::EventType::finished,
                      "Same-session regeneration failed");
            }
        }
        // Keep the failed regeneration on disk while proving the worker
        // can complete another request on the same resident model.
        chat.new_chat();
        chat.current().draft = "Say hello.";
        chat.send(); settle(chat);
        check(chat.current().turns.size() == 2 && chat.current().turns.back().terminal &&
              chat.current().turns.back().terminal->type == lc::EventType::finished, "Worker did not recover");
        finish(chat);
    }
    {
        Chat chat;
        chat.open_storage(dir); settle(chat);
        chat.select(id); settle(chat);
        auto &t = chat.current();
        check(t.turns.size() == 2 && t.turns.back().terminal && t.turns.back().unsuccessful_regeneration &&
              record::pack(*t.turns.back().terminal) == original &&
              record::pack(*t.turns.back().unsuccessful_regeneration) == failed, "Restart changed persisted records");
        finish(chat);
    }
}
}

int wmain(int argc, wchar_t **argv) {
    try {
        check(argc == 3, "Pass a fresh data directory and an authorized local fixture");
        ui::configure_logging(false);
        verify(argv[1], argv[2]);
        std::cout << "Same-session recovery and exact SQLite restart records passed\n";
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
