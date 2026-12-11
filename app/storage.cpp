#include "storage.h"
#include "storage-record.h"
#include "data-directory.h"
#include "sqlite3.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <unordered_map>

namespace ui {
namespace {
std::atomic<bool> diagnostics{};
void check(int code) {
    // sqlite3_errstr only describes the result code; SQL values never enter diagnostics.
    if (code != SQLITE_OK) throw std::runtime_error(std::string("SQLite: ") + sqlite3_errstr(code));
}
void sql(sqlite3* db, const char* query) { check(sqlite3_exec(db,query,nullptr,nullptr,nullptr)); }
class Statement {
    sqlite3_stmt* stmt = nullptr;
    void bind(int i, int64_t n) { check(sqlite3_bind_int64(stmt,i,n)); }
    void bind(int i, std::string_view s) {
        check(sqlite3_bind_blob64(stmt,i,s.empty() ? "" : s.data(),s.size(),SQLITE_TRANSIENT));
    }
public:
    Statement(sqlite3* db, const char* query) { check(sqlite3_prepare_v2(db,query,-1,&stmt,nullptr)); }
    ~Statement() { sqlite3_finalize(stmt); }
    Statement(const Statement&) = delete;
    template<class... Args> void run(const Args&... args) {
        int i = 0;
        (bind(++i,args),...);
        if (row()) record::invalid();
    }
    bool row() {
        auto rc = sqlite3_step(stmt);
        if (rc == SQLITE_DONE) return false;
        if (rc != SQLITE_ROW) check(rc);
        return true;
    }
    int64_t number(int i) {
        if (sqlite3_column_type(stmt,i)!=SQLITE_INTEGER) record::invalid();
        return sqlite3_column_int64(stmt,i);
    }
    std::string bytes(int i) {
        if (sqlite3_column_type(stmt,i)!=SQLITE_BLOB) record::invalid();
        auto data = static_cast<const char*>(sqlite3_column_blob(stmt,i));
        int n = sqlite3_column_bytes(stmt,i);
        if (!data && n) throw std::bad_alloc();
        return {data ? data : "",static_cast<size_t>(n)};
    }
};
int64_t scalar(sqlite3* db, const char* query) {
    Statement stmt(db,query);
    if (!stmt.row()) record::invalid();
    return stmt.number(0);
}
template<class F> void transaction(sqlite3* db, F work) {
    sql(db,"BEGIN IMMEDIATE");
    try { work(); sql(db,"COMMIT"); }
    catch (...) { sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr); throw; }
}
std::string path_bytes(const Path& p) {
    auto u = p.u8string();
    return {u.begin(),u.end()};
}
Path path_from(const std::string& s) { return Path(std::u8string(s.begin(),s.end())); }

void metadata(sqlite3* db, const ThreadInfo& t) {
    Statement(db,"INSERT INTO chats(id,title,pinned,model,draft,notice,created,activity) VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(id) DO UPDATE SET title=excluded.title,pinned=excluded.pinned,model=excluded.model,"
        "draft=excluded.draft,notice=excluded.notice,activity=excluded.activity")
        .run(t.id,t.title,t.pinned,path_bytes(t.model),t.draft,t.notice,t.created,t.activity);
}
void put_turn(sqlite3* db, int id, int index, Turn& turn) {
    Statement(db,"INSERT INTO turns VALUES(?,?,?) ON CONFLICT(chat,pos) DO UPDATE SET data=excluded.data")
        .run(id,index,record::pack(turn));
}
void clear_attempt(sqlite3* db, int id, int index) {
    Statement(db,"DELETE FROM attempt WHERE chat=? AND pos=?").run(id,index);
    if (sqlite3_changes(db)!=1) record::invalid();
}
void setup(sqlite3* db, bool empty_database) {
    sql(db,"PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON; PRAGMA temp_store=MEMORY;"
        "PRAGMA locking_mode=EXCLUSIVE; PRAGMA synchronous=FULL;");
    const auto version = scalar(db,"PRAGMA user_version");
    if (version != 0 && version != 1) throw std::runtime_error("Unsupported database schema version.");
    if (version == 1 && scalar(db,"PRAGMA application_id") != 0x4c434854)
        throw std::runtime_error("Unrecognized conversation database.");
    if (!version && (!empty_database || scalar(db,"SELECT count(*) FROM sqlite_schema")))
        throw std::runtime_error("Unrecognized database schema.");
    sql(db,"PRAGMA journal_mode=PERSIST");
    if (version) return;
    transaction(db,[&] {
        sql(db,R"SQL(
            CREATE TABLE chats(id INTEGER PRIMARY KEY,title BLOB NOT NULL,pinned INTEGER NOT NULL,
                model BLOB NOT NULL,draft BLOB NOT NULL,notice BLOB NOT NULL,created INTEGER NOT NULL,activity INTEGER NOT NULL) STRICT;
            CREATE TABLE turns(chat INTEGER NOT NULL REFERENCES chats ON DELETE CASCADE,pos INTEGER NOT NULL,
                data BLOB NOT NULL,PRIMARY KEY(chat,pos)) STRICT;
            CREATE TABLE attempt(slot INTEGER PRIMARY KEY CHECK(slot=1),chat INTEGER NOT NULL REFERENCES chats ON DELETE CASCADE,
                pos INTEGER NOT NULL,regen INTEGER NOT NULL,request BLOB NOT NULL,answer BLOB NOT NULL,reasoning BLOB NOT NULL) STRICT;
            CREATE TABLE models(path BLOB PRIMARY KEY,name BLOB NOT NULL) STRICT;
            CREATE TABLE settings(slot INTEGER PRIMARY KEY CHECK(slot=1),data BLOB NOT NULL,model BLOB NOT NULL) STRICT;
            PRAGMA application_id=1279477844;
            PRAGMA user_version=1;
        )SQL");
    });
}
Restored restore(sqlite3* db) {
    Restored state;
    std::unordered_map<int,size_t> ids;
    Statement prefs(db,"SELECT data,model FROM settings WHERE slot=1");
    auto& s = state.settings;
    if (prefs.row()) {
        record::unpack(prefs.bytes(0),s.preferences,s.idle_minutes,s.restore_model,s.sidebar,s.sidebar_width);
        if ((s.idle_minutes!=0 && s.idle_minutes!=1 && s.idle_minutes!=5 && s.idle_minutes!=10 && s.idle_minutes!=30) ||
            !std::isfinite(s.sidebar_width)) record::invalid();
        s.last_model = path_from(prefs.bytes(1));
    }
    Statement models(db,"SELECT path,name FROM models ORDER BY rowid");
    while (models.row()) state.registry.push_back({path_from(models.bytes(0)),models.bytes(1)});
    Statement chats(db,"SELECT id,title,pinned,model,draft,notice,created,activity FROM chats ORDER BY activity DESC,id DESC");
    while (chats.row()) {
        auto id = chats.number(0);
        if (id<=0 || id>=INT_MAX-1) record::invalid();
        ids.emplace(static_cast<int>(id),state.threads.size());
        auto& t = state.threads.emplace_back();
        t.id = static_cast<int>(id);
        t.title = chats.bytes(1);
        t.pinned = chats.number(2)!=0;
        t.model = path_from(chats.bytes(3));
        t.draft = chats.bytes(4);
        t.notice = chats.bytes(5);
        t.created = chats.number(6);
        t.activity = chats.number(7);
        t.saved = true;
    }
    auto thread = [&](int64_t id) -> Thread& {
        if (id<=0 || id>=INT_MAX || !ids.contains(static_cast<int>(id))) record::invalid();
        return state.threads[ids.at(static_cast<int>(id))];
    };
    Statement turns(db,"SELECT chat,pos,data FROM turns ORDER BY chat,pos");
    while (turns.row()) {
        auto& list = thread(turns.number(0)).turns;
        if (turns.number(1)!=static_cast<int64_t>(list.size())) record::invalid();
        auto& turn = list.emplace_back();
        record::unpack(turns.bytes(2),turn);
        if (turn.user != bool(list.size()%2) || (!turn.user && !turn.terminal)) record::invalid();
    }
    Statement attempt(db,"SELECT chat,pos,regen,request,answer,reasoning FROM attempt");
    if (attempt.row()) {
        auto& t = thread(attempt.number(0));
        auto pos = attempt.number(1);
        bool regen = attempt.number(2)!=0;
        if (pos<1 || !(pos%2) || pos>=INT_MAX || pos+regen!=static_cast<int64_t>(t.turns.size())) record::invalid();
        Turn pending;
        record::unpack(attempt.bytes(3),pending);
        pending.text = attempt.bytes(4);
        pending.reasoning = attempt.bytes(5);
        lc::Event interrupted{lc::EventType::interrupted};
        interrupted.text = "Generation was interrupted before its native result was saved.";
        if (regen) {
            t.turns.back().unsuccessful_regeneration = std::move(interrupted);
            t.turns.back().attempt_text = std::move(pending.text);
            t.turns.back().attempt_reasoning = std::move(pending.reasoning);
            t.notice = "Regeneration was interrupted. Your previous reply was kept.";
        } else {
            pending.terminal = std::move(interrupted);
            t.turns.push_back(std::move(pending));
        }
        if (attempt.row()) record::invalid();
        put_turn(db,t.id,static_cast<int>(pos),t.turns.back());
        metadata(db,t);
        clear_attempt(db,t.id,static_cast<int>(pos));
    }
    for (const auto& t : state.threads) if (t.turns.size()%2) record::invalid();
    return state;
}
} // namespace

