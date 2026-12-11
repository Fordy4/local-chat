#include "engine.h"
#include "native-output.h"
#include "sampling.h"

#include "ggml-backend.h"
#include "llama-context.h"
#include "llama-ext.h"
#include "llama-model.h"
#include "llama-kv-cache-iswa.h"

#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <string_view>
#include <thread>

#ifdef LOCAL_CHAT_VERIFY_WORKER
namespace local_chat { void worker_checkpoint(const char *); }
#endif
#ifdef LOCAL_CHAT_VERIFY_PREFIX
namespace local_chat { void verify_logits(std::span<const float>); }
#endif

void common_init_sampler_from_model(const llama_model *, common_params_sampling &);

namespace local_chat::detail {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::literals;
constexpr int batch_size = 64;
constexpr int max_context = 262144;

template<auto Free, class T>
auto owned(T * ptr) { return std::unique_ptr<T, decltype(Free)>(ptr, Free); }

void require(bool condition, const char * error) {
    if (!condition) throw std::runtime_error(error);
}

bool cancelled(void * data) {
    return static_cast<const std::atomic_bool *>(data)->load(std::memory_order_relaxed);
}

std::string metadata(const llama_model * model, const char * key) {
    std::array<char, 1024> text{};
    const auto length = llama_model_meta_val_str(model, key, text.data(), text.size());
    return length < 0 ? std::string{} : std::string(text.data(), std::min<int>(length, text.size() - 1));
}

Memory::Gpu device_memory(ggml_backend_dev_t gpu, const llama_context * ctx) {
    Memory::Gpu memory;
    size_t free = 0, total = 0;
    ggml_backend_dev_memory(gpu, &free, &total);
    memory.vulkan_budget = std::string_view(ggml_backend_reg_name(ggml_backend_dev_backend_reg(gpu))) == "Vulkan";
    if (total) {
        memory.total = total;
        // At this pin Vulkan returns capacity as a proxy without the budget extension.
        if (free <= total && (!memory.vulkan_budget || free != total)) memory.free = free;
    }
    if (ctx) {
        for (const auto & [type, bytes] : llama_get_memory_breakdown(ctx)) {
            if (ggml_backend_buft_get_device(type) == gpu && !ggml_backend_buft_is_host(type)) {
                require(bytes.model <= UINT64_MAX - memory.weights, "GPU memory estimate overflow");
                memory.weights += bytes.model;
                require(bytes.context <= UINT64_MAX - memory.context, "GPU memory estimate overflow");
                memory.context += bytes.context;
                require(bytes.compute <= UINT64_MAX - memory.compute, "GPU memory estimate overflow");
                memory.compute += bytes.compute;
            }
        }
    }
    return memory;
}

Memory memory_sample(ggml_backend_dev_t gpu, const llama_context * ctx) {
    Memory memory;
    if (gpu) memory.gpu = device_memory(gpu, ctx);
    PROCESS_MEMORY_COUNTERS_EX info{};
    info.cb = sizeof(info);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&info), info.cb)) {
        memory.working_set = info.WorkingSetSize;
        memory.private_commit = info.PrivateUsage;
    }
    return memory;
}

struct NativeLoad {
    File file{nullptr, std::fclose};
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model{nullptr, llama_model_free};
};

NativeLoad load_native(const ModelFiles & files, ggml_backend_dev_t gpu, int layers, bool estimate,
                       const std::atomic_bool & stop) {
    if (stop.load()) throw Interrupted{};
    ggml_backend_dev_t devices[] = {layers == 0 ? nullptr : gpu, nullptr};
    auto params = llama_model_default_params();
    params.devices = devices;
    params.n_gpu_layers = layers;
    params.split_mode = LLAMA_SPLIT_MODE_NONE;
    params.no_alloc = estimate;
    // This pin requires non-mapped loads when simulating tensor placement.
    params.load_mode = estimate ? LLAMA_LOAD_MODE_NONE : LLAMA_LOAD_MODE_MMAP;
    struct Progress {
        const std::atomic_bool & stop;
        bool loading_weights;
        std::atomic_bool interrupted = false;
    } progress{stop, !estimate};
    params.progress_callback = [](float, void * data) {
        auto & p = *static_cast<Progress *>(data);
#ifdef LOCAL_CHAT_VERIFY_WORKER
        if (p.loading_weights) worker_checkpoint("native-progress");
#endif
        if (p.stop.load()) p.interrupted = true;
        return !p.interrupted.load();
    };
    params.progress_callback_user_data = &progress;
    NativeLoad load;
    load.file = files.open();
    load.model.reset(llama_model_load_from_file_ptr(load.file.get(), params));
    if (!load.model && progress.interrupted) throw Interrupted{};
    if (!load.model) {
        const std::string operation = estimate ? "Could not plan native model placement" : "Native model load failed";
        throw std::runtime_error(operation + " at GPU layer request " + std::to_string(layers) +
            " (file, backend or memory)");
    }
    return load;
}

