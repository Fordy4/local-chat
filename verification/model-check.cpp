#define NOMINMAX
#include "fixture-template.h"
#include "stream-check.h"
#include "llama.h"
#include "ggml-backend.h"
#include <psapi.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <memory>
#include <numeric>
#include <span>
#include <stop_token>
#include <vector>

namespace {
using json = nlohmann::json;
using clock_type = std::chrono::steady_clock;
constexpr std::string_view prompt = "Count from 1 to 20, separated by commas. Start at 1.";
template<auto release, class T> auto owned(T * p) {
    return std::unique_ptr<T, decltype(release)>(p, release);
}
void require(bool condition, const char * error) {
    if (!condition) throw std::runtime_error(error);
}
auto open_model(const wchar_t * path) {
    FILE * raw = nullptr;
    require(_wfopen_s(&raw, path, L"rb") == 0 && raw, "could not open selected file for reading");
    return owned<std::fclose>(raw);
}
void emit(const json & row) { std::cout << row.dump() << std::endl; }

PROCESS_MEMORY_COUNTERS_EX usage() {
    PROCESS_MEMORY_COUNTERS_EX p{};
    require(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&p), sizeof(p)),
            "process memory query failed");
    return p;
}

json memory(ggml_backend_dev_t gpu) {
    const auto p = usage();
    json values = {{"working_set", p.WorkingSetSize}, {"peak_working_set", p.PeakWorkingSetSize},
                   {"private_bytes", p.PrivateUsage}};
    if (gpu) {
        size_t available, total;
        ggml_backend_dev_memory(gpu, &available, &total);
        values["device_free"] = available;
        values["device_total"] = total;
    }
    return values;
}

void cap_this_process(HANDLE job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = usage().PrivateUsage + (size_t{1} << 30);
    require(job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
            AssignProcessToJobObject(job, GetCurrentProcess()), "could not isolate allocation test");
}

std::vector<llama_token> tokenize(const llama_vocab * vocab, const std::string & text) {
    const auto len = static_cast<int32_t>(text.size());
    const int n = -llama_tokenize(vocab, text.data(), len, nullptr, 0, false, true);
    require(n > 0 && n < 220, "unexpected token count");
    std::vector<llama_token> ids(n);
    require(llama_tokenize(vocab, text.data(), len, ids.data(), n, false, true) == n, "tokenization failed");
    return ids;
}

void check_unicode(const llama_vocab * vocab) {
    const std::string sample = "Café 漢字 🦊";
    streamed_text stream;
    for (auto id : tokenize(vocab, sample)) {
        char bytes[64];
        int n = llama_token_to_piece(vocab, id, bytes, sizeof(bytes), 0, false);
        require(n >= 0, "Unicode token decoding failed");
        stream.feed(std::string_view(bytes, n));
    }
    stream.finish(false);
    require(stream.answer == sample && stream.reasoning.empty(), "Unicode token round trip failed");
}

void decode(llama_context * ctx, llama_batch_ext * batch, std::span<const llama_token> ids,
            llama_pos start, bool output) {
    llama_batch_ext_clear(batch);
    for (size_t i = 0; i < ids.size(); ++i) {
        llama_pos pos = start + static_cast<llama_pos>(i);
        int idx = llama_batch_ext_add_token(batch, 0, ids[i]);
        require(idx >= 0 && llama_batch_ext_set_pos(batch, idx, &pos) &&
                llama_batch_ext_set_output_logits(batch, idx, output && i + 1 == ids.size()), "invalid batch");
    }
    require(llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch) == 0, "native decode failed");
    llama_synchronize(ctx);
}

