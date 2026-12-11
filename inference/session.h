#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <utility>

namespace local_chat {

enum class Flash { automatic, enabled, disabled };
enum class Cache { f16, q8_0, q4_0 };
enum class Role { system, user, assistant };
enum class State { empty, loading, ready, prefill, generating, unloading, closed };
enum class EventType { loaded, prefill, generating, reasoning, answer, finished, cancelled, interrupted, unloaded, error };
enum class Finish { none, end_of_generation, token_limit, stop_string };

struct ModelSettings {
    int context = 4096;
    int threads = 0;  // 0 selects the default for this machine.
    std::optional<int> gpu_layers;  // absent selects automatic placement.
    std::uint64_t vram_headroom = 512ull << 20;
    Flash flash = Flash::automatic;
    Cache cache = Cache::f16;
};

struct Sampling {
    int output_tokens = 512;
    std::optional<float> temperature;
    std::optional<int> top_k;
    std::optional<float> top_p;
    std::optional<float> min_p;
    std::optional<float> repetition_penalty;
    std::optional<std::uint32_t> seed;
};

struct Message {
    Role role;
    std::string content;
    std::optional<std::string> reasoning;
};

struct Conversation {
    std::vector<Message> messages;
    std::optional<bool> thinking;  // absent uses the upstream chat default.
    Sampling sampling;
};

struct Memory {
    struct Gpu {
        // CUDA exposes device-wide free memory. Vulkan exposes driver heap
        // budget remaining, which may be process-specific.
        std::optional<std::uint64_t> total, free;
        bool vulkan_budget = false;
        std::uint64_t weights = 0, context = 0, compute = 0; // llama.cpp device buffers.
    };
    std::optional<Gpu> gpu;
    std::optional<std::uint64_t> working_set, private_commit;
};

struct ModelInfo {
    ModelSettings requested;
    std::string architecture, name, backend, gpu;
    int training_context = 0, context = 0, native_context = 0;
    int threads = 0, vocabulary_size = 0, tokenizer_type = 0;
    int gpu_layers = 0, offloadable_layers = 0;
    bool flash = false, thinking_control = false;
    bool add_bos = false, add_eos = false;
    std::string attention_k = "unavailable", attention_v = "unavailable", recurrent_state = "unavailable";
    std::string placement_note;
    Memory load_memory;
};

struct Statistics {
    double prompt_tokens_per_second = 0, generation_tokens_per_second = 0;
    std::optional<double> first_token_seconds;
    double generation_seconds = 0;
    int prompt_tokens = 0, processed_tokens = 0, generated_tokens = 0, context_capacity = 0;
    // processed_tokens counts new prompt decodes. A completed prefill may also use a resident prefix.
    // generated_tokens counts sampled non-EOG output pieces. Decode steps count only completed output-token decodes.
    int completed_decode_steps = 0;
    std::size_t queued_answer_bytes = 0, queued_reasoning_bytes = 0;
    std::optional<int> repeat_last_n;
    std::vector<std::string> sampler_order; // Installed native chain, including identity stages and final selector.
    std::vector<std::pair<std::string, std::string>> model_sampling_metadata;
    Sampling requested_sampling, effective_sampling;
    std::optional<bool> requested_thinking;
    bool enable_thinking = true, parser_supports_thinking = false;
    std::optional<std::uint32_t> effective_seed; // Seed reported by the native sampler chain, when available.
    Memory memory;
};

struct GeneratedOutput {
    std::string bytes;                   // original sampled non-EOG pieces, including any stop
    std::vector<std::int32_t> tokens;     // native token identity in sampling order
    Message assistant{Role::assistant};  // native structured history, before presentation
    bool replayable = false;             // definitive native parse consumed all visible bytes as representable text
    bool partial = true;
    bool bytes_complete = true;          // false if the parser byte envelope cut off a sampled piece
    std::string parse_error;
    std::optional<std::int32_t> eog_token;
};

struct Event {
    EventType type;
    std::uint64_t request = 0;
    std::string text;
    std::optional<ModelInfo> model;
    std::optional<Statistics> statistics;
    Finish finish = Finish::none;
    std::optional<GeneratedOutput> output;
    bool replace_text = false;  // PEG revised this channel during partial parsing.
};

// Methods are thread-safe while the object is alive. Use one logical event
// consumer to preserve FIFO order. Join all callers before destruction.
// The caller owns conversation history. Submit complete snapshots ending in a
// user turn, or regenerate the most recent submitted snapshot on this model.
class Session {
public:
    Session();
    ~Session();
    Session(const Session &) = delete;
    Session & operator=(const Session &) = delete;

    // nullopt means busy, closed, or the previous terminal event has not been read.
    std::optional<std::uint64_t> load(std::filesystem::path path, ModelSettings settings = {});
    std::optional<std::uint64_t> unload();
    std::optional<std::uint64_t> generate(Conversation conversation);
    std::optional<std::uint64_t> regenerate();
    // True records a cooperative stop for this active ID. A completed result
    // or a real failure can still win. Unload and closed sessions refuse stop.
    bool cancel(std::uint64_t request);
    std::optional<Event> poll();
    State state() const;
    // Idempotent and safe for concurrent callers. Joins without a reader.
    // Drain poll() afterward for published text and exactly one disposition
    // per accepted ID. Work stopped by shutdown ends with interrupted.
    void shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace local_chat
