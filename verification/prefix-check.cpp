#include "engine.h"
#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace local_chat;
using namespace local_chat::detail;

namespace local_chat {
std::vector<float> first_logits;
void verify_logits(std::span<const float> logits) { first_logits.assign(logits.begin(),logits.end()); }
std::atomic_bool* cancel_flag=nullptr;
std::string_view cancel_at;
bool fail_after_decode=false;
void worker_checkpoint(const char* name) {
    if (cancel_flag && cancel_at==name) *cancel_flag=true;
    if (fail_after_decode && std::string_view(name)=="prefill-decoded") {
        fail_after_decode=false;
        throw std::runtime_error("Injected after native decode");
    }
}
}

namespace {
void check(bool ok,const char* message) { if (!ok) throw std::runtime_error(message); }

Event run(Engine& engine,const Conversation& request,const char* label) {
    Event result{EventType::error};
    first_logits.clear();
    engine.generate(request,false,[&](Event event) { result=std::move(event); return true; });
    check(result.type==EventType::finished && result.output && result.output->replayable,"generation failed");
    const auto& s=*result.statistics;
    std::cout<<label<<" prompt="<<s.prompt_tokens<<" new="<<s.processed_tokens
             <<" reused="<<s.prompt_tokens-s.processed_tokens
             <<" prefill_ms="<<1000*s.processed_tokens/s.prompt_tokens_per_second
             <<" ttft_ms="<<1000*s.first_token_seconds.value_or(0)<<" decode_tps="<<s.generation_tokens_per_second
             <<" ws_MiB="<<(s.memory.working_set.value_or(0)>>20);
    if (s.memory.gpu) std::cout<<" device_free_MiB="<<(s.memory.gpu->free.value_or(0)>>20)
                               <<" native_context_MiB="<<(s.memory.gpu->context>>20);
    std::cout<<std::endl;
    return result;
}

void compare(const Event& warm,const Event& cold,const std::vector<float>& cached) {
    check(!cached.empty() && cached.size()==first_logits.size(),"missing logits");
    double square=0,dot=0,norm_a=0,norm_b=0;
    const double max_a=*std::max_element(cached.begin(),cached.end());
    const double max_b=*std::max_element(first_logits.begin(),first_logits.end());
    double sum_a=0,sum_b=0;
    for (size_t i=0;i<cached.size();++i) {
        const double a=cached[i],b=first_logits[i];
        square+=(a-b)*(a-b); dot+=a*b; norm_a+=a*a; norm_b+=b*b;
        sum_a+=std::exp(a-max_a); sum_b+=std::exp(b-max_b);
    }
    double tv=0;
    for (size_t i=0;i<cached.size();++i)
        tv+=.5*std::abs(std::exp(cached[i]-max_a)/sum_a-std::exp(first_logits[i]-max_b)/sum_b);
    const double rms=std::sqrt(square/cached.size()),cosine=dot/std::sqrt(norm_a*norm_b);
    std::cout<<"full logits="<<cached.size()<<" RMS="<<rms<<" cosine="<<cosine<<" TV="<<tv<<std::endl;
    check(rms<=.15 && cosine>=.999 && tv<=.05,"logit regression");
    check(warm.output->tokens==cold.output->tokens && warm.output->bytes==cold.output->bytes &&
          warm.output->assistant.content==cold.output->assistant.content &&
          warm.output->assistant.reasoning==cold.output->assistant.reasoning &&
          warm.finish==cold.finish && warm.output->eog_token==cold.output->eog_token,"native records differ");
}
void cancel(Engine& engine,const Conversation& request,std::string_view when) {
    std::atomic_bool stop=false;
    cancel_flag=&stop; cancel_at=when;
    EventType last{};
    engine.generate(request,stop,[&](Event event) {
        last=event.type;
        return true;
    });
    cancel_flag=nullptr;
    check(stop && last==EventType::cancelled,"cancel disposition");
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        const bool follow_only=argc==3 && std::wstring_view(argv[2])==L"--follow-only";
        check(argc==2 || follow_only,"Pass one authorized fixture and optionally --follow-only");
        llama_log_set([](ggml_log_level,const char*,void*){},nullptr);
        Backend backend;
        auto open=[&] { return std::make_unique<Engine>(backend,std::make_unique<ModelFiles>(argv[1]),
                                                        ModelSettings{.context=8192},false); };
        for (int lines : {1,170}) {
            auto engine=open();
            const bool attention=engine->info().recurrent_state=="not applicable";
            Conversation request;
            request.thinking=false; request.sampling.temperature=0.f; request.sampling.seed=42;
            request.sampling.output_tokens=32;
            std::string prompt;
            for (int i=0;i<lines;++i) prompt+="The ledger records twelve green bottles on the shelf.\n";
            request.messages.push_back({Role::user,prompt+"How many bottles? Answer briefly."});
            auto first=run(*engine,request,"first");
            request.messages.push_back(first.output->assistant);
            request.messages.push_back({Role::user,"Double the previous number. Answer briefly."});
            auto pair=[&](const char* label,bool expect_reuse) {
                auto warm=run(*engine,request,label);
                auto cached=first_logits;
                engine.reset(); engine=open();
                auto cold=run(*engine,request,"cold");
                check((warm.statistics->processed_tokens<warm.statistics->prompt_tokens)==expect_reuse &&
                      cold.statistics->processed_tokens==cold.statistics->prompt_tokens,"unexpected reuse");
                compare(warm,cold,cached);
            };
            pair("follow",lines>1 && attention);
            if (lines==1 || !attention || follow_only) continue;
            pair("regenerate",true);
            request.sampling.output_tokens=12;
            request.messages.back().content="Count upward in words without stopping.";
            pair("changed budget and final user",true);
            request.thinking=true;
            pair("changed template thinking flag",false);
            request.messages.insert(request.messages.begin(),{Role::system,"Answer in English."});
            pair("changed system",false);
            cancel(*engine,request,"prefill-decoded");
            pair("after stopped prefill",false);
            cancel(*engine,request,"output-decoded");
            pair("after stopped generation",false);
            fail_after_decode=true;
            try { run(*engine,request,"fault"); }
            catch(const std::runtime_error& e) {
                check(std::string_view(e.what())=="Injected after native decode","unexpected decode error");
            }
            check(!fail_after_decode,"decode fault was not reached");
            pair("after injected post-decode failure",false);
            auto oversized=request;
            oversized.sampling.output_tokens=8192;
            bool refused=false;
            try { run(*engine,oversized,"oversized"); } catch(const std::runtime_error&) { refused=true; }
            check(refused,"context capacity");
            request.messages={{Role::user,"Name one planet."}};
            pair("unrelated conversation after refusal",false);
        }
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