enum class stop_at { never, prefill, generation };
json generate(llama_model * model, llama_context * ctx, ggml_backend_dev_t gpu,
              const std::string & text, bool thinking, int limit, stop_at stop, bool fingerprint) {
    const auto vocab = llama_model_get_vocab(model);
    const auto ids = tokenize(vocab, text);
    llama_memory_clear(llama_get_memory(ctx), true);
    auto batch = owned<llama_batch_ext_free>(llama_batch_ext_init(ctx));
    auto sampler = owned<llama_sampler_free>(llama_sampler_init_greedy());
    require(batch && sampler, "batch/sampler allocation failed");
    std::stop_source source;
    const auto token = source.get_token();
    int pos = 0;
    auto start = clock_type::now();
    while (pos < static_cast<int>(ids.size()) && !token.stop_requested()) {
        int count = std::min(stop == stop_at::prefill ? 8 : 64, static_cast<int>(ids.size()) - pos);
        decode(ctx, batch.get(), std::span(ids).subspan(pos, count), pos, pos + count == ids.size());
        pos += count;
        if (stop == stop_at::prefill) source.request_stop();
    }
    const auto seconds = [](auto begin) { return std::chrono::duration<double>(clock_type::now() - begin).count(); };
    double prefill_s = seconds(start);
    json row = {{"prompt_tokens", ids.size()}, {"processed", pos}, {"prompt_tps", pos / prefill_s}};
    if (token.stop_requested()) {
        require(pos > 0 && pos < ids.size(), "prefill stop missed");
        row["cancelled"] = "prefill";
        return row;
    }
    if (fingerprint) {
        const int n = llama_vocab_n_tokens(vocab);
        const auto * logits = llama_get_logits_ith(ctx, -1);
        require(logits && std::all_of(logits, logits + n, [](float v){ return std::isfinite(v); }), "nonfinite logits");
        // Fixed, evenly distributed indices cover the vocabulary without retaining model data.
        for (int i = 0; i < 512; ++i) row["logits"].push_back(logits[i * (n - 1) / 511]);
        // Common probability mass in the leading tokens bounds total variation over the full vocabulary.
        std::vector<int> rank(n);
        std::iota(rank.begin(), rank.end(), 0);
        std::partial_sort(rank.begin(), rank.begin() + 16, rank.end(),
                          [&](int a, int b){ return logits[a] > logits[b]; });
        const double maximum = logits[rank[0]];
        double partition = 0;
        for (int i = 0; i < n; ++i) partition += std::exp(logits[i] - maximum);
        for (int i = 0; i < 16; ++i) {
            auto id = rank[i];
            row["leading"].push_back({{"id", id}, {"probability", std::exp(logits[id] - maximum) / partition}});
        }
    }
    streamed_text stream(thinking);
    bool eog = false;
    int produced = 0, steps = 0;
    start = clock_type::now();
    for (; produced < limit && !token.stop_requested();) {
        const llama_token id = llama_sampler_sample(sampler.get(), ctx, -1);
        if (llama_vocab_is_eog(vocab, id)) { eog = true; break; }
        char piece[1024];
        const int n = llama_token_to_piece(vocab, id, piece, sizeof(piece), 0, true);
        require(n >= 0, "token piece exceeds verifier limit");
        stream.feed(std::string_view(piece, n));
        ++produced;
        if (stop == stop_at::generation && produced == 2) source.request_stop();
        if (!token.stop_requested() && produced < limit) {
            decode(ctx, batch.get(), std::span(&id, 1), pos++, true);
            ++steps;
        }
    }
    const auto generation_s = seconds(start);
    stream.finish(!eog);
    if (stop == stop_at::generation) {
        require(token.stop_requested() && produced == 2, "generation stop missed");
        row["cancelled"] = "generation";
    }
    row.update(json{{"tokens", produced}, {"decode_steps", steps}, {"generation_tps", steps / generation_s},
                    {"answer", stream.answer}, {"reasoning", stream.reasoning}, {"eog", eog}, {"memory", memory(gpu)}});
    return row;
}

bool answered_four(const json & row) {
    const auto & answer = row.at("answer").get_ref<const std::string &>();
    const auto first = answer.find_first_not_of(" \r\n\t");
    return first != std::string::npos && answer[first] == '4' &&
           answer.find_first_not_of(" \r\n\t", first + 1) == std::string::npos;
}

void cases(llama_model * model, ggml_backend_dev_t gpu, bool full_suite) {
    const auto request = render_prompt(model, prompt, false);
    auto run = [&](const char * name, llama_flash_attn_type fa, ggml_type type) {
        auto cp = llama_context_default_params();
        cp.n_ctx = 256;
        cp.n_batch = cp.n_ubatch = 64;
        cp.n_threads = cp.n_threads_batch = 4;
        cp.type_k = cp.type_v = type;
        cp.flash_attn_type = fa;
        std::fprintf(stderr, "\nCASE %s\n", name);
        auto ctx = owned<llama_free>(llama_init_from_model(model, cp));
        if (fa == LLAMA_FLASH_ATTN_TYPE_DISABLED && type != GGML_TYPE_F16) {
            require(!ctx, "quantized V with FA off unexpectedly accepted");
            emit({{"case", name}, {"rejected", true}});
            return;
        }
        require(ctx != nullptr, "requested context failed");
        auto row = generate(model, ctx.get(), gpu, request, false, 24, stop_at::never, true);
        require(row["tokens"].get<int>() > 0, "no generated text");
        row["case"] = name;
        emit(row);
        if (std::string_view(name) != "auto-f16") return;
        auto warm = generate(model, ctx.get(), gpu, request, false, 24, stop_at::never, true);
        warm["case"] = "warm-f16";
        emit(warm);
        for (auto stop : {stop_at::prefill, stop_at::generation}) {
            auto cancel = generate(model, ctx.get(), gpu, request, false, 8, stop, false);
            cancel["case"] = "stop";
            emit(cancel);
        }
        auto arithmetic = generate(model, ctx.get(), gpu, render_prompt(model,
            "What is two plus two? Reply with just the digit.", false), false, 12, stop_at::never, false);
        arithmetic["case"] = "arithmetic";
        emit(arithmetic);
        require(answered_four(arithmetic), "arithmetic mismatch");
        auto think = generate(model, ctx.get(), gpu, render_prompt(model, "What is 2+2? Reply with just the digit.", true),
                              true, 220, stop_at::never, false);
        think["case"] = "thinking";
        emit(think);
        require(!think["reasoning"].get<std::string>().empty() && think["eog"].get<bool>() &&
                answered_four(think), "incomplete thinking-to-answer stream");
    };
    run("auto-f16", LLAMA_FLASH_ATTN_TYPE_AUTO, GGML_TYPE_F16);
    if (!full_suite) return;
    run("on-f16", LLAMA_FLASH_ATTN_TYPE_ENABLED, GGML_TYPE_F16);
    run("off-f16", LLAMA_FLASH_ATTN_TYPE_DISABLED, GGML_TYPE_F16);
    run("on-q8", LLAMA_FLASH_ATTN_TYPE_ENABLED, GGML_TYPE_Q8_0);
    run("on-q4", LLAMA_FLASH_ATTN_TYPE_ENABLED, GGML_TYPE_Q4_0);
    run("off-q8", LLAMA_FLASH_ATTN_TYPE_DISABLED, GGML_TYPE_Q8_0);
}
}