llama_context_params context_params(const llama_model & model, const ModelSettings & settings,
                                    int threads, bool offloaded, const std::atomic_bool & stop) {
    require(supports_generation(llama_model_has_decoder(&model), llama_model_has_encoder(&model),
            model.hparams.causal_attn, model.hparams.pooling_type > LLAMA_POOLING_TYPE_NONE,
            llama_model_is_diffusion(&model)),
            "Model does not support decoder-only text generation");
    const auto trained = llama_model_n_ctx_train(&model);
    require(trained >= batch_size, "Model reports an unsupported training context");
    auto params = llama_context_default_params();
    params.n_ctx = std::min(settings.context, trained);
    params.n_batch = params.n_ubatch = batch_size;
    params.n_outputs_max = 1;
    params.n_threads = params.n_threads_batch = threads;
    params.op_offload = offloaded;
    params.offload_kqv = offloaded;
    params.type_k = params.type_v = settings.cache == Cache::q8_0 ? GGML_TYPE_Q8_0 :
                                    settings.cache == Cache::q4_0 ? GGML_TYPE_Q4_0 : GGML_TYPE_F16;
    params.flash_attn_type = settings.flash == Flash::enabled ? LLAMA_FLASH_ATTN_TYPE_ENABLED :
                             settings.flash == Flash::disabled ? LLAMA_FLASH_ATTN_TYPE_DISABLED : LLAMA_FLASH_ATTN_TYPE_AUTO;
    params.abort_callback = cancelled;
    params.abort_callback_data = const_cast<std::atomic_bool *>(&stop);
    return params;
}

auto make_context(llama_model & model, const llama_context_params & params, const ModelSettings & settings, int layers) {
    auto context = owned<llama_free>(llama_init_from_model(&model, params));
    if (!context)
        throw std::runtime_error("Native context rejected the configuration or allocation at GPU layer request " +
            std::to_string(layers));
    // Native scheduling can resolve AUTO, so inspect the resolved context.
    const bool flash = context->get_cparams().flash_attn;
    require(settings.flash != Flash::enabled || flash, "Flash Attention is unavailable for this model and placement");
    require(settings.cache == Cache::f16 || flash, "Quantized KV requires effective Flash Attention");
    return context;
}

int plan_gpu(const ModelFiles & files, ggml_backend_dev_t gpu, const ModelSettings & settings,
             int threads, const std::atomic_bool & stop) {
    const auto available = device_memory(gpu, nullptr).free;
    require(available.has_value(), "GPU memory budget unavailable; select GPU layers manually");
    // Reserve the larger of the requested floor or ten percent of free device memory.
    const auto headroom = std::max(settings.vram_headroom, *available / 10);
    require(*available > headroom, "Insufficient free VRAM after headroom; select GPU layers manually or use zero");
    const auto budget = *available - headroom;

    auto fits = [&](const NativeLoad & load, int layers) {
        auto params = context_params(*load.model, settings, threads, true, stop);
        auto ctx = make_context(*load.model, params, settings, layers);
        const auto memory = device_memory(gpu, ctx.get());
        require(memory.weights != 0, "Backend did not report GPU weight placement");
        return fits_device_budget(memory, budget);
    };

    int maximum = 0;
    {
        auto probe = load_native(files, gpu, -1, true, stop);
        const int blocks = llama_model_n_layer(probe.model.get());
        require(blocks > 0 && blocks < 2048, "Model layer count is outside the placement planner limits");
        maximum = blocks + 1;
        if (fits(probe, maximum)) return maximum;
    }
    int low = 0, high = maximum; // Full placement already exceeded the budget.
    while (high - low > 1) {
        const auto midpoint = std::midpoint(low, high);
        auto probe = load_native(files, gpu, midpoint, true, stop);
        if (fits(probe, midpoint)) low = midpoint;
        else high = midpoint;
    }
    require(low > 0, "No GPU layer fits the VRAM budget; explicitly select CPU or change context or headroom");
    return low;
}

