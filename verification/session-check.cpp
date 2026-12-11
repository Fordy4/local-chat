#include "session.h"
#include "chat-template.h"
#include "engine.h"
#include <array>
#include "text-stream.h"
#include <io.h>
#include <atomic>
#include "gguf.h"

#include <windows.h>
#include <psapi.h>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

void check_renderer_values();
void check_native_chat(const std::filesystem::path &);
void check_fixture_fidelity(const std::filesystem::path &, const std::filesystem::path &);
using namespace local_chat;
using namespace std::chrono_literals;
namespace {
constexpr auto MiB = 1ull << 20;

void require(bool condition, const std::string & message) {
    if (!condition) throw std::runtime_error(message);
}

void expect_error(auto test, std::string_view fragment) {
    try {
        test();
    } catch (const std::runtime_error & error) {
        require(std::string_view(error.what()).find(fragment) != std::string_view::npos, error.what());
        return;
    }
    throw std::runtime_error("Expected failure: " + std::string(fragment));
}

constexpr std::string_view plain_template =
    "{% for message in messages %}[{{ message.role }}] {{ message.content }}\n{% endfor %}"
    "{% if add_generation_prompt %}[assistant] {% endif %}";

void stream_checks() {
    const std::string text = "é<<think>🧠漢</think>✓</thi";
    for (size_t cut = 0; cut <= text.size(); ++cut) {
        detail::TextStream stream;
        auto visible = stream.feed(std::string_view(text).substr(0, cut));
        visible += stream.feed(std::string_view(text).substr(cut));
        visible += stream.feed("\xe2" "a");
        visible += stream.feed("\xf0\x9f");
        visible += stream.finish(true);
        require(visible == text + "�a", "Literal text, fragmented Unicode or truncation changed");
    }
}

void template_checks() {
    detail::ChatTemplate plain{std::string(plain_template)};
    const auto prompt = plain.render(Conversation{{{Role::system,"Brief"},{Role::user,"Hello"}}});
    require(prompt.text == "[system] Brief\n[user] Hello\n[assistant] ", "Generic prompt mismatch");
    detail::ChatTemplate typed("{% for m in messages %}{% if m.role != 'system' %}{{ m.content[0].text }}{% endif %}{% endfor %}|A");
    Conversation explicit_system{{{Role::system, "Brief."}, {Role::user, "Hi"}}};
    require(typed.render(explicit_system).text == "Brief.\nHi|A" && explicit_system.messages.front().content == "Brief.",
            "Typed system-role merge or canonical history changed");
    Conversation large{{{Role::user, std::string(524289, 'a')}}};
    require(plain.render(large).text.size() > 524288, "Large text lost");
    detail::ChatTemplate fixed("{% for m in messages %}{{ m.content }}{% endfor %}|A");
    Conversation many;
    for (size_t i = 0; i < 513; ++i) many.messages.push_back({i % 2 ? Role::assistant : Role::user, "x"});
    require(fixed.render(many).text == std::string(513, 'x') + "|A", "Fixed boundary or history lost");
    for (auto tag : {"{{ messages[ }}", "{% include 'local' %}", "{% macro f() %}"}) {
        bool rejected = false;
        try { detail::ChatTemplate invalid(tag); }
        catch (const std::exception &) { rejected = true; }
        require(rejected, "Malformed or unsupported native template accepted");
    }
    for (auto source : {"{{ range(1048577) }}", "{{ 'x' * 16777217 }}"}) {
        bool rejected = false;
        try { detail::ChatTemplate guarded(source); guarded.render(many); }
        catch (const std::exception &) { rejected = true; }
        require(rejected, "Unbounded range or repetition");
    }
    require(fixed.render(many).text.size() == 515, "Renderer recovery failed");
    std::atomic_bool stop{true};
    bool cancelled = false;
    try { fixed.render(many, &stop); } catch (const detail::Interrupted &) { cancelled = true; }
    require(cancelled, "Expected render cancellation");
    bool oversized = false;
    try { detail::ChatTemplate excess(std::string((1u << 20) + 1, 'x')); }
    catch (const std::length_error &) { oversized = true; }
    require(oversized, "Expected source byte boundary");
    const auto body = std::string(1u << 20, 'x');
    const std::string tail = "#}{{ messages[0].content }}";
    detail::ChatTemplate boundary("{#" + body.substr(2 + tail.size()) + tail);
    require(boundary.render(many).text == "x", "Exact source boundary failed");
}

struct Run {
    Event terminal;
    std::string answer, reasoning;
};

Run drain(Session & session, std::optional<std::uint64_t> request, auto inspect) {
    require(request.has_value(), "Command unexpectedly refused");
    Run run;
    const auto deadline = std::chrono::steady_clock::now() + 180s;
    while (std::chrono::steady_clock::now() < deadline) {
        auto event = session.poll();
        if (!event) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        require(event->request == *request, "Event associated with wrong command");
        if (!event->text.empty()) {
            require(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, event->text.data(),
                static_cast<int>(event->text.size()), nullptr, 0) != 0, "Invalid UTF-8 event");
        }
        inspect(*event);
        switch (event->type) {
            case EventType::answer: if (event->replace_text) run.answer.clear(); run.answer += event->text; break;
            case EventType::reasoning: if (event->replace_text) run.reasoning.clear(); run.reasoning += event->text; break;
            case EventType::prefill:
            case EventType::generating: break;
            default:
                run.terminal = std::move(*event);
                return run;
        }
    }
    throw std::runtime_error("Inference session timed out");
}