int wmain(int argc, wchar_t ** argv) try {
    require(argc == 4, "usage: model-check MODEL {0|16|all} {suite|quick|no-repack|alloc-failure}");
    const std::wstring_view placement(argv[2]), mode(argv[3]);
    require(mode == L"suite" || mode == L"quick" || mode == L"no-repack" || mode == L"alloc-failure", "unknown mode");
    check_stream();
#ifdef EXPECT_GPU
    constexpr const char * gpu_name = EXPECT_GPU;
    require(placement == L"16" || placement == L"all", "invalid GPU layer selection");
#else
    constexpr const char * gpu_name = nullptr;
    require(placement == L"0", "CPU build requires zero GPU layers");
#endif
    require(ggml_backend_reg_count() == (gpu_name ? 2 : 1) && ggml_backend_reg_by_name("CPU"), "unexpected backend registry");
    ggml_backend_dev_t devices[2]{};
    if (gpu_name) {
        auto reg = ggml_backend_reg_by_name(gpu_name);
        require(reg && ggml_backend_reg_dev_count(reg) > 0, "no selected GPU");
        devices[0] = ggml_backend_reg_dev_get(reg, 0);
    }
    llama_backend_init();
    struct cleanup { ~cleanup() { llama_backend_free(); } } backend_guard;
    auto file = open_model(argv[1]);
    auto mp = llama_model_default_params();
    mp.devices = devices;
    mp.n_gpu_layers = placement == L"all" ? -1 : placement == L"16" ? 16 : 0;
    mp.load_mode = LLAMA_LOAD_MODE_MMAP;
    if (mode == L"no-repack") {
        require(!gpu_name, "repacking diagnostic requires CPU build");
        mp.use_extra_bufts = false;
    }
    emit({{"stage","before"}, {"ggml_commit", ggml_commit()},
          {"device", gpu_name ? ggml_backend_dev_description(devices[0]) : "CPU"},
          {"memory", memory(devices[0])}});
    if (mode == L"alloc-failure") {
        require(!gpu_name, "allocation limit requires CPU build");
        auto job = owned<CloseHandle>(CreateJobObjectW(nullptr, nullptr));
        cap_this_process(job.get());
        mp.load_mode = LLAMA_LOAD_MODE_NONE;
        auto failed = owned<llama_model_free>(llama_model_load_from_file_ptr(file.get(), mp));
        require(!failed, "allocation was expected to fail");
        emit({{"stage", "allocation refused"}});
        return 0;
    }
    {
        auto model = owned<llama_model_free>(llama_model_load_from_file_ptr(file.get(), mp));
        require(model != nullptr, "model load rejected");
        check_template(model.get());
        check_unicode(llama_model_get_vocab(model.get()));
        emit({{"stage","loaded"}, {"memory", memory(devices[0])}});
        cases(model.get(), devices[0], mode != L"quick");
    }
    emit({{"stage","unloaded"}, {"memory", memory(devices[0])}});
    file.reset();
    file = open_model(argv[1]);
    auto again = owned<llama_model_free>(llama_model_load_from_file_ptr(file.get(), mp));
    require(again != nullptr, "same-process model reload failed");
    check_unicode(llama_model_get_vocab(again.get()));
    again.reset();
    emit({{"stage","reloaded-and-released"}, {"memory", memory(devices[0])}});
    return 0;
} catch (const std::exception & e) {
    std::fprintf(stderr, "verification error: %s\n", e.what());
    return 1;
}