bool decode(llama_context * ctx, llama_batch_ext * batch, std::span<const llama_token> tokens,
            int start, bool logits, const std::atomic_bool & stop) {
    if (stop.load()) return false;
    llama_batch_ext_clear(batch);
    for (int i = 0; i < tokens.size(); ++i) {
        const llama_pos pos = start + i;
        const int index = llama_batch_ext_add_token(batch, 0, tokens[i]);
        require(index >= 0 && llama_batch_ext_set_pos(batch, index, &pos) &&
                llama_batch_ext_set_output_logits(batch, index, logits && i + 1 == tokens.size()),
                "Native token batch could not be prepared");
    }
    const int status = llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch);
    llama_synchronize(ctx);
    if (status == 2 && stop.load()) return false; // Native acknowledged the abort callback.
    require(status == 0, "Native decode failed");
#ifdef LOCAL_CHAT_VERIFY_WORKER
    if (tokens.size() > 1) worker_checkpoint("prefill-decoded");
    else if (start >= 2) worker_checkpoint("output-decoded");
#endif
    return true;
}


}

NativeSampler create_sampler(const llama_model *model, const Sampling &request, const common_chat_params &chat,
                    Statistics &stats) {
    common_params_sampling params;
    common_init_sampler_from_model(model, params);
    for (int key = LLAMA_MODEL_META_KEY_SAMPLING_SEQUENCE; key <= LLAMA_MODEL_META_KEY_SAMPLING_MIROSTAT_ETA; ++key) {
        const char *name = llama_model_meta_key_str(static_cast<llama_model_meta_key>(key));
        auto entry = model->gguf_kv.find(name);
        if (entry != model->gguf_kv.end()) stats.model_sampling_metadata.emplace_back(name, entry->second);
    }
    const bool sequence_mode = params.mirostat == 0;
    auto contains = [&](common_sampler_type stage) {
        return std::find(params.samplers.begin(), params.samplers.end(), stage) != params.samplers.end();
    };
    if (request.temperature && sequence_mode) {
        if (*request.temperature == 0) {
            require(!contains(COMMON_SAMPLER_TYPE_ADAPTIVE_P), "Greedy temperature is incompatible with adaptive-p");
            // The native constructor recognizes a terminal zero-temperature stage as greedy.
            std::erase(params.samplers, COMMON_SAMPLER_TYPE_TEMPERATURE);
        }
        if (!contains(COMMON_SAMPLER_TYPE_TEMPERATURE))
            params.samplers.push_back(COMMON_SAMPLER_TYPE_TEMPERATURE);
    } else if (request.temperature && *request.temperature == 0) {
        throw std::invalid_argument("Greedy temperature is incompatible with Mirostat");
    }
    auto resolve = [&](auto &native, auto member, bool applicable, const char *name) {
        const auto option = request.*member;
        if (option && !applicable)
            throw std::invalid_argument(std::string(name) + " is unavailable in the model's sampling configuration");
        if (option) native = *option;
        if (applicable) stats.effective_sampling.*member = native;
    };
    stats.requested_sampling = request;
    stats.effective_sampling.output_tokens = request.output_tokens;
    resolve(params.top_k, &Sampling::top_k, sequence_mode && contains(COMMON_SAMPLER_TYPE_TOP_K), "top-k");
    resolve(params.top_p, &Sampling::top_p, sequence_mode && contains(COMMON_SAMPLER_TYPE_TOP_P), "top-p");
    resolve(params.min_p, &Sampling::min_p, sequence_mode && contains(COMMON_SAMPLER_TYPE_MIN_P), "min-p");
    resolve(params.temp, &Sampling::temperature, !sequence_mode || contains(COMMON_SAMPLER_TYPE_TEMPERATURE), "temperature");
    const bool penalties = sequence_mode && contains(COMMON_SAMPLER_TYPE_PENALTIES);
    require(!request.repetition_penalty || *request.repetition_penalty == 1 || params.penalty_last_n > 0,
            "Repetition penalty requires a positive native history window");
    resolve(params.penalty_repeat, &Sampling::repetition_penalty, penalties, "repetition penalty");
    require(params.penalty_last_n <= max_context && params.mirostat >= 0 && params.mirostat <= 2 && std::isfinite(params.mirostat_eta) &&
            std::isfinite(params.mirostat_tau) && std::isfinite(params.xtc_probability) &&
            std::isfinite(params.xtc_threshold), "Invalid native sampling metadata");
    validate(stats.effective_sampling);
    params.seed = request.seed.value_or(LLAMA_DEFAULT_SEED);
    params.generation_prompt = chat.generation_prompt;
    if (!chat.grammar.empty()) params.grammar = {COMMON_GRAMMAR_TYPE_TOOL_CALLS, chat.grammar};
    params.grammar_lazy = chat.grammar_lazy;
    const auto *vocab = llama_model_get_vocab(model);
    common_sampling_add_preserved_tokens(params, vocab, chat.preserved_tokens);
    common_sampling_add_grammar_triggers(params, vocab, chat.grammar_triggers);
    if (params.penalty_last_n <= 0) stats.effective_sampling.repetition_penalty.reset();
    if (penalties) stats.repeat_last_n = params.penalty_last_n;
    auto sampler = owned<common_sampler_free>(common_sampler_init(model, params));
    require(sampler != nullptr, "Native sampler allocation failed");
    auto *chain = common_sampler_get(sampler.get());
    for (int i = 0; i < llama_sampler_chain_n(chain); ++i)
        stats.sampler_order.emplace_back(llama_sampler_name(llama_sampler_chain_get(chain, i)));
    const auto seed = common_sampler_get_seed(sampler.get());
    if (seed != LLAMA_DEFAULT_SEED) stats.effective_seed = seed;
    stats.effective_sampling.seed = stats.effective_seed;
    return sampler;
}

