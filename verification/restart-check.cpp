#include "../app/chat.h"
#include "../app/storage-record.h"
#include "chat-template.h"
#include "model-files.h"
#include <iostream>
#include <string_view>
#include <thread>

namespace {
using namespace ui;
void require(bool test,const char* message) { if (!test) throw std::runtime_error(message); }
void settle(Chat& chat) {
    while (chat.busy()) { chat.drain(); std::this_thread::sleep_for(std::chrono::milliseconds(3)); }
    if (!chat.storage_error.empty()) throw std::runtime_error(chat.storage_error);
}
void close(Chat& chat) {
    chat.shutdown();
    if (!chat.storage_error.empty()) throw std::runtime_error(chat.storage_error);
}
auto native_input(const Path& path,const Thread& t,const Preferences& preferences) {
    lc::detail::ModelFiles files(path);
    auto file=files.open();
    auto params=llama_model_default_params();
    params.vocab_only=true; params.n_gpu_layers=0;
    std::unique_ptr<llama_model,decltype(&llama_model_free)> vocab(
        llama_model_load_from_file_ptr(file.get(),params),llama_model_free);
    require(vocab!=nullptr,"vocabulary load");
    auto request=generation_request(t,preferences,false).value();
    auto prompt=lc::detail::ChatTemplate(*vocab).render(request);
    auto tokens=lc::detail::tokenize_marked(*llama_model_get_vocab(vocab.get()),prompt.text,prompt.input);
    return std::pair(std::move(prompt.text),std::move(tokens));
}
void verify(Path dir,Path fixture) {
    require(dir.is_absolute() && !exists(dir) && exists(dir.parent_path()),"Expected unused test directory");
    configure_logging(false);
    std::pair<std::string,std::vector<llama_token>> before;
    std::string original;
    int saved=0;
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        chat.preferences.sampling.temperature=0.f;
        chat.preferences.sampling.output_tokens=96;
        chat.preferences.system="Answer briefly.";
        chat.preferences.thinking=true;
        chat.save_settings();
        chat.choose(fixture); settle(chat);
        chat.current().draft="What is four plus five?"; chat.send(); settle(chat);
        auto& t=chat.current(); saved=t.id;
        require(t.turns.size()==2 && t.turns.back().terminal->output->replayable,"first generation");
        t.draft="Double the preceding answer."; t.pinned=true; chat.save_thread(t);
        original=record::pack(*t.turns.back().terminal);
        before=native_input(fixture,t,chat.preferences);
        close(chat);
    }
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        require(chat.threads.size()==2 && chat.selected!=saved && chat.current().model==fixture &&
            chat.current().turns.empty() && chat.current().draft.empty() && !chat.resident,"fresh startup selection");
        auto& t=chat.threads.at(1);
        require(t.id==saved && t.pinned && !t.draft.empty() && chat.registry.size()==1,"restored draft and registry");
        require(native_input(fixture,t,chat.preferences)==before,"native follow-up prompt bytes and token IDs differ");
        require(record::pack(*t.turns.back().terminal)==original,"restored terminal differs");
        chat.select(saved); settle(chat);
        chat.preferences.sampling.output_tokens=262144; chat.send(true); settle(chat);
        require(record::pack(*chat.current().turns.back().terminal)==original &&
            chat.current().turns.back().unsuccessful_regeneration->type==lc::EventType::error,"failed regeneration");
        chat.preferences.sampling.output_tokens=96; chat.restore_model=true; chat.save_settings();
        close(chat);
    }
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        require(chat.current().turns.empty() && chat.resident && chat.loaded_path==fixture,"opt-in startup load");
        chat.select(saved); settle(chat); auto& t=chat.current();
        require(record::pack(*t.turns.back().terminal)==original &&
            t.turns.back().unsuccessful_regeneration->type==lc::EventType::error,"failed regeneration after restart");
        chat.send(true); settle(chat);
        require(chat.current().turns.size()==2 && !chat.current().turns.back().unsuccessful_regeneration &&
            chat.current().turns.back().terminal->type==lc::EventType::finished,"successful regeneration replacement");
        chat.unload(); settle(chat); chat.send(); settle(chat);
        require(chat.current().draft.empty() && chat.current().turns.size()==4 &&
            chat.current().turns.back().terminal->type==lc::EventType::finished,"one follow-up across reload");
        close(chat);
    }
    std::cout<<"Restored follow-up matched "<<before.first.size()<<" rendered bytes and "<<before.second.size()
        <<" token IDs. Original native terminal, failed and successful replacement, model reload, clean startup, "
        "draft, pin and opt-in startup loading passed.\n";
}

