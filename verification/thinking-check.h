// Controller/native comparison included by the app-check harness.
#pragma once
namespace thinking_check {
using namespace ui;
struct Case {
    std::optional<bool> thinking;
    int limit;
    bool followup;
    lc::Event app;
    std::vector<lc::Message> history;
};

lc::Event wait_for(lc::Session& session, lc::EventType type) {
    for (;;) {
        if (auto e = session.poll()) {
            if (e->type == type) return std::move(*e);
            if (e->type == lc::EventType::error) throw std::runtime_error(e->text);
        } else std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
int compare(const Path& model) {
    std::vector<Case> cases;
    const char* greeting = "Hello!";
    const char* question = "What is two plus two?";
    {
        Chat app;
        app.new_chat();
        app.choose(model);
        settle(app);
        check(app.resident.has_value(),"Test model loaded");
        std::cout << "thinking probe=" << app.resident->thinking_control << '\n';
        for (auto mode : {std::optional<bool>{},std::optional(false),std::optional(true)}) {
            for (bool follow : {false,true}) {
                if (mode == true && follow) continue;
                app.new_chat();
                app.preferences.sampling.seed = 42;
                app.preferences.thinking = mode;
                int limit = mode == true ? 8 : 512;
                app.preferences.sampling.output_tokens = limit;
                Case c{mode,limit,follow};
                if (follow) {
                    send(app,question);
                    const auto& previous=terminal(app);
                    std::cout << "History seed reply: finish=" << int(previous.finish)
                        << " answer-bytes=" << previous.output->assistant.content.size()
                        << " reasoning-bytes=" << previous.output->assistant.reasoning.value_or("").size() << '\n';
                    c.history.push_back({lc::Role::user,question});
                    c.history.push_back(terminal(app).output->assistant);
                }
                c.history.push_back({lc::Role::user,greeting});
                app.current().draft=greeting;
                app.send(); settle(app);
                c.app = terminal(app);
                check(c.app.output && c.app.statistics && c.app.type==lc::EventType::finished,"Greeting terminal");
                const auto& msg=c.app.output->assistant;
                check(app.current().turns.back().text==msg.content &&
                    app.current().turns.back().reasoning==msg.reasoning.value_or(""),"Terminal channels reconciled");
                cases.push_back(std::move(c));
            }
        }
    }
    lc::Session native;
    check(native.load(model,Preferences{}.model).has_value(),"Native reference admitted");
    wait_for(native,lc::EventType::loaded);
    bool parity=true;
    for (const auto& c : cases) {
        lc::Conversation request;
        request.messages=c.history;
        request.thinking=c.thinking;
        request.sampling.seed=42;
        request.sampling.output_tokens=c.limit;
        check(native.generate(std::move(request)).has_value(),"Native reference greeting admitted");
        auto e=wait_for(native,lc::EventType::finished);
        const auto& s=*c.app.statistics;
        const auto& cfg=s.effective_sampling;
        const auto& a=*c.app.output;
        const auto& b=e.output.value();
        bool same = e.finish==c.app.finish && a.bytes==b.bytes && a.tokens==b.tokens &&
            a.assistant.content==b.assistant.content && a.assistant.reasoning==b.assistant.reasoning &&
            a.replayable==b.replayable && s.prompt_tokens==e.statistics->prompt_tokens &&
            s.enable_thinking==e.statistics->enable_thinking && s.requested_thinking==c.thinking;
        std::cout << "requested=" << (c.thinking ? (*c.thinking ? "enabled" : "disabled") : "default")
            << " native-input=" << s.enable_thinking << " parser=" << s.parser_supports_thinking
            << " seed=" << s.effective_seed.value_or(0) << " messages=" << c.history.size()
            << " prompt=" << s.prompt_tokens << " limit=" << c.limit << " generated=" << s.generated_tokens
            << " finish=" << int(e.finish) << " reason-bytes=" << a.assistant.reasoning.value_or("").size()
            << " answer-bytes=" << a.assistant.content.size() << " identical=" << same
            << " temp=" << cfg.temperature.value_or(-1) << " k=" << cfg.top_k.value_or(-1)
            << " p=" << cfg.top_p.value_or(-1) << " minp=" << cfg.min_p.value_or(-1)
            << " repeat=" << cfg.repetition_penalty.value_or(-1) << " replay=" << a.replayable << '\n';
        if (c.followup && !c.thinking && a.assistant.reasoning)
            std::cout << "Synthetic multi-turn greeting reasoning:\n" << *a.assistant.reasoning << '\n';
        parity &= same;
        if (c.limit==8) check(c.app.finish==lc::Finish::token_limit,"Short response stopped at its token limit");
    }
    return parity ? 0 : 2;
}
}