Run drain(Session & session, std::optional<std::uint64_t> request) {
    return drain(session, request, [](const Event &) {});
}

Conversation arithmetic(bool thinking = false) {
    Conversation conversation{{{Role::system, "Answer briefly."}, {Role::user, "What is 1+1? Reply with just the digit."},
        {Role::assistant, "2", "One plus one is two."}, {Role::user, "What is 2+2? Reply with just the digit."}}, thinking};
    conversation.sampling.output_tokens = thinking ? 224 : 16;
    conversation.sampling.temperature = 0;
    conversation.sampling.repetition_penalty = 1;
    return conversation;
}

void check_four(const Run & run, bool reasoning) {
    require(run.terminal.type == EventType::finished && run.terminal.finish == Finish::end_of_generation, "Generation failed: " + run.terminal.text);
    require(run.terminal.output && run.terminal.output->replayable && !run.terminal.output->partial &&
        run.terminal.output->bytes_complete && run.terminal.output->eog_token.has_value() &&
        run.terminal.output->assistant.content == run.answer &&
        run.terminal.output->assistant.reasoning.value_or("") == run.reasoning &&
        !run.terminal.output->bytes.empty() && run.terminal.statistics &&
        run.terminal.output->tokens.size() == run.terminal.statistics->generated_tokens, "Native history mismatch");
    const auto first = run.answer.find_first_not_of(" \r\n\t");
    require(first != std::string::npos && run.answer[first] == '4' &&
            run.answer.find_first_not_of(" \r\n\t", first + 1) == std::string::npos, "Multi-turn arithmetic differed");
    require((!run.reasoning.empty()) == reasoning, "Unexpected reasoning channel content");
}

