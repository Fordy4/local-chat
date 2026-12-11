#include "../app/chat.h"
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace ui;
void check(bool ok, const char* description) {
    if (!ok) throw std::runtime_error(description);
    std::cout << description << '\n';
}
void settle(Chat& app) {
    while (app.busy()) {
        app.drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
}
const lc::Event& terminal(Chat& app) {
    return app.current().turns.back().terminal.value();
}
void send(Chat& app, const char* prompt) {
    app.current().draft = prompt;
    app.send();
    settle(app);
    check(terminal(app).type == lc::EventType::finished && terminal(app).output->replayable,
        "Finished with replayable native history");
}
}

#include "thinking-check.h"

int wmain(int argc, wchar_t** argv) {
    try {
        ui::configure_logging(false);
        if (argc == 3 && std::wstring_view(argv[1]) == L"--thinking") return thinking_check::compare(argv[2]);
        if (argc != 3) throw std::runtime_error("Expected two authorized model paths");
        Turn test;
        test.apply_channel({lc::EventType::answer,1,"old"});
        test.apply_channel({lc::EventType::reasoning,1,"why"});
        lc::Event clear{lc::EventType::answer,1};
        clear.replace_text = true;
        test.apply_channel(std::move(clear));
        check(test.text.empty() && test.reasoning == "why","An empty replacement clears only its channel");
        test.apply_channel({lc::EventType::answer,1,"new"});
        test.apply_channel({lc::EventType::answer,1," answer"});
        check(test.text == "new answer","Append after replacement preserves order");

        Chat app;
        app.new_chat();
        const int first = app.selected;
        check(app.preferences.sampling.output_tokens==4096 && app.preferences.model.context==8192 &&
            app.preferences.thinking==false && app.idle_minutes==5,"Application defaults");
        check(!app.resident && !app.busy(),"Startup empty");
        app.choose(argv[1]);
        settle(app);
        check(app.resident.has_value(),"First model loaded");
        app.preferences.sampling.temperature = 0.f;
        app.preferences.sampling.output_tokens = 96;
        send(app,"Give just the number: 2 + 2.");
        const auto first_raw = terminal(app).output->bytes;
        const auto first_ids = terminal(app).output->tokens;
        app.new_chat();
        auto second = app.selected;
        send(app,"Name one planet.");
        app.current().draft = "Draft in second chat";
        app.preferences.model.threads = app.resident->threads;
        app.preferences.model.gpu_layers = app.resident->gpu_layers;
        app.load();
        check(!app.busy(),"Explicit effective settings reuse the resident context");
        app.select(first);
        check(!app.busy(),"Same model and configuration reused");
        app.send(true);
        settle(app);
        check(app.current().turns.size()==2 && terminal(app).output->tokens == first_ids,
            "Regenerate selected chat after another snapshot");
        app.preferences.sampling.output_tokens = 262144;
        app.send(true);
        settle(app);
        check(terminal(app).output->bytes == first_raw && terminal(app).output->tokens == first_ids &&
            app.current().turns.back().unsuccessful_regeneration->type == lc::EventType::error,
            "Failed regeneration retains original record and failure disposition");
        app.preferences.sampling.output_tokens = 96;
        app.unload(); settle(app);
        check(!app.resident,"Manual unload");
        app.current().draft = "Add one to the preceding answer.";
        app.preferences.system = "Reply briefly.";
        app.send();
        check(app.operation == Operation::load && app.current().turns.size()==2,"Pending follow-up reloads without early insertion");
        app.select(second);
        app.erase(first);
        app.new_chat();
        check(app.selected == first,"Busy selection and new chat leave owner intact");
        settle(app);
        check(app.current().turns[1].system_prompt.empty() && app.current().turns.back().system_prompt=="Reply briefly.",
            "Explicit system change applies prospectively");
        check(app.current().turns.size()==4 && app.current().turns[1].terminal->output->tokens == first_ids &&
            terminal(app).type == lc::EventType::finished && app.current().draft.empty(),"Single follow-up after reload");
        app.select(second);
        check(app.current().draft == "Draft in second chat","Other conversation retained its draft");
        app.preferences.model.gpu_layers.reset();
        app.preferences.thinking = true;
        app.choose(argv[2]); settle(app);
        check(app.resident && app.loaded_path == argv[2] && app.current().turns.empty(),"Second model gets a separate chat");
        check(app.preferences.thinking == true && app.preferences.sampling.temperature == 0.f &&
            app.preferences.system=="Reply briefly.", "Universal overrides survived model and chat selection");
        app.preferences.model.gpu_layers=2048;
        app.load(); settle(app);
        check(!app.resident && app.status_detail.find("exceed the model layer count")!=std::string::npos &&
            app.preferences.model.gpu_layers==2048 && app.preferences.thinking==true,
            "Incompatible layer count reports native failure and retains the request");
        app.preferences.model.gpu_layers.reset();
        app.preferences.thinking.reset();
        app.load(); settle(app);
        send(app,"Reply with one word.");
        app.choose(std::filesystem::current_path()/"local-chat-verification-missing.gguf"); settle(app);
        check(!app.resident && !app.status_detail.empty(),"Missing model leaves recoverable failure");
        app.select(first); settle(app);
        check(app.resident && app.loaded_path == argv[1],"Selected conversation recovers its model");
        app.remove_model(Path(argv[1]));
        check(app.current().model == argv[1] && app.current().turns.size()==4,"Registry removal preserves association and history");
        auto& record = *app.current().turns.back().terminal->output;
        record.replayable = false;
        app.current().draft = "must stay a draft";
        app.send();
        check(!app.busy() && app.current().turns.size()==4 && !app.can_send(),"Ineligible terminal blocks continuation");
        app.send(true); settle(app);
        check(terminal(app).type == lc::EventType::finished && terminal(app).output->replayable,"Regeneration repairs latest ineligible turn");
        app.shutdown();
        check(!app.resident,"Orderly shutdown released resident");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