void validate(const ModelSettings & settings) {
    require(settings.context >= batch_size && settings.context <= max_context, "Context must be within 64–262144 tokens");
    require(settings.threads >= 0 && settings.threads <= 256, "CPU threads must be within 0–256");
    require(!settings.gpu_layers || (*settings.gpu_layers >= 0 && *settings.gpu_layers <= 2048),
            "GPU layers must be within 0–2048 or automatic");
    require(settings.flash == Flash::automatic || settings.flash == Flash::enabled || settings.flash == Flash::disabled,
            "Invalid Flash Attention setting");
    require(settings.cache == Cache::f16 || settings.cache == Cache::q8_0 || settings.cache == Cache::q4_0,
            "Invalid KV precision");
    require(settings.cache == Cache::f16 || settings.flash != Flash::disabled,
            "Quantized KV cannot be used with Flash Attention disabled");
}

void validate(const Sampling & settings) {
    const auto between = [](std::optional<float> v, float low, float high) {
        return !v || (std::isfinite(*v) && *v >= low && *v <= high);
    };
    require(settings.output_tokens > 0 && settings.output_tokens <= max_context &&
            (!settings.temperature || std::isfinite(*settings.temperature)) &&
            between(settings.top_p, 0, 1) && between(settings.min_p, 0, 1) &&
            (!settings.repetition_penalty || (std::isfinite(*settings.repetition_penalty) && *settings.repetition_penalty > 0)) && settings.seed != LLAMA_DEFAULT_SEED,
            "Invalid sampling settings");
}

Backend::Backend() {
#ifdef LOCAL_CHAT_GPU
    name = LOCAL_CHAT_GPU;
    gpu_registry_ = ggml_backend_reg_by_name(name);
    require(ggml_backend_reg_count() == 2 && gpu_registry_, "Expected built-in GPU backend is unavailable");
#else
    require(ggml_backend_reg_count() == 1, "Unexpected native backend registry");
#endif
    require(ggml_backend_reg_by_name("CPU"), "Built-in CPU backend is unavailable");
    llama_backend_init();
}

Backend::~Backend() { llama_backend_free(); }

ggml_backend_dev_t Backend::choose_gpu() const {
    if (!gpu_registry_) return nullptr;
    ggml_backend_dev_t choice = nullptr;
    std::uint64_t best = 0;
    for (std::size_t i = 0; i < ggml_backend_reg_dev_count(gpu_registry_); ++i) {
        const auto device = ggml_backend_reg_dev_get(gpu_registry_, i);
        const auto free = device_memory(device, nullptr).free.value_or(0);
        if (!choice || free > best) {
            choice = device;
            best = free;
        }
    }
    return choice;
}