void stats(std::string_view label, const Run & run) {
    require(run.terminal.statistics.has_value(), "Missing statistics");
    const auto & s = run.terminal.statistics.value();
    auto mib = [](auto bytes) { return bytes ? std::to_string(*bytes / MiB) : "unavailable"; };
    require(s.queued_answer_bytes == run.answer.size() && s.queued_reasoning_bytes == run.reasoning.size() &&
        s.completed_decode_steps <= s.generated_tokens, "Terminal stream accounting mismatch");
    std::cout << label << " prompt=" << s.prompt_tokens << " processed=" << s.processed_tokens
              << " sampled_output_tokens=" << s.generated_tokens << " completed_decodes=" << s.completed_decode_steps
              << " queued_answer_bytes=" << s.queued_answer_bytes << " queued_reasoning_bytes=" << s.queued_reasoning_bytes
              << " capacity=" << s.context_capacity << " prompt_tps=" << s.prompt_tokens_per_second
              << " decode_tps=" << s.generation_tokens_per_second << " ttft="
              << (s.first_token_seconds ? std::to_string(*s.first_token_seconds) : "unavailable")
              << " generation_s=" << s.generation_seconds << " working_MiB=" << mib(s.memory.working_set)
              << " private_MiB=" << mib(s.memory.private_commit);
    if (s.memory.gpu) {
        const auto & g = *s.memory.gpu;
        std::cout << (g.vulkan_budget ? " remaining_heap_budget_MiB=" : " device_free_MiB=") << mib(g.free)
                  << " device_capacity_MiB=" << mib(g.total) << " native_weights_MiB=" << g.weights / MiB
                  << " native_context_MiB=" << g.context / MiB << " native_compute_MiB=" << g.compute / MiB;
    }
    std::cout << std::endl;
}

ModelInfo loaded(Session & session, const std::filesystem::path & path, const ModelSettings & settings = {}) {
    auto run = drain(session, session.load(path, settings));
    require(run.terminal.type == EventType::loaded && run.terminal.model, "Load error: " + run.terminal.text);
    auto info = *run.terminal.model;
    require(info.context == settings.context && info.vocabulary_size > 0 && info.training_context >= info.context &&
            info.thinking_control, "Unusable model metadata");
    std::cout << info.backend << ' ' << info.gpu << " context=" << info.context << " native_context=" << info.native_context
              << " layers=" << info.gpu_layers << '/' << info.offloadable_layers << " flash=" << info.flash
              << " threads=" << info.threads << " placement=" << info.placement_note << std::endl;
    std::cout << "attention K/V=" << info.attention_k << "/" << info.attention_v << " recurrent=" << info.recurrent_state << std::endl;
    require(info.recurrent_state == "f32" && info.attention_k != "unavailable" && info.attention_v != "unavailable", "Expected hybrid cache observations");
    return info;
}

void cancel_on(Session & session, Conversation conversation, EventType when) {
    const auto request = session.generate(std::move(conversation));
    bool launched = false;
    std::atomic_bool cancelled{false}, overlap_rejected{false};
    std::jthread caller;
    const auto run = drain(session, request, [&](const Event & event) {
        if (event.type == when && !launched) {
            launched = true;
            caller = std::jthread([&] {
                const bool prefill = when == EventType::prefill;
                if (prefill) std::this_thread::sleep_for(80ms);
                overlap_rejected = !session.unload().has_value() && !session.regenerate().has_value();
                const auto expected = prefill ? State::prefill : State::generating;
                if (session.state() == expected) cancelled = session.cancel(*request);
            });
        }
    });
    if (caller.joinable()) caller.join();
    require(launched && cancelled && overlap_rejected && run.terminal.type == EventType::cancelled,
            "Cross-thread cancellation or command exclusion failed");
    const auto & s = run.terminal.statistics.value();
    if (when == EventType::prefill)
        require(s.processed_tokens < s.prompt_tokens && s.generated_tokens == 0, "Prefill stop missed");
    else
        require(s.generated_tokens > 0, "Generation stop occurred before any token");
    stats(when == EventType::prefill ? "cancel-prefill" : "cancel-generation", run);
}

void cap_memory() {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    require(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory), memory.cb),
            "Could not query process commit");
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.ProcessMemoryLimit = memory.PrivateUsage + 1024 * MiB;
    const bool applied = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
        AssignProcessToJobObject(job, GetCurrentProcess());
    if (job) CloseHandle(job);
    require(applied, "Could not apply process-local memory cap");
}

