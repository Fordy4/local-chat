#pragma once
#include "chat.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

struct sqlite3;
namespace ui {
void storage_diagnostics(bool enabled);
struct SavedSettings {
    Preferences preferences;
    int idle_minutes = 5;
    bool restore_model = false, sidebar = true;
    float sidebar_width = 248;
    Path last_model;
};
struct Restored {
    SavedSettings settings;
    std::vector<ModelEntry> registry;
    std::vector<Thread> threads;
};
struct StorageResult {
    std::optional<Restored> restored;
    bool admitted = false;
    std::string error;
};
class Storage {
public:
    explicit Storage(Path directory, std::function<void()> wake);
    ~Storage();
    void close();
    std::optional<StorageResult> poll();
    void settings(SavedSettings settings, std::vector<ModelEntry> models);
    void metadata(ThreadInfo t, bool first_save);
    void erase(int id);
    void begin(ThreadInfo t, int index, std::optional<Turn> user, Turn assistant);
    void checkpoint(int id, int index, std::string answer, std::string reasoning);
    void finish(ThreadInfo t, int index, Turn assistant);
    void reject(ThreadInfo before, bool existed, int index, bool regeneration);
private:
    using Work = std::function<void(sqlite3*)>;
    struct Command { Work work; bool checkpoint; };
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<Command> queue;
    std::deque<StorageResult> results;
    bool closing = false, failed = false;
    std::function<void()> notify;
    std::thread worker;
    void enqueue(Work work, bool checkpoint = false);
    void publish(StorageResult result);
    void run(Path directory);
};
} // namespace ui
