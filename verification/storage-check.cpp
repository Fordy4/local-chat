#include "../app/storage.h"
#include "../app/storage-record.h"
#include "sqlite3.h"
#include <iostream>
#include <fstream>

using namespace ui;
namespace {
void require(bool ok,const char* what) {
    if (!ok) throw std::runtime_error(what);
}
StorageResult next(Storage& storage) {
    for (int i=0;i<2000;++i) {
        if (auto r=storage.poll()) return std::move(*r);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Persistence acknowledgement timed out");
}
Restored opened(Storage& store) {
    auto r=next(store);
    if (!r.error.empty()) throw std::runtime_error(r.error);
    return std::move(r.restored.value());
}
void close_ok(Storage& store) {
    store.close();
    while (auto r=store.poll()) if (!r->error.empty()) throw std::runtime_error(r->error);
}
void alter(const Path& dir,const char* query) {
    auto name=(dir/"chat.sqlite3").u8string();
    sqlite3* db=nullptr;
    int rc=sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()),&db,SQLITE_OPEN_READWRITE,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> owner(db,sqlite3_close);
    require(!rc && !sqlite3_exec(db,query,nullptr,nullptr,nullptr),"Test database setup");
}
void verify(const Path& root) {
    // The driver supplies a fresh, ignored test directory; never open the normal data location.
    require(root.is_absolute() && !exists(root) && exists(root.parent_path()),"Expected a new test directory");
    auto path=root/"records";
    ThreadInfo t;
    t.id=7; t.title="日本語"; t.model=L"synthetic.gguf"; t.pinned=true; t.draft="unsent";
    ThreadInfo other; other.id=2; other.activity=t.activity-10;
    SavedSettings cfg;
    cfg.preferences.system=std::string("sys\0tem",7);
    cfg.preferences.thinking.reset();
    cfg.preferences.sampling={77,0.f,13,.25f,.01f,1.2f,0u};
    cfg.preferences.model={3072,8,0,123456,lc::Flash::enabled,lc::Cache::q8_0};
    cfg.last_model=t.model; cfg.restore_model=true; cfg.sidebar=false; cfg.sidebar_width=211; cfg.idle_minutes=30;
    Turn user; user.user=true; user.text="hi";
    Turn assistant; assistant.system_prompt=cfg.preferences.system;
    assistant.model_settings=cfg.preferences.model; assistant.thinking.reset(); assistant.sampling=cfg.preferences.sampling;
    Turn final=assistant;
    final.text="display"; final.reasoning="why";
    auto& event=final.terminal.emplace(lc::EventType::finished);
    event.request=89; event.finish=lc::Finish::token_limit;
    auto& out=event.output.emplace();
    out.bytes=std::string("\0\xffz",3); out.tokens={42,0,999}; out.eog_token=0;
    out.assistant.content=std::string("x\0y",3); out.assistant.reasoning=""; out.replayable=false;
    out.parse_error="diagnostic"; out.partial=true; out.bytes_complete=false;
    auto& stats=event.statistics.emplace();
    stats.requested_sampling=cfg.preferences.sampling; stats.effective_seed=UINT32_MAX;
    stats.model_sampling_metadata={{"k","v"}}; stats.sampler_order={"stage"}; stats.repeat_last_n=0;
    stats.queued_reasoning_bytes=45; stats.memory.gpu.emplace().total=UINT64_MAX;
    stats.first_token_seconds=.125; stats.requested_thinking=false;
    {
        Storage db(path,{}); require(opened(db).threads.empty(),"fresh state");
        Storage conflict(path,{});
        require(next(conflict).error.find("owns")!=std::string::npos,"exclusive ownership");
        db.settings(cfg,{{t.model,"model"}});
        db.metadata(other,true); db.begin(t,1,user,assistant);
        require(next(db).admitted,"durable admission");
        db.checkpoint(7,1,"superseded","old"); db.finish(t,1,final);
        db.checkpoint(7,1,"stale","stale"); close_ok(db);
    }
    {
        Storage db(path,{}); auto state=opened(db);
        auto& restored=state.threads.at(0);
        require(restored.id==7 && restored.pinned && restored.title==t.title && restored.draft=="unsent" &&
            state.threads.at(1).id==2 && restored.turns.size()==2,"metadata, relationships and order");
        auto& turn=restored.turns.back();
        require(record::pack(turn)==record::pack(final) && turn.terminal->output->bytes==out.bytes &&
            turn.terminal->output->assistant.reasoning==std::string{} && turn.terminal->output->eog_token==0,
            "native record, optional zero, binary and empty channels");
        auto& s=state.settings;
        require(record::pack(s.preferences)==record::pack(cfg.preferences) && s.last_model==cfg.last_model &&
            s.restore_model && !s.sidebar && s.sidebar_width==211 && s.idle_minutes==30 &&
            state.registry.at(0).path==t.model,"settings and registry");
        db.begin(t,1,{},assistant); require(next(db).admitted,"regeneration admission");
        db.checkpoint(7,1,"part","partial reasoning"); close_ok(db);
    }
    {
        Storage db(path,{}); auto state=opened(db);
        auto turn=state.threads.front().turns.back();
        require(turn.unsuccessful_regeneration->type==lc::EventType::interrupted &&
            turn.attempt_reasoning=="partial reasoning" && turn.attempt_text=="part" &&
            record::pack(*turn.terminal)==record::pack(event),"interrupted regeneration preserves original");
        t.title="renamed"; t.pinned=false; db.settings(cfg,{});
        db.begin(t,3,user,assistant); require(next(db).admitted,"second user turn");
        db.checkpoint(7,3,"old answer","old reasoning"); db.checkpoint(7,3,"","new reasoning"); close_ok(db);
    }
    {
        Storage db(path,{}); auto state=opened(db); auto& chat=state.threads.at(0);
        auto& turn=chat.turns.back();
        require(state.registry.empty() && chat.model==t.model && chat.title=="renamed" && !chat.pinned &&
            chat.turns.size()==4 && turn.terminal->type==lc::EventType::interrupted && !turn.terminal->output &&
            turn.text.empty() && turn.reasoning=="new reasoning","checkpoint replacement, interrupted non-replayable state");
        auto bad=t; bad.title="rollback";
        db.begin(bad,1,user,assistant); require(!next(db).error.empty(),"failed duplicate insert");
    }
    {
        Storage db(path,{}); auto state=opened(db); require(state.threads.front().title=="renamed","transaction rollback");
        db.erase(7); db.checkpoint(7,3,"late","late"); db.metadata(t,false); close_ok(db);
    }
    {
        Storage db(path,{}); auto state=opened(db); require(state.threads.size()==1 && state.threads.front().id==2,"delete cascade");
        close_ok(db);
    }
    alter(path,"PRAGMA user_version=99");
    { Storage db(path,{}); require(next(db).error.find("version")!=std::string::npos,"newer schema rejection"); }
    alter(path,"PRAGMA user_version=1");
    { Storage db(path,{}); require(opened(db).threads.at(0).id==2,"data survived unsupported version"); }
    for (auto invalid : {Path(L"relative"),Path(L"\\\\invalid\\share"),root/L".." /L"outside"}) {
        Storage db(invalid,{}); require(!next(db).error.empty(),"rejected invalid path");
    }
    auto bad=root/"corrupt";
    create_directory(bad);
    { std::ofstream file(bad/"chat.sqlite3",std::ios::binary); file<<"unrecognized"; }
    { Storage db(bad,{}); require(!next(db).error.empty(),"corrupt database"); }
    require(file_size(bad/"chat.sqlite3")==12,"corrupt file length preserved");
    auto alias=root/"alias";
    create_directory(alias);
    create_hard_link(bad/"chat.sqlite3",alias/"chat.sqlite3-journal");
    { Storage db(alias,{}); require(!next(db).error.empty(),"aliased journal"); }
    require(file_size(bad/"chat.sqlite3")==12,"aliased journal untouched");
    auto name=(path/"chat.sqlite3").u8string();
    sqlite3* locked=nullptr;
    require(sqlite3_open_v2(reinterpret_cast<const char*>(name.c_str()),&locked,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK,
        "test connection");
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> owner(locked,sqlite3_close);
    require(!sqlite3_exec(locked,"BEGIN EXCLUSIVE",nullptr,nullptr,nullptr),"test exclusive lock");
    { Storage db(path,{}); require(!next(db).error.empty(),"external database lock"); }
    std::cout<<"Fresh schema, lock, exact binary and optional fields, settings, registry, order, draft, "
        "checkpoint/terminal precedence, both interrupted states, rollback, deletion and version checks passed.\n";
}
}
int wmain(int argc,wchar_t** argv) {
    try { require(argc==2,"Pass a new verification directory"); verify(argv[1]); return 0; }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