void fixture_template_checks(const std::filesystem::path & path) {
    detail::ModelFiles files(path);
    auto file = files.open();
    std::unique_ptr<gguf_context, decltype(&gguf_free)> meta(
        gguf_init_from_file_ptr(file.get(), {true, nullptr}), gguf_free);
    require(meta != nullptr, "Could not read fixture template");
    const auto key = gguf_find_key(meta.get(), "tokenizer.chat_template");
    require(key >= 0 && gguf_get_kv_type(meta.get(), key) == GGUF_TYPE_STRING, "Missing fixture template");
    detail::ChatTemplate chat(gguf_get_val_str(meta.get(), key));
    for (const bool thinking : {false, true}) {
        const std::string suffix = thinking ? "<|im_start|>assistant\n<think>\n" :
                                              "<|im_start|>assistant\n<think>\n\n</think>\n\n";
        const std::string user = "<|im_start|>user\nHello<|im_end|>\n";
        const std::string system = "<|im_start|>system\nBe brief.<|im_end|>\n";
        const auto one = chat.render(Conversation{{{Role::user, "  Hello  "}}, thinking});
        const auto two = chat.render(Conversation{{{Role::system, "  Be brief. "}, {Role::user, "  Hello  "}}, thinking});
        const auto many = chat.render(Conversation{{{Role::system, "  Be brief. "}, {Role::user, "  Hello  "},
            {Role::assistant, "<think>old reasoning</think> Hi."}, {Role::user, " Again? "}}, thinking});
        require(one.text == user + suffix && two.text == system + user + suffix &&
            many.text == system + user + "<|im_start|>assistant\n Hi.<|im_end|>\n"
                "<|im_start|>user\nAgain?<|im_end|>\n" + suffix &&
            one.native.supports_thinking && one.thinking_enabled == thinking,
            "Production renderer did not match the fixture prompt bytes");
    }
    std::cout << "six production fixture rendering goldens passed\n";
}

void write_synthetic_shard(const std::filesystem::path & path, std::uint16_t index, std::uint16_t count) {
    std::unique_ptr<gguf_context, decltype(&gguf_free)> meta(gguf_init_empty(), gguf_free);
    gguf_set_val_u16(meta.get(), "split.count", count);
    gguf_set_val_u16(meta.get(), "split.no", index);
    gguf_set_val_u16(meta.get(), "general.architecture", 0); // Wrong scalar type before native ownership transfer.
    std::unique_ptr<ggml_context, decltype(&ggml_free)> tensors(
        ggml_init({ggml_tensor_overhead(), nullptr, true}), ggml_free);
    require(tensors != nullptr, "Could not allocate synthetic tensor header");
    auto * tensor = ggml_new_tensor_1d(tensors.get(), GGML_TYPE_F32, 1);
    ggml_set_name(tensor, "fixture");
    gguf_add_tensor(meta.get(), tensor);
    const auto size = gguf_get_meta_size(meta.get());
    std::vector<char> data(size + GGUF_DEFAULT_ALIGNMENT);
    gguf_get_meta_data(meta.get(), data.data());
    std::ofstream file(path, std::ios::binary);
    require(static_cast<bool>(file.write(data.data(), static_cast<std::streamsize>(data.size()))),
            "Could not write synthetic split metadata");
}

