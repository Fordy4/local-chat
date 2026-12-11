#include "chat.h"
#include "storage.h"
#include "text-stream.h"
#include "llama.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace ui {
namespace {
enum class NativeError { none, generic, allocation, architecture, tensor };
std::atomic<NativeError> native_error{};
std::atomic<bool> diagnostic_mode{};
void native_log(ggml_log_level level, const char* line, void*) {
    // Native lines may contain prompts, model metadata or filesystem paths.
    if (level == GGML_LOG_LEVEL_ERROR) {
        if (line && (strstr(line,"allocate") || strstr(line,"out of memory"))) native_error = NativeError::allocation;
        else if (line && strstr(line,"architecture")) native_error = NativeError::architecture;
        else if (line && strstr(line,"tensor")) native_error = NativeError::tensor;
        else {
            auto none = NativeError::none;
            native_error.compare_exchange_strong(none,NativeError::generic);
        }
    }
    if (diagnostic_mode && (level == GGML_LOG_LEVEL_ERROR || level == GGML_LOG_LEVEL_WARN))
        OutputDebugStringW(level == GGML_LOG_LEVEL_ERROR ? L"Local Chat: native error\n" : L"Local Chat: native warning\n");
}
void append_native_detail(std::string& message) {
    switch (native_error.load()) {
    case NativeError::allocation: message += " Native memory allocation failed."; break;
    case NativeError::architecture: message += " The backend reported a model architecture error."; break;
    case NativeError::tensor: message += " The backend reported a tensor error."; break;
    default: break;
    }
}
// Opt-in, fixed-schema verification output. No message text, paths or metadata.
void trace(const char* phase, uint64_t id, int chat, const lc::Event* e = nullptr) {
    if (!diagnostic_mode) return;
    const lc::Statistics* s = e && e->statistics ? &*e->statistics : nullptr;
    std::fprintf(stderr,"phase=%s request=%llu chat=%d event=%d replay=%d prompt=%d sampled=%d decode_tps=%.2f\n",
        phase,static_cast<unsigned long long>(id),chat,e ? static_cast<int>(e->type) : -1,
        e && e->output && e->output->replayable,s ? s->prompt_tokens : 0,s ? s->generated_tokens : 0,
        s ? s->generation_tokens_per_second : 0.);
    std::fflush(stderr);
}
std::string display(std::string_view bytes, bool partial) {
    lc::detail::TextStream stream;
    auto result = stream.feed(bytes);
    result += stream.finish(partial);
    return result;
}
bool eligible(const Turn& turn) {
    return turn.user || (turn.terminal && turn.terminal->output && turn.terminal->output->replayable);
}
std::string title_from(std::string_view input) {
    auto first = input.find_first_not_of(" \t\r\n");
    if (first == input.npos) return "New chat";
    input.remove_prefix(first);
    size_t end = std::min<size_t>(input.find_first_of("\r\n"), 72);
    if (end >= input.size()) return std::string(input);
    while (end && (static_cast<unsigned char>(input[end]) & 0xc0) == 0x80) --end;
    return std::string(input.substr(0,end)) + "…";
}
}

void configure_logging(bool diagnostics) {
    diagnostic_mode = diagnostics;
    storage_diagnostics(diagnostics);
    llama_log_set(native_log, nullptr);
}

void Turn::apply_channel(lc::Event event) {
    bool is_reasoning = event.type == lc::EventType::reasoning;
    auto& channel = is_reasoning ? reasoning : text;
    if (event.replace_text) channel = std::move(event.text);
    else channel += event.text;
    if (!disclosure_changed) expanded = is_reasoning && !channel.empty();
}

