#include "model-files.h"
#include "engine.h"
#include "llama-model.h"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <new>

// Link the same generated constructor into this verifier only. Interpose at
// the two transfers so native factories and normal destruction remain real.
namespace {
enum class Fault { none, handle, insert, wrapper_alloc, wrapper_member };
Fault fault;
int inserted;
size_t wrapper_size;
bool wrapper_started, inserting;
std::atomic<ptrdiff_t> outstanding;
}
void *operator new(size_t size) {
    if (inserting && fault == Fault::insert) throw std::bad_alloc();
    if (fault == Fault::handle && size == sizeof(llama_sampler)) throw std::bad_alloc();
    if (inserted && fault != Fault::none) {
        if ((fault == Fault::wrapper_member && wrapper_started) ||
            (fault == Fault::wrapper_alloc && size == wrapper_size))
            throw std::bad_alloc();
        if (size == wrapper_size) wrapper_started = true;
    }
    if (auto *ptr = std::malloc(size ? size : 1)) { ++outstanding; return ptr; }
    throw std::bad_alloc();
}
void operator delete(void *ptr) noexcept {
    if (ptr) { --outstanding; std::free(ptr); }
}
void operator delete(void *ptr, size_t) noexcept { ::operator delete(ptr); }

static void checked_add(llama_sampler *chain, llama_sampler *stage) {
    // The second native vector insertion grows capacity on this pinned MSVC build.
    struct EndInsert { ~EndInsert() { inserting = false; } } reset;
    inserting = inserted == 1;
    llama_sampler_chain_add(chain, stage);
    ++inserted;
}
#define llama_sampler_chain_add checked_add
#include "local-chat-sampling.cpp"
#undef llama_sampler_chain_add