void verify_path_controls(Session & session, const std::filesystem::path & model) {
    const auto invalid = std::filesystem::absolute("build/verification/session-invalid.gguf");
    std::ofstream(invalid, std::ios::binary) << "broken";
    for (const auto & path : {invalid, invalid.parent_path() / L"session-missing.gguf",
            std::filesystem::path(L"\\\\invalid.invalid\\share\\model.gguf"),
            model.parent_path() / L".." / model.parent_path().filename() / model.filename(),
            model.parent_path() / L"CON.gguf", std::filesystem::path(L"model.gguf")}) {
        require(drain(session, session.load(path)).terminal.type == EventType::error,
            "Unexpected acceptance of invalid, missing or nonlocal model path");
    }
    // The harness may stage an ignored junction to the synthetic invalid file.
    const auto junction = invalid.parent_path() / "session-reparse" / invalid.filename();
    require(std::filesystem::exists(junction), "Missing junction fixture");
        expect_error([&] { detail::ModelFiles reparse(junction); }, "redirected");
    const auto directory = invalid.parent_path() / L"session-splits";
    std::filesystem::create_directories(directory);
    const auto first = directory / L"synthetic-é-00001-of-00002.gguf";
    const auto second = directory / L"synthetic-é-00002-of-00002.gguf";
    write_synthetic_shard(first, 0, 2);
    write_synthetic_shard(second, 1, 2);
    for (const auto & shard : {first, second})
        expect_error([&] { detail::ModelFiles rejected(shard); }, "Split GGUF");
    const auto single = directory / L"single.gguf";
    write_synthetic_shard(single, 0, 1);
    detail::ModelFiles pinned(single);
    auto one = pinned.open(), two = pinned.open();
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    auto native = [](FILE * f) { return reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))); };
    require(GetFileInformationByHandle(native(one.get()), &a) && GetFileInformationByHandle(native(two.get()), &b) &&
        a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
        a.nFileIndexLow == b.nFileIndexLow && fgetc(one.get()) == 'G' && ftell(two.get()) == 0,
        "Native streams differ in identity or share their file position");
    HANDLE rename = CreateFileW(directory.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (rename != INVALID_HANDLE_VALUE) CloseHandle(rename);
    require(rename == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION, "Ancestor permits delete access");
    ModelSettings cpu;
    cpu.gpu_layers = 0;
    for (int i = 0; i < 32; ++i) {
        const auto fail = drain(session, session.load(single, cpu));
        require(fail.terminal.type == EventType::error && fail.terminal.text.find("Native model load failed") !=
            std::string::npos, "Expected early native metadata rejection");
    }
    std::cout << "invalid, missing, device, traversing, remote and split paths checked\n";
}
}