bool can_reuse(const lc::ModelInfo& info, const lc::ModelSettings& next) {
    const auto& loaded = info.requested;
    // A newly explicit value can match the observed configuration. A return
    // to automatic placement after a manual load needs the native planner.
    const bool context = next.context == loaded.context || next.context == info.context;
    const bool threads = next.threads == loaded.threads || next.threads == info.threads;
    const bool layers = next.gpu_layers == loaded.gpu_layers || next.gpu_layers == info.gpu_layers;
    const bool flash = next.flash == loaded.flash ||
        (next.flash == lc::Flash::enabled && info.flash) || (next.flash == lc::Flash::disabled && !info.flash);
    return context && threads && layers && flash && next.cache == loaded.cache &&
        next.vram_headroom == loaded.vram_headroom;
}

Thread& Chat::current() {
    return *std::find_if(threads.begin(),threads.end(),[this](const Thread& t){ return t.id == selected; });
}
Chat::Chat() = default;
Chat::~Chat() { shutdown(); }
void Chat::open_storage(Path directory, std::function<void()> wake) {
    if (!selected) new_chat();
    operation = Operation::restoring;
    storage = std::make_unique<Storage>(std::move(directory),std::move(wake));
}
void Chat::save_settings() {
    if (storage && storage_error.empty() && operation != Operation::restoring)
        storage->settings({preferences,idle_minutes,restore_model,sidebar,sidebar_width,last_model},registry);
}
void Chat::save_thread(Thread& t) {
    if (!storage || !storage_error.empty() || operation == Operation::restoring) return;
    if (!t.saved && t.turns.empty() && t.draft.empty() && !t.pinned && t.title=="New chat") return;
    storage->metadata(t,!t.saved);
    t.saved = true;
}
void Chat::draft_changed() {
    if (storage && !draft_due) draft_due = Clock::now()+std::chrono::seconds(1);
}
void Chat::flush_draft() {
    if (draft_due) { draft_due.reset(); save_thread(current()); }
}
void Chat::storage_results() {
    if (!storage) return;
    while (auto result = storage->poll()) {
        if (!result->error.empty()) {
            storage_error = "Storage unavailable. Changes may be unsaved. " + result->error;
            if (operation==Operation::preparing || operation==Operation::restoring) finish_request();
        } else if (result->restored && !closing) {
            auto& state = *result->restored;
            auto& s = state.settings;
            preferences = std::move(s.preferences);
            idle_minutes = s.idle_minutes;
            restore_model = s.restore_model;
            sidebar = s.sidebar;
            sidebar_width = s.sidebar_width;
            last_model = std::move(s.last_model);
            threads = std::move(state.threads);
            registry = std::move(state.registry);
            next_id = 1;
            for (const auto& t : threads) next_id = std::max(next_id,t.id+1);
            selected = 0;
            operation = Operation::idle;
            new_chat();
            current().model = last_model;
            if (restore_model && !last_model.empty()) load();
        } else if (result->admitted && !closing && operation==Operation::preparing) advance();
    }
}
void Chat::new_chat() {
    if (busy()) return;
    flush_draft();
    Thread t;
    t.id = next_id++;
    if (selected) {
        t.model = current().model;
    }
    threads.insert(threads.begin(),std::move(t));
    selected = threads.front().id;
    status_detail.clear();
}
void Chat::select(int id) {
    if (busy() || selected == id || std::none_of(threads.begin(),threads.end(),
        [id](const Thread& t) { return t.id == id; })) return;
    flush_draft();
    selected = id;
    status_detail.clear();
    if (!storage_error.empty()) return;
    if (!current().model.empty()) load();
    else if (resident) unload();
}
void Chat::erase(int id) {
    if (busy() || !storage_error.empty()) return;
    flush_draft();
    if (storage) storage->erase(id);
    std::erase_if(threads,[id](const Thread& t){ return t.id == id; });
    if (selected != id) return;
    if (threads.empty()) {
        selected = 0;
        new_chat();
        if (resident) unload();
    } else select(threads.front().id);
}
void Chat::choose(Path path) {
    if (busy() || path.empty() || !storage_error.empty()) return;
    if (!current().turns.empty() && current().model != path) new_chat();
    current().model = std::move(path);
    const auto& p = current().model;
    if (std::none_of(registry.begin(),registry.end(),[&](auto& m){return m.path == p;}))
        registry.push_back({p,model_name(p)});
    last_model = p;
    save_settings();
    save_thread(current());
    load();
}
std::string Chat::model_name(const Path& path) const {
    for (const auto& model : registry) if (model.path == path) return model.name;
    auto s = path.stem().u8string();
    return {s.begin(),s.end()};
}
void Chat::remove_model(const Path& path) {
    if (busy() || !storage_error.empty()) return;
    if (last_model == path) last_model.clear();
    std::erase_if(registry,[&](const ModelEntry& m){return m.path == path;});
    save_settings();
}
bool Chat::can_send() const {
    if (busy() || !selected || !storage_error.empty()) return false;
    const auto& t = *std::find_if(threads.begin(),threads.end(),[this](auto& item){return item.id == selected;});
    return !t.model.empty() && t.draft.find_first_not_of(" \t\r\n") != t.draft.npos &&
        (t.turns.empty() || eligible(t.turns.back()));
}
void Chat::load() { begin(Intent::select_model); }
void Chat::unload() { begin(Intent::unload); }
void Chat::send(bool regenerate) {
    if (!storage_error.empty()) return;
    if (regenerate) {
        if (busy() || current().turns.empty() || current().turns.back().user) return;
    } else if (!can_send()) return;
    begin(regenerate ? Intent::regenerate : Intent::send);
}
void Chat::begin(Intent action) {
    if (busy()) return;
    intent = action;
    owner = selected;
    target = current().model;
    status_detail.clear();
    native_error = NativeError::none;
    deadline.reset();
    if (storage && (action==Intent::send || action==Intent::regenerate)) prepare_generation();
    else advance();
}
void Chat::admit(std::optional<uint64_t> id, Operation op) {
    if (!id) {
        status_detail = "The inference session could not accept this request.";
        finish_request();
        return;
    }
    request = *id;
    operation = op;
    trace(op == Operation::load ? "loading" : op == Operation::unload ? "unloading" : "submitted",request,owner);
}
void Chat::advance() {
    if (closing) { finish_request(); return; }
    if (!storage_error.empty() && (intent==Intent::send || intent==Intent::regenerate)) { finish_request(); return; }
    if (resident && (intent == Intent::unload || loaded_path != target ||
        !can_reuse(*resident,preferences.model))) {
        admit(session.unload(),Operation::unload);
        return;
    }
    if (intent == Intent::unload || target.empty()) { finish_request(); return; }
    if (!resident) { admit(session.load(target,preferences.model),Operation::load); return; }
    if (intent == Intent::select_model) { finish_request(); return; }
    if (prepared) submit_prepared();
    else prepare_generation();
}
std::optional<lc::Conversation> generation_request(const Thread& t,const Preferences& preferences,bool regen) {
    if (regen && (t.turns.empty() || t.turns.back().user)) return {};
    lc::Conversation snapshot;
    snapshot.sampling = preferences.sampling;
    snapshot.thinking = preferences.thinking;
    if (!preferences.system.empty()) snapshot.messages.push_back({lc::Role::system,preferences.system});
    const size_t count = t.turns.size() - (regen ? 1 : 0);
    for (size_t i = 0; i < count; ++i) {
        const auto& turn = t.turns[i];
        if (turn.user) snapshot.messages.push_back({lc::Role::user,turn.text});
        else if (eligible(turn)) snapshot.messages.push_back(turn.terminal->output->assistant);
        else return {};
    }
    if (!regen) snapshot.messages.push_back({lc::Role::user,t.draft});
    return snapshot;
}
void Chat::prepare_generation() {
    auto& t = current();
    const bool regen = intent == Intent::regenerate;
    auto snapshot = generation_request(t,preferences,regen);
    if (!snapshot) {
        t.notice = "Cannot continue faithfully. Regenerate the last reply or start a new chat.";
        finish_request();
        return;
    }
    // Prepare storage before admission so the returned request always has a destination.
    Turn assistant;
    assistant.system_prompt = preferences.system;
    assistant.model_settings = preferences.model;
    std::string title;
    if (!regen) {
        if (t.turns.empty() && t.title == "New chat") title = title_from(t.draft);
        t.turns.reserve(t.turns.size()+2);
    }
    assistant.sampling = snapshot->sampling;
    assistant.thinking = snapshot->thinking;
    before_send = t;
    t.notice.clear();
    previously_saved = t.saved;
    prepared = std::move(snapshot);
    draft_due.reset();
    t.activity = std::chrono::system_clock::now().time_since_epoch().count();
    if (regen) replacement = std::move(assistant);
    else {
        if (!title.empty()) t.title = std::move(title);
        Turn user;
        user.user = true;
        user.text.swap(t.draft);
        t.turns.push_back(std::move(user));
        t.turns.push_back(std::move(assistant));
    }
    message_index = t.turns.size()-1;
    if (storage) {
        operation = Operation::preparing;
        storage->begin(t,static_cast<int>(message_index),
            regen ? std::nullopt : std::optional<Turn>(t.turns[message_index-1]),
            regen ? *replacement : t.turns.back());
    } else submit_prepared();
}
void Chat::submit_prepared() {
    auto& t = current();
    auto id = session.generate(std::move(*prepared));
    if (id) {
        prepared.reset();
        before_send = {};
        t.saved = bool(storage);
        stream_changed = false;
        checkpoint_due = Clock::now()+std::chrono::seconds(2);
    }
    admit(id,Operation::generate);
}
void Chat::finish_request() {
    if (prepared) {
        // Model admission or reload failed, or shutdown won before native generation.
        auto& t = current();
        if (!replacement) t.turns.resize(message_index-1);
        static_cast<ThreadInfo&>(t) = std::move(before_send);
        t.saved = previously_saved || !t.draft.empty();
        if (storage && storage_error.empty())
            storage->reject(t,t.saved,static_cast<int>(message_index),replacement.has_value());
        prepared.reset();
    }
    request = 0;
    operation = Operation::idle;
    replacement.reset();
    reset_timer();
}
void Chat::stop() { if (busy()) session.cancel(request); }
void Chat::receive(lc::Event e) {
    if (!busy() || e.request != request || owner != selected) return;
    auto& t = current();
    if (operation == Operation::generate) {
        auto& turn = replacement ? *replacement : t.turns.at(message_index);
        if (e.type == lc::EventType::answer || e.type == lc::EventType::reasoning) {
            const auto& channel = e.type==lc::EventType::answer ? turn.text : turn.reasoning;
            stream_changed |= e.replace_text ? channel!=e.text : !e.text.empty();
            turn.apply_channel(std::move(e));
            return;
        }
        if (e.type == lc::EventType::prefill || e.type == lc::EventType::generating) {
            trace(e.type == lc::EventType::prefill ? "prefill" : "generating",request,owner);
            return;
        }
        trace("terminal",request,owner,&e);
        if (e.output) {
            const auto& msg = e.output->assistant;
            if (e.output->replayable) {
                turn.text = msg.content;
                turn.reasoning = msg.reasoning.value_or("");
            } else {
                const bool uncaptured = msg.content.empty() && !msg.reasoning;
                turn.text = display(uncaptured ? e.output->bytes : msg.content,e.output->partial);
                turn.reasoning = msg.reasoning ? display(*msg.reasoning,e.output->partial) : std::string{};
            }
        }
        if (!turn.disclosure_changed) turn.expanded = false;
        if (e.type == lc::EventType::error) status_detail = e.text.empty() ? "Generation failed." : e.text;
        if (e.type == lc::EventType::error) append_native_detail(status_detail);
        if (replacement && e.type != lc::EventType::finished)
            t.notice = "Regeneration did not finish. Your previous reply was kept.";
        turn.terminal = std::move(e);
        if (replacement) {
            auto& original = t.turns.at(message_index);
            if (turn.terminal->type == lc::EventType::finished) original = std::move(turn);
            else {
                original.attempt_text = turn.terminal->output ? "" : std::move(turn.text);
                original.attempt_reasoning = turn.terminal->output ? "" : std::move(turn.reasoning);
                original.unsuccessful_regeneration = std::move(turn.terminal);
            }
        }
        t.activity = std::chrono::system_clock::now().time_since_epoch().count();
        if (storage) storage->finish(t,static_cast<int>(message_index),t.turns.at(message_index));
        finish_request();
        const auto position = threads.begin()+(&t-threads.data());
        std::rotate(threads.begin(),position,position+1);
    } else if (e.type == lc::EventType::loaded && e.model) {
        trace("ready",request,owner);
        resident = std::move(e.model);
        loaded_path = target;
        for (auto& m : registry) if (m.path == target && !resident->name.empty() && m.name != resident->name) {
            m.name = resident->name;
            save_settings();
        }
        advance();
    } else if (e.type == lc::EventType::unloaded) {
        trace("unloaded",request,owner);
        resident.reset();
        loaded_path.clear();
        advance();
    } else {
        status_detail = e.text.empty() ? "Model operation did not complete." : e.text;
        append_native_detail(status_detail);
        trace("model-failure",request,owner,&e);
        finish_request();
    }
}
void Chat::drain() {
    storage_results();
    while (auto e = session.poll()) receive(std::move(*e));
    if (draft_due && Clock::now() >= *draft_due) flush_draft();
    if (storage && operation == Operation::generate && stream_changed && Clock::now()>=checkpoint_due) {
        const auto& turn = replacement ? *replacement : current().turns.at(message_index);
        storage->checkpoint(owner,static_cast<int>(message_index),turn.text,turn.reasoning);
        stream_changed = false;
        checkpoint_due = Clock::now()+std::chrono::seconds(2);
    }
    if (!busy() && deadline && Clock::now() >= *deadline) unload();
}
void Chat::shutdown() {
    if (closing) return;
    closing = true;
    flush_draft();
    if (operation==Operation::preparing) finish_request();
    deadline.reset();
    session.shutdown();
    while (auto e = session.poll()) receive(std::move(*e));
    if (storage) { storage->close(); storage_results(); }
    resident.reset();
}
void Chat::reset_timer() {
    deadline.reset();
    if (resident && !busy() && !closing && idle_minutes)
        deadline = Clock::now()+std::chrono::minutes(idle_minutes);
}
unsigned long Chat::wait_ms() const {
    if (operation==Operation::preparing || operation==Operation::restoring) return INFINITE;
    if (busy()) return operation == Operation::generate ? 12 : 40;
    auto next = deadline;
    if (draft_due && (!next || *draft_due < *next)) next = draft_due;
    if (!next) return INFINITE;
    auto ms = std::chrono::ceil<std::chrono::milliseconds>(*next-Clock::now()).count();
    return static_cast<unsigned long>(std::max(0LL,ms));
}
std::string Chat::status() const {
    if (!storage_error.empty()) return "Storage unavailable";
    switch (operation) {
    case Operation::restoring: return "Opening chats…";
    case Operation::preparing: return "Saving message…";
    case Operation::load: return "Loading…";
    case Operation::unload: return "Unloading…";
    case Operation::generate: return "Generating · "+resident->backend;
    default: break;
    }
    if (!status_detail.empty()) return "Request failed";
    return resident ? "Ready · "+resident->backend : "Unloaded";
}
} // namespace ui