Engine::Engine(const Backend & backend, std::unique_ptr<ModelFiles> files, const ModelSettings & settings,
               const std::atomic_bool & stop) {
    files_ = std::move(files);
    info_.requested = settings;
    const int threads = settings.threads ? settings.threads :
        static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u));
    const bool allow_gpu = !settings.gpu_layers || *settings.gpu_layers != 0;
    gpu_ = allow_gpu ? backend.choose_gpu() : nullptr;
    if (!gpu_)
        require(!settings.gpu_layers || *settings.gpu_layers == 0, "GPU layers requested without an available device");

    int layers = 0;
    if (gpu_) {
        layers = settings.gpu_layers ? *settings.gpu_layers : plan_gpu(*files_, gpu_, settings, threads, stop);
    } else if (allow_gpu && backend.name != "CPU"sv) {
        info_.placement_note = "No GPU device found; using the built-in CPU";
    }

    auto load = load_native(*files_, gpu_, layers, false, stop);
    file_ = std::move(load.file);
    model_ = std::move(load.model);
    const int blocks = llama_model_n_layer(model_.get());
    require(blocks > 0 && blocks < INT32_MAX, "Invalid native layer count");
    info_.offloadable_layers = blocks + 1;
    require(layers <= info_.offloadable_layers, "Requested GPU layers exceed the model layer count");
    if (stop.load()) throw Interrupted{};
    chat_ = std::make_unique<ChatTemplate>(*model_, &stop);
    const auto params = context_params(*model_, settings, threads, gpu_ != nullptr, stop);
    context_ = make_context(*model_, params, settings, layers);
    // The load request may finish before this context is used again.
    llama_set_abort_callback(context_.get(), nullptr, nullptr);
    info_.backend = gpu_ ? backend.name : "CPU";
    const auto * vocab = llama_model_get_vocab(model_.get());
    info_.architecture = metadata(model_.get(), "general.architecture");
    info_.name = metadata(model_.get(), "general.name");
    info_.training_context = llama_model_n_ctx_train(model_.get());
    info_.context = std::min(params.n_ctx, llama_n_ctx_seq(context_.get()));
    info_.native_context = llama_n_ctx_seq(context_.get());
    info_.threads = context_->get_cparams().n_threads;
    info_.flash = context_->get_cparams().flash_attn;
    require(model_->hparams.causal_attn && llama_get_causal_attn(context_.get()) &&
            !context_->get_cparams().embeddings && llama_pooling_type(context_.get()) == LLAMA_POOLING_TYPE_NONE &&
            llama_get_memory(context_.get()) && info_.context >= 2, "Model lacks causal generation memory");
    auto batch = owned<llama_batch_ext_free>(llama_batch_ext_init(context_.get()));
    require(batch != nullptr && llama_vocab_n_tokens(vocab) > 1, "Missing generation batch or vocabulary");
    llama_token probe = llama_vocab_bos(vocab);
    if (probe == LLAMA_TOKEN_NULL) probe = 0;
    for (int pos = 0; pos < 2; ++pos) {
        if (!decode(context_.get(), batch.get(), std::span(&probe, 1), pos, true, stop)) throw Interrupted{};
        const auto * logits = llama_get_logits_ith(context_.get(), -1);
        require(logits && sampleable({logits, static_cast<std::size_t>(llama_vocab_n_tokens(vocab))}), "Model lacks sampleable incremental logits");
    }
    auto observe_type = [](std::string & observed, ggml_type type) {
        const char * name = ggml_type_name(type);
        if (observed == "unavailable") observed = name;
        else if (observed != name) observed = "mixed";
    };
    for (const auto * tensor : llama_memory_get_tensors(llama_get_memory(context_.get()))) {
        const std::string_view name(tensor->name);
        if (name.starts_with("cache_k_l")) observe_type(info_.attention_k, tensor->type);
        if (name.starts_with("cache_v_l")) observe_type(info_.attention_v, tensor->type);
        if (name.starts_with("cache_r_l") || name.starts_with("cache_s_l"))
            observe_type(info_.recurrent_state, tensor->type);
    }
    llama_memory_clear(llama_get_memory(context_.get()), true);
    cache_applicability(info_, llama_model_is_recurrent(model_.get()), llama_model_is_hybrid(model_.get()));
    info_.thinking_control = chat_->thinking_control();
    info_.vocabulary_size = llama_vocab_n_tokens(vocab);
    info_.tokenizer_type = llama_vocab_type(vocab);
    info_.add_bos = llama_vocab_get_add_bos(vocab);
    info_.add_eos = llama_vocab_get_add_eos(vocab);

    if (gpu_) {
        info_.gpu = ggml_backend_dev_description(gpu_);
        for (int i = 0; i < info_.offloadable_layers - 1; ++i)
            info_.gpu_layers += model_->dev_layer(i) == gpu_;
        info_.gpu_layers += model_->dev_output() == gpu_;
        if (!settings.gpu_layers)
            info_.placement_note = info_.gpu_layers == info_.offloadable_layers ?
                "Automatic full placement within the VRAM budget" : "Automatic partial placement within the VRAM budget";
        if (info_.gpu_layers != layers)
            throw std::runtime_error("Native GPU placement was " + std::to_string(info_.gpu_layers) +
                " layers after requesting " + std::to_string(layers));
    }
    info_.load_memory = memory_sample(gpu_, context_.get());
}