int wmain(int argc, wchar_t ** argv) try {
    require(argc >= 2 && argc <= 4, "Usage: session-check MODEL [alloc-failure | fidelity LING_TEMPLATE]");
    const std::filesystem::path path(argv[1]);
    if (argc == 4 && std::wstring_view(argv[2]) == L"fidelity") {
        check_fixture_fidelity(path, argv[3]);
        return 0;
    }
    require(argc <= 3, "Unknown verification option");
    Session session;
    if (argc == 3) {
        require(std::wstring_view(argv[2]) == L"alloc-failure", "Unknown verification option");
        cap_memory();
        ModelSettings cpu;
        cpu.gpu_layers = 0;
        const auto result = drain(session, session.load(path, cpu));
        require(result.terminal.type == EventType::error && session.state() == State::empty &&
                result.terminal.text.find("model load failed") != std::string::npos, "Expected controlled native OOM");
        std::cout << "controlled native allocation failure: " << result.terminal.text << std::endl;
        return 0;
    }

    using namespace local_chat::detail;
    require(supports_generation(true,false,true,false,false) &&
        !supports_generation(true,false,false,false,false) && !supports_generation(true,true,true,false,false) &&
        !supports_generation(true,false,true,true,false) && !supports_generation(true,false,true,false,true) &&
        !supports_generation(false,false,true,false,false), "Synthetic generation profile mismatch");
    require(!sampleable({}) && !sampleable(std::array{-INFINITY}) && !sampleable(std::array{NAN,0.f}) &&
        sampleable(std::array{-INFINITY,0.f}), "Invalid logit profile accepted");
    ModelInfo profile;
    cache_applicability(profile,false,true);
    require(profile.attention_k == "unavailable" && profile.recurrent_state == "unavailable", "Hybrid applicability");
    cache_applicability(profile,false,false);
    require(profile.recurrent_state == "not applicable", "Attention applicability");
    profile = {};
    cache_applicability(profile,true,false);
    require(profile.attention_k == "not applicable" && profile.attention_v == "not applicable" &&
        profile.recurrent_state == "unavailable", "Recurrent applicability");
    Memory::Gpu extreme;
    extreme.weights = UINT64_MAX - 1;
    extreme.context = extreme.compute = 1;
    require(!fits_device_budget(extreme,UINT64_MAX), "Wrapped device estimate");
    extreme.compute = 0;
    require(fits_device_budget(extreme,UINT64_MAX), "Exact device estimate refused");
    check_renderer_values();
    stream_checks();
    template_checks();
    fixture_template_checks(path);
    check_native_chat(path);
    verify_path_controls(session, path);
    ModelSettings invalid;
    invalid.cache = Cache::q8_0;
    invalid.flash = Flash::disabled;
    require(drain(session, session.load(path, invalid)).terminal.type == EventType::error, "Invalid cache accepted");
    expect_error([] { Session overlapping; }, "Only one");

    const auto initial = loaded(session, path);
    auto sampled = arithmetic();
    sampled.sampling = {16, 0.6f, 32, 0.9f, 0.05f, 1.1f, 42};
    sampled.messages.back().content = "Count from 1 to 30, separated by spaces.";
    const auto sampled_once = drain(session, session.generate(sampled));
    const auto sampled_twice = drain(session, session.regenerate());
    require(sampled_once.terminal.type == EventType::finished && sampled_twice.terminal.type == EventType::finished &&
            !sampled_once.answer.empty() && sampled_once.answer == sampled_twice.answer &&
            sampled_once.terminal.statistics.value().effective_seed == 42, "Fixed-seed regeneration did not repeat");
    const bool gpu = !initial.gpu.empty();
#ifdef VERIFY_GPU
    require(gpu && initial.gpu_layers == initial.offloadable_layers, "Automatic full placement expected");
#else
    require(!gpu && initial.gpu_layers == 0, "CPU build used GPU");
#endif
    auto run = drain(session, session.generate(arithmetic(true)));
    check_four(run, true);
    stats("thinking", run);
    const auto repeat = drain(session, session.regenerate());
    require(repeat.answer == run.answer && repeat.reasoning == run.reasoning, "Greedy regeneration changed output");
    stats("thinking-warm", repeat);

    auto longer = arithmetic();
    for (int i = 0; i < 950; ++i) longer.messages.front().content += " Context";
    cancel_on(session, longer, EventType::prefill);
    auto counting = arithmetic(true);
    counting.messages.back().content = "Count from 1 to 200, writing every number.";
    cancel_on(session, counting, EventType::reasoning);
    run = drain(session, session.generate(arithmetic()));
    check_four(run, false);
    stats("after-cancel", run);

    auto overflow = arithmetic();
    overflow.sampling.output_tokens = 4096;
    require(drain(session, session.generate(overflow)).terminal.text.find("exceed the context") != std::string::npos,
        "Context overflow was not diagnosed");
    auto invalid_sampling = arithmetic();
    invalid_sampling.sampling.temperature = std::nanf("");
    require(drain(session, session.generate(invalid_sampling)).terminal.type == EventType::error, "Invalid sampling accepted");
    require(session.state() == State::ready, "Generation error lost the model");

    if (gpu) {
        const auto memory = run.terminal.statistics.value().memory.gpu.value();
        require(memory.free && memory.context && memory.weights && memory.compute, "Missing GPU memory breakdown");
        ModelSettings partial;
        partial.gpu_layers = 16;
        const auto explicit_partial = loaded(session, path, partial);
        require(explicit_partial.gpu_layers == 16, "Manual partial placement did not take effect");
        run = drain(session, session.generate(arithmetic()));
        check_four(run, false);
        stats("manual-partial", run);

        ModelSettings constrained;
        const auto estimated_before_load = *memory.free + memory.weights + memory.context + memory.compute;
        constrained.vram_headroom = estimated_before_load - 1400 * MiB;
        const auto auto_partial = loaded(session, path, constrained);
        require(auto_partial.gpu_layers > 0 && auto_partial.gpu_layers < initial.offloadable_layers,
                "Constrained automatic placement should be partial");
        run = drain(session, session.generate(arithmetic()));
        check_four(run, false);
        stats("automatic-partial", run);
        constrained.vram_headroom = UINT64_MAX;
        const auto no_capacity = drain(session, session.load(path, constrained));
        require(no_capacity.terminal.type == EventType::error &&
                no_capacity.terminal.text.find("Insufficient free VRAM") != std::string::npos,
                "Impossible VRAM budget was not reported");
        ModelSettings manual_full;
        manual_full.gpu_layers = initial.offloadable_layers;
        manual_full.context = 6144;
        manual_full.flash = Flash::enabled;
        manual_full.cache = Cache::q8_0;
        const auto manual = loaded(session, path, manual_full);
        require(manual.gpu_layers == manual.offloadable_layers && manual.flash && manual.requested.cache == Cache::q8_0 && manual.attention_k == "q8_0" && manual.attention_v == "q8_0",
                "Manual full Q8 configuration did not take effect");
        auto extended = arithmetic();
        for (int i = 0; i < 4200; ++i) extended.messages.front().content += " Context";
        const auto long_run = drain(session, session.generate(std::move(extended)));
        check_four(long_run, false);
        require(long_run.terminal.statistics.value().processed_tokens > 4096, "Extended context was not exercised");
        stats("extended-q8", long_run);
    } else {
        ModelSettings invalid_layers;
        invalid_layers.gpu_layers = 1;
        require(drain(session, session.load(path, invalid_layers)).terminal.type == EventType::error,
                "Accepted GPU placement on CPU build");
    }

    require(drain(session, session.unload()).terminal.type == EventType::unloaded &&
            session.state() == State::empty, "Unload did not empty the session");
    require(drain(session, session.regenerate()).terminal.type == EventType::error, "Regeneration survived unload");
    ModelSettings reload_settings;
    if (!gpu) reload_settings.context = 6144;
    loaded(session, path, reload_settings);
    const auto long_run = drain(session, session.generate(std::move(longer)));
    check_four(long_run, false);
    require(long_run.terminal.statistics.value().processed_tokens >= 1000, "Long prefill was not completed");
    stats("after-reload", long_run);

    counting.thinking = false;
    counting.sampling.output_tokens = 512;
    const auto pending = session.generate(std::move(counting));
    require(pending.has_value(), "Could not queue shutdown test");
    const auto until = std::chrono::steady_clock::now() + 20s;
    int streamed_events = 0;
    while (!streamed_events && std::chrono::steady_clock::now() < until) {
        if (auto event = session.poll()) streamed_events += event->type == EventType::answer;
        std::this_thread::sleep_for(1ms);
    }
    require(streamed_events != 0, "Did not reach generation before shutdown");
    // The lifecycle suite also observes the full-queue wait directly under a watchdog.
    std::this_thread::sleep_for(gpu ? 4000ms : 7500ms);
    std::jthread shutdown([&] { session.shutdown(); });
    shutdown.join();
    int queued = 0;
    int dispositions = 0;
    while (auto event = session.poll()) {
        require(event->request == *pending, "Wrong shutdown request ID");
        if (event->type == EventType::interrupted) ++dispositions;
        else ++queued;
    }
    require(dispositions == 1 && !session.cancel(*pending), "Shutdown disposition mismatch");
    require(queued == 64, "Shutdown did not exercise a full event queue");
    require(session.state() == State::closed && !session.load(path), "Shutdown did not close the session");
    std::cout << "Release inference session checks passed" << std::endl;
    return 0;
} catch (const std::exception & error) {
    std::cerr << "session verification: " << error.what() << std::endl;
    return 1;
}