void storage_diagnostics(bool enabled) { diagnostics = enabled; }

Storage::Storage(Path path, std::function<void()> wake) : notify(std::move(wake)),
    worker([this,path=std::move(path)] { run(path); }) {}
Storage::~Storage() { close(); }
void Storage::close() {
    { std::lock_guard lock(mutex); closing = true; }
    ready.notify_one();
    if (worker.joinable()) worker.join();
}
void Storage::run(Path directory) {
    std::optional<DataDirectory> location;
    try {
        location.emplace(std::move(directory));
        sqlite3* raw = nullptr;
        auto name = path_bytes(location->database);
        int rc = sqlite3_open_v2(name.c_str(),&raw,SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_PRIVATECACHE,"win32");
        std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
        check(rc);
        check(sqlite3_busy_timeout(raw,300));
        setup(raw,location->empty_database);
        Restored state;
        transaction(raw,[&]{ state = restore(raw); });
        if (diagnostics) {
            std::fprintf(stderr,"phase=restored chats=%zu models=%zu\n",state.threads.size(),state.registry.size());
            std::fflush(stderr);
        }
        publish({std::move(state)});
        for (;;) {
            Command cmd;
            {
                std::unique_lock lock(mutex);
                ready.wait(lock,[&]{return closing || !queue.empty();});
                if (queue.empty()) break;
                cmd = std::move(queue.front());
                queue.pop_front();
            }
            cmd.work(raw);
        }
    } catch (const std::exception& e) {
        { std::lock_guard lock(mutex); failed = true; queue.clear(); }
        publish({{},false,e.what()});
        std::unique_lock lock(mutex);
        ready.wait(lock,[&]{ return closing; });
    }
}
void Storage::publish(StorageResult result) {
    { std::lock_guard lock(mutex); results.push_back(std::move(result)); }
    if (notify) notify();
}
std::optional<StorageResult> Storage::poll() {
    std::lock_guard lock(mutex);
    if (results.empty()) return {};
    auto result = std::move(results.front());
    results.pop_front();
    return result;
}
void Storage::enqueue(Work work, bool checkpoint) {
    {
        std::lock_guard lock(mutex);
        if (failed || closing) return;
        // Only one generation may stream. Its admission acknowledgement also
        // fences all commands from the previous attempt, even across reloads.
        if (checkpoint) std::erase_if(queue,[](const Command& cmd){ return cmd.checkpoint; });
        queue.push_back({std::move(work),checkpoint});
    }
    ready.notify_one();
}
void Storage::settings(SavedSettings s, std::vector<ModelEntry> models) {
    enqueue([s=std::move(s),models=std::move(models)](sqlite3* db) mutable {
        transaction(db,[&] {
            Statement(db,"INSERT OR REPLACE INTO settings VALUES(1,?,?)").run(
                record::pack(s.preferences,s.idle_minutes,s.restore_model,s.sidebar,s.sidebar_width),path_bytes(s.last_model));
            sql(db,"DELETE FROM models");
            for (auto& m : models) Statement(db,"INSERT INTO models VALUES(?,?)").run(path_bytes(m.path),m.name);
        });
    });
}
void Storage::metadata(ThreadInfo t, bool first_save) {
    enqueue([t=std::move(t),first_save](sqlite3* db) {
        if (first_save) ui::metadata(db,t);
        else Statement(db,"UPDATE chats SET title=?,pinned=?,model=?,draft=?,notice=?,activity=? WHERE id=?")
            .run(t.title,t.pinned,path_bytes(t.model),t.draft,t.notice,t.activity,t.id);
    });
}
void Storage::erase(int id) {
    enqueue([id](sqlite3* db) { Statement(db,"DELETE FROM chats WHERE id=?").run(id); });
}
void Storage::begin(ThreadInfo t, int index, std::optional<Turn> user, Turn assistant) {
    enqueue([this,t=std::move(t),index,user=std::move(user),assistant=std::move(assistant)](sqlite3* db) mutable {
        transaction(db,[&] {
            ui::metadata(db,t);
            if (user) Statement(db,"INSERT INTO turns VALUES(?,?,?)").run(t.id,index-1,record::pack(*user));
            Statement(db,"INSERT INTO attempt VALUES(1,?,?,?,?,x'',x'')").run(t.id,index,!user,record::pack(assistant));
        });
        publish({{},true});
    });
}
void Storage::checkpoint(int id, int index, std::string answer, std::string reasoning) {
    enqueue([id,index,answer=std::move(answer),reasoning=std::move(reasoning)](sqlite3* db) {
        Statement(db,"UPDATE attempt SET answer=?1,reasoning=?2 WHERE chat=?3 AND pos=?4 "
            "AND (answer<>?1 OR reasoning<>?2)").run(answer,reasoning,id,index);
        if (diagnostics && sqlite3_changes(db)) {
            std::fprintf(stderr,"phase=checkpoint chat=%d pos=%d elapsed_ms=%llu\n",id,index,GetTickCount64());
            std::fflush(stderr);
        }
    },true);
}
void Storage::finish(ThreadInfo t, int index, Turn assistant) {
    enqueue([t=std::move(t),index,assistant=std::move(assistant)](sqlite3* db) mutable {
        transaction(db,[&] {
            clear_attempt(db,t.id,index);
            put_turn(db,t.id,index,assistant);
            ui::metadata(db,t);
        });
    });
}
void Storage::reject(ThreadInfo before, bool existed, int index, bool regen) {
    enqueue([before=std::move(before),existed,index,regen](sqlite3* db) {
        transaction(db,[&] {
            clear_attempt(db,before.id,index);
            if (!regen) Statement(db,"DELETE FROM turns WHERE chat=? AND pos=?").run(before.id,index-1);
            if (existed) ui::metadata(db,before);
            else Statement(db,"DELETE FROM chats WHERE id=?").run(before.id);
        });
    });
}
} // namespace ui