Engine::~Engine() {
    if (context_) llama_synchronize(context_.get());
}

void Engine::generate(const Conversation & conversation, const std::atomic_bool & stop, const Emit & emit) {
    validate(conversation.sampling);
    const auto begin = Clock::now();
    auto prompt = chat_->render(conversation, &stop);
    const auto * vocab = llama_model_get_vocab(model_.get());
    require((!llama_vocab_get_add_bos(vocab) || llama_vocab_bos(vocab) != LLAMA_TOKEN_NULL) &&
            (!llama_vocab_get_add_eos(vocab) || llama_vocab_eos(vocab) != LLAMA_TOKEN_NULL),
            "Tokenizer requests an automatic boundary without a token ID");
    auto tokens = tokenize_marked(*vocab, prompt.text, prompt.input);
    const auto limit = conversation.sampling.output_tokens;
    require(!tokens.empty(), "Chat template produced no prompt tokens");
    require(tokens.size() <= static_cast<std::size_t>(info_.context) &&
            limit <= info_.context - static_cast<int>(tokens.size()),
            "Conversation and requested output exceed the context; shorten the conversation or increase context");
    auto * ctx = context_.get();
    auto memory = llama_get_memory(ctx);
    // Other native memory implementations may also maintain recurrent, compressed
    // or index state. Qualify the two ordinary attention stores explicitly.
    const bool attention = memory && (typeid(*memory) == typeid(llama_kv_cache) ||
                                      typeid(*memory) == typeid(llama_kv_cache_iswa));
    struct Cleanup {
        llama_context * ctx;
        std::vector<llama_token>& resident;
        bool retained = false;
        ~Cleanup() {
            llama_synchronize(ctx);
            llama_set_abort_callback(ctx, nullptr, nullptr);
            if (!retained) {
                resident.clear();
                if (auto memory = llama_get_memory(ctx)) llama_memory_clear(memory, false);
            }
        }
    } cleanup{ctx,resident_prompt_};
    llama_set_abort_callback(ctx, cancelled, const_cast<std::atomic_bool *>(&stop));
    auto batch = owned<llama_batch_ext_free>(llama_batch_ext_init(ctx));
    require(batch != nullptr, "Native batch allocation failed");
    Statistics stats;
    stats.prompt_tokens = static_cast<int>(tokens.size());
    stats.context_capacity = info_.context;
    stats.requested_thinking = conversation.thinking;
    stats.enable_thinking = prompt.thinking_enabled;
    stats.parser_supports_thinking = prompt.native.supports_thinking;
    auto sampler = create_sampler(model_.get(), conversation.sampling, prompt.native, stats);
    for (const auto token : tokens) common_sampler_accept(sampler.get(), token, false);
    NativeOutput output(prompt.native, vocab);
    // Prefill now owns the token vector. Release the render buffers before generation.
    prompt = {};
    auto finish = Finish::none;
    std::optional<llama_token> eog;

    const auto prefill = Clock::now();
    int reused = 0;
    if (!resident_prompt_.empty()) {
        auto match = std::mismatch(tokens.begin(),tokens.end(),resident_prompt_.begin(),resident_prompt_.end());
        // Keep whole native batches. Re-evaluate the final token for this request's logits.
        reused = std::min<int>(static_cast<int>(match.first-tokens.begin()),stats.prompt_tokens-1) / batch_size * batch_size;
        const auto oldest = llama_memory_seq_pos_min(memory,0);
        const int window = llama_model_n_swa(model_.get());
        const int needed = typeid(*memory)==typeid(llama_kv_cache_iswa) && window>0 ?
            std::max(0,reused-window) : 0;
        if (!reused || oldest < 0 || oldest > needed || llama_memory_seq_pos_max(memory,0)<reused-1 ||
            !llama_memory_seq_rm(memory,0,reused,-1) || llama_memory_seq_pos_max(memory,0)!=reused-1) {
            llama_memory_clear(memory,false);
            reused=0;
        }
        resident_prompt_.clear();
    }
    const bool started = emit({EventType::prefill});
    while (started && reused+stats.processed_tokens < stats.prompt_tokens && !stop.load()) {
        const int pos = reused+stats.processed_tokens;
        const auto count = std::min(batch_size, stats.prompt_tokens - pos);
        if (!decode(ctx, batch.get(), std::span(tokens).subspan(pos, count), pos, pos + count == stats.prompt_tokens, stop))
            break;
        stats.processed_tokens += count;
    }
    const auto elapsed = [](auto start) { return std::chrono::duration<double>(Clock::now() - start).count(); };
    if (const auto seconds = elapsed(prefill); seconds > 0) stats.prompt_tokens_per_second = stats.processed_tokens / seconds;
    const auto generation = Clock::now();
    int steps = 0;
    if (started && reused+stats.processed_tokens == stats.prompt_tokens && !stop.load() && emit({EventType::generating})) {
        try {
            while (!stop.load() && stats.generated_tokens < limit) {
                const float * logits = llama_get_logits_ith(ctx, -1);
                require(logits && sampleable({logits, static_cast<std::size_t>(info_.vocabulary_size)}),
                        "Native output logits are unavailable or invalid");
#ifdef LOCAL_CHAT_VERIFY_PREFIX
                if (!stats.generated_tokens) verify_logits({logits,static_cast<size_t>(info_.vocabulary_size)});
#endif
                const auto token = common_sampler_sample(sampler.get(), ctx, -1);
                if (llama_vocab_is_eog(vocab, token)) {
                    eog = token;
                    finish = Finish::end_of_generation;
                    break;
                }
                if (!stats.first_token_seconds) stats.first_token_seconds = elapsed(begin);
                common_sampler_accept(sampler.get(), token, true);
                const auto piece = common_token_to_piece(vocab, token, true);
                ++stats.generated_tokens;
                if (output.feed(piece, token, emit)) {
                    finish = Finish::stop_string;
                    break;
                }
                if (stats.generated_tokens == limit) {
                    finish = Finish::token_limit;
                    break;
                }
                if (!decode(ctx, batch.get(), std::span(&token, 1), stats.prompt_tokens + stats.generated_tokens - 1, true, stop))
                    break;
                ++steps;
            }
        } catch (const std::bad_alloc &) { throw; }
        catch (const std::exception &e) {
            Event failure{EventType::error, 0, e.what()};
            failure.output = output.finish(true, emit);
            stats.completed_decode_steps = steps;
            failure.statistics = std::move(stats);
            emit(std::move(failure));
            return;
        }
        stats.generation_seconds = elapsed(generation);
        if (stats.generation_seconds > 0) stats.generation_tokens_per_second = steps / stats.generation_seconds;
    }
    auto generated = output.finish(finish == Finish::none || finish == Finish::token_limit, emit);
    generated.eog_token = eog;
    stats.completed_decode_steps = steps;
    stats.memory = memory_sample(gpu_, ctx);
    const bool keep = attention && tokens.size() >= batch_size && finish != Finish::none &&
        llama_memory_seq_pos_max(memory,0) == stats.prompt_tokens+steps-1;
    if (emit({finish == Finish::none ? EventType::cancelled : EventType::finished, 0, {}, {}, std::move(stats), finish, std::move(generated)}) && keep) {
        resident_prompt_ = std::move(tokens);
        cleanup.retained = true;
    }
}

} // namespace local_chat::detail
