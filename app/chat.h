#pragma once
#include "session.h"
#include <chrono>
#include <functional>

namespace ui {
namespace lc = local_chat;
using Clock = std::chrono::steady_clock;
using Path = std::filesystem::path;

struct Preferences {
    lc::ModelSettings model{.context = 8192};
    lc::Sampling sampling{.output_tokens = 4096};
    std::string system;
    std::optional<bool> thinking = false;
};

struct Turn {
    bool user = false;
    std::string text, reasoning; // User input, or display channels for an assistant.
    bool expanded = false, disclosure_changed = false;
    std::chrono::system_clock::time_point created = std::chrono::system_clock::now();
    std::optional<lc::Event> terminal; // Contains the original native record and measurements.
    std::optional<lc::Event> unsuccessful_regeneration;
    // Display-only channels when a failed attempt has no native output.
    std::string attempt_text, attempt_reasoning;
    void apply_channel(lc::Event event);
    lc::ModelSettings model_settings; // Request associated with this response.
    lc::Sampling sampling;
    std::optional<bool> thinking;
    std::string system_prompt; // Effective system message for this assistant request.
};

struct ThreadInfo {
    int id = 0;
    std::string title = "New chat";
    bool pinned = false;
    Path model;
    std::string draft, notice;
    int64_t created = std::chrono::system_clock::now().time_since_epoch().count();
    int64_t activity = created;
};
struct Thread : ThreadInfo {
    std::vector<Turn> turns;
    bool saved = false;
};

struct ModelEntry { Path path; std::string name; };
std::optional<lc::Conversation> generation_request(const Thread&,const Preferences&,bool regenerate);
enum class Operation { idle, restoring, load, unload, preparing, generate };
enum class Intent { select_model, send, regenerate, unload };

// One command at a time. An intent may span unload -> load -> generate.
// Threads cannot be removed or changed while a command is outstanding.
class Storage;
class Chat {
public:
    Chat();
    ~Chat();
    void open_storage(Path directory, std::function<void()> wake = {});
    void save_thread(Thread& t);
    void save_settings();
    void draft_changed();
    std::string storage_error;
    bool sidebar = true;
    float sidebar_width = 248;
    Preferences preferences;
    std::vector<Thread> threads;
    std::vector<ModelEntry> registry;
    int selected = 0;
    std::optional<lc::ModelInfo> resident;
    Path loaded_path;
    Operation operation = Operation::idle;
    std::optional<Turn> replacement;
    std::string status_detail;
    int idle_minutes = 5;
    bool restore_model = false;
    bool busy() const { return operation != Operation::idle; }
    Thread& current();
    void new_chat();
    void select(int id);
    void erase(int id);
    void choose(Path path);
    void remove_model(const Path& path);
    std::string model_name(const Path& path) const;
    void unload();
    void load();
    bool can_send() const;
    void send(bool regenerate = false);
    void stop();
    void drain();
    void shutdown();
    void reset_timer();
    unsigned long wait_ms() const;
    std::string status() const;
private:
    std::unique_ptr<Storage> storage;
    Path last_model;
    std::optional<Clock::time_point> draft_due;
    Clock::time_point checkpoint_due;
    bool stream_changed = false;
    std::optional<lc::Conversation> prepared;
    ThreadInfo before_send;
    bool previously_saved = false;
    void storage_results();
    void prepare_generation();
    void submit_prepared();
    void flush_draft();
    lc::Session session;
    int next_id = 1, owner = 0;
    size_t message_index = 0;
    uint64_t request = 0;
    Intent intent = Intent::select_model;
    Path target;
    bool closing = false;
    std::optional<Clock::time_point> deadline;
    void begin(Intent action);
    void advance();
    void admit(std::optional<uint64_t> id, Operation op);
    void receive(lc::Event event);
    void finish_request();
};
void configure_logging(bool diagnostics);
bool can_reuse(const lc::ModelInfo&, const lc::ModelSettings&);
} // namespace ui