void verify_model_preference(const Path& dir, const Path& a, const Path& b) {
    require(dir.is_absolute() && !exists(dir) && exists(dir.parent_path()),"Expected unused test directory");
    require(a != b,"Expected two distinct authorized fixtures");
    configure_logging(false);
    int empty_id, history_id;
    std::string original;
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        auto& empty = chat.current();
        empty.title = "No model";
        empty_id = empty.id;
        chat.save_thread(empty);
        chat.new_chat();
        chat.choose(b); settle(chat);
        history_id = chat.selected;
        chat.preferences.sampling.output_tokens = 16;
        chat.current().draft = "What is two plus two?";
        chat.send(); settle(chat);
        auto& turns = chat.current().turns;
        require(turns.size()==2 && turns.back().terminal &&
            turns.back().terminal->type==lc::EventType::finished,"Expected a completed historical reply");
        original = record::pack(*turns.back().terminal);
        close(chat);
    }
    for (bool auto_load : {false,true}) {
        {
            Chat chat; chat.open_storage(dir); settle(chat);
            chat.restore_model = auto_load;
            chat.save_settings();
            chat.choose(a); settle(chat);
            require(chat.current().model==a && chat.resident && chat.loaded_path==a,"Explicit choice A");
            chat.select(history_id); settle(chat);
            require(chat.current().model==b && chat.resident && chat.loaded_path==b,"Browse B and switch weights");
            chat.select(empty_id); settle(chat);
            require(chat.current().model.empty() && !chat.resident && chat.loaded_path.empty(),"Browse and unload");
            close(chat);
        }
        Chat chat; chat.open_storage(dir); settle(chat);
        const auto& fresh = chat.current();
        require(chat.threads.size()==3 && !fresh.saved && fresh.turns.empty() && fresh.draft.empty() &&
            fresh.model==a,"Expected A selected on a clean transient chat");
        require(chat.restore_model==auto_load && chat.resident.has_value()==auto_load &&
            chat.loaded_path==(auto_load ? a : Path{}),"Unexpected startup residency");
        if (auto_load) { chat.choose(b); settle(chat); }
        close(chat);
    }
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        require(chat.current().model==b && chat.resident && chat.loaded_path==b,"Explicit replacement preference");
        chat.remove_model(b);
        require(chat.current().model==b && chat.loaded_path==b && chat.registry.size()==1 &&
            chat.registry.front().path==a,"Registry removal disturbed active selection or other entries");
        close(chat);
    }
    {
        Chat chat; chat.open_storage(dir); settle(chat);
        require(chat.restore_model && !chat.resident && chat.current().model.empty() &&
            !chat.current().saved && chat.registry.size()==1 && chat.registry.front().path==a,
            "Removed preference or model restored");
        chat.select(history_id); settle(chat);
        auto& t = chat.current();
        require(t.model==b && chat.resident && chat.loaded_path==b && t.turns.size()==2 &&
            t.turns.back().terminal && record::pack(*t.turns.back().terminal)==original,
            "Removed registry entry lost its historical association, reply or weights");
        close(chat);
    }
    std::cout<<"A survived browsing B and an unassociated chat in both startup modes. "
        "Explicit B replaced A. Removal cleared the preference and preserved A, the B weights and history.\n";
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if (argc==5 && std::wstring_view(argv[1])==L"--model-preference")
            verify_model_preference(argv[2],argv[3],argv[4]);
        else {
            require(argc==3,"Pass a fresh test directory and authorized fixture, or --model-preference DIR A B");
            verify(argv[1],argv[2]);
        }
        return 0;
    }
    catch (const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