using namespace local_chat;
using namespace local_chat::detail;
namespace {
void check(bool passed, const char *error) {
    if (!passed) throw std::runtime_error(error);
}

llama_token pick(common_sampler *s) {
    llama_token_data data[] = {{1, 0.1f, 0}, {2, 0.2f, 0}, {3, 0.3f, 0}};
    llama_token_data_array candidates{data, 3, -1, false};
    llama_sampler_apply(common_sampler_get(s), &candidates);
    check(candidates.selected >= 0 && size_t(candidates.selected) < candidates.size, "Missing native selection");
    return candidates.data[candidates.selected].id;
}

void settings(llama_model *model) {
    model->gguf_kv["general.sampling.sequence"] = "top_k";
    model->gguf_kv["general.sampling.top_k"] = "40";
    Sampling request;
    Statistics defaults;
    auto original = create_sampler(model, request, {}, defaults);
    check(defaults.effective_sampling.top_k == 40 && !defaults.effective_sampling.temperature &&
          !defaults.effective_sampling.repetition_penalty && !defaults.repeat_last_n &&
          defaults.sampler_order.back() == "dist", "Model sampling defaults or stage applicability lost");
    request.temperature = 0;
    request.seed = 42;
    Statistics greedy;
    auto deterministic = create_sampler(model, request, {}, greedy);
    check(greedy.effective_sampling.temperature == 0 && greedy.sampler_order.back() == "greedy" &&
          greedy.requested_sampling.seed == 42 && !greedy.effective_seed, "Greedy stage or seed applicability differs");
    for (int i = 0; i < 32; ++i) check(pick(deterministic.get()) == 3, "Greedy selector missed maximum");
    std::cout << "explicit 0: " << common_sampler_print(deterministic.get()) << "\n";

    auto incompatible = [&](const char *name) {
        Statistics stats;
        try { create_sampler(model, request, {}, stats); }
        catch (const std::exception &e) { if (std::string_view(e.what()).find(name) != std::string_view::npos) return; }
        throw std::runtime_error("Missing sampling incompatibility diagnostic");
    };
    request.repetition_penalty = 1.2f;
    incompatible("repetition penalty");
    request.repetition_penalty.reset();
    request.temperature = 0.7f;
    Statistics first, second;
    auto a = create_sampler(model, request, {}, first);
    auto b = create_sampler(model, request, {}, second);
    check(first.effective_seed == 42 && first.sampler_order.back() == "dist", "Stochastic chain or seed differs");
    for (int i = 0; i < 32; ++i) check(pick(a.get()) == pick(b.get()), "Fixed-seed native selection differs");

    model->gguf_kv["general.sampling.sequence"] = "min_p;top_k";
    model->gguf_kv["general.sampling.min_p"] = "0.3";
    Statistics ordered;
    auto ordered_sampler = create_sampler(model, Sampling{}, {}, ordered);
    check(ordered.sampler_order == std::vector<std::string>{"min-p", "top-k", "dist"} &&
          ordered.effective_sampling.min_p == 0.3f && !ordered.requested_sampling.min_p &&
          !ordered.effective_sampling.temperature, "Unspecified model filter sequence or value changed");

    model->gguf_kv["general.sampling.mirostat"] = "2";
    Statistics alternate;
    auto m = create_sampler(model, request, {}, alternate);
    check(!alternate.effective_sampling.top_k && alternate.effective_sampling.temperature == request.temperature &&
          alternate.sampler_order.back().find("mirostat") != std::string::npos, "Mirostat stages misreported");
    std::cout << "alternate: " << common_sampler_print(m.get()) << "\n";
    request.top_k = 8;
    incompatible("top-k");
    request.top_k.reset();
    request.temperature = 0;
    incompatible("Mirostat");
    std::cout << "ordered model defaults, missing-stage diagnostics and 32 fixed-seed comparisons passed\n";
}

void ownership(llama_model *model) {
    common_params_sampling p;
    p.samplers = {COMMON_SAMPLER_TYPE_TOP_K, COMMON_SAMPLER_TYPE_TEMPERATURE};
    p.seed = 42;
    p.grammar = {COMMON_GRAMMAR_TYPE_USER, "root ::= \"x\""};
    p.reasoning_budget_start = {1};
    p.reasoning_budget_end = {{2}};
    p.reasoning_budget_tokens = 16;
    auto reuse = [&] {
        NativeSampler sampler(common_sampler_init(model, p), common_sampler_free);
        check(pick(sampler.get()) > 0, "Native sampler reuse failed");
    };
    reuse(); // initialize process-lifetime native caches before measuring balance
    wrapper_size = sizeof(common_sampler);
    // Exercise context-to-handle failure directly, independently of vector sizes
    // inside the chain and common wrapper.
    for (bool chain : {false, true}) {
        const auto before = outstanding.load();
        fault = Fault::handle;
        bool failed = false;
        try {
            auto *native = chain ? llama_sampler_chain_init(llama_sampler_chain_default_params())
                                 : llama_sampler_init_top_k(4);
            llama_sampler_free(native);
        } catch (const std::bad_alloc &) { failed = true; }
        fault = Fault::none;
        check(failed && outstanding == before, "Native context-to-handle imbalance");
        reuse();
        check(outstanding == before, "Native handle failure prevented reuse");
    }
    std::cout << "native chain and stage handle failures balanced\n";
    for (const auto &[point, name] : {std::pair{Fault::insert, "native chain insertion"},
             std::pair{Fault::wrapper_alloc, "common wrapper allocation"},
             std::pair{Fault::wrapper_member, "common wrapper member construction"}}) {
        inserted = 0;
        wrapper_started = false;
        const auto before = outstanding.load();
        fault = point;
        bool failed = false;
        try { NativeSampler sampler(common_sampler_init(model, p), common_sampler_free); }
        catch (const std::bad_alloc &) { failed = true; }
        fault = Fault::none;
        check(failed && (point == Fault::insert ? inserted == 1 : inserted >= 3) && outstanding == before, "Sampler ownership allocation imbalance");
        reuse();
        check(outstanding == before, "Post-fault native reuse imbalance");
        std::cout << name << " balanced; subsequent selection passed\n";
    }
}
}

int wmain(int argc, wchar_t **argv) try {
    if (argc != 2) return 1;
    ModelFiles files(argv[1]);
    auto stream = files.open();
    auto params = llama_model_default_params();
    params.vocab_only = true;
    params.n_gpu_layers = 0;
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model(
        llama_model_load_from_file_ptr(stream.get(), params), llama_model_free);
    check(bool(model), "Vocabulary load failed");
    settings(model.get());
    ownership(model.get());
    return 0;
} catch (const std::exception &e) { std::cerr << e.what() << "\n"; return 1; }
