#pragma once

#include "chat-template.h"
#include "render-limits.h"
#include "model-files.h"
#include "session.h"

#include "llama.h"
#include "sampling.h"

#include <atomic>
#include <cmath>
#include <span>
#include <functional>

namespace local_chat::detail {



inline bool fits_device_budget(const Memory::Gpu & m, std::uint64_t available) noexcept {
    return m.weights <= available && m.context <= available - m.weights &&
           m.compute <= available - m.weights - m.context;
}

inline bool supports_generation(bool decoder, bool encoder, bool causal, bool pooled, bool diffusion) noexcept {
    return decoder && !encoder && causal && !pooled && !diffusion;
}

inline bool sampleable(std::span<const float> logits) noexcept {
    bool finite = false;
    for (float x : logits) {
        if (std::isnan(x) || x == INFINITY) return false;
        finite |= std::isfinite(x);
    }
    return finite;
}

inline void cache_applicability(ModelInfo & info, bool recurrent, bool hybrid) {
    if (hybrid) return;
    if (recurrent) info.attention_k = info.attention_v = "not applicable";
    else info.recurrent_state = "not applicable";
}


class Backend {
public:
    Backend();
    ~Backend();
    Backend(const Backend &) = delete;
    Backend & operator=(const Backend &) = delete;
    const char * name = "CPU";
    ggml_backend_dev_t choose_gpu() const;

private:
    ggml_backend_reg_t gpu_registry_ = nullptr;
};

using Emit = std::function<bool(Event)>;

class Engine {
public:
    Engine(const Backend &, std::unique_ptr<ModelFiles>, const ModelSettings &, const std::atomic_bool &);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine & operator=(const Engine &) = delete;

    const ModelInfo & info() const { return info_; }
    void generate(const Conversation &, const std::atomic_bool &, const Emit &);

private:
    std::unique_ptr<ModelFiles> files_;
    File file_{nullptr, std::fclose};
    std::unique_ptr<llama_model, decltype(&llama_model_free)> model_{nullptr, llama_model_free};
    std::unique_ptr<llama_context, decltype(&llama_free)> context_{nullptr, llama_free};
    std::unique_ptr<ChatTemplate> chat_;
    ggml_backend_dev_t gpu_ = nullptr;
    ModelInfo info_;
    // IDs of successfully decoded prompt tokens eligible for prefix reuse.
    std::vector<llama_token> resident_prompt_;
};

using NativeSampler = std::unique_ptr<common_sampler, decltype(&common_sampler_free)>;
NativeSampler create_sampler(const llama_model *, const Sampling &, const common_chat_params &, Statistics &);

void validate(const ModelSettings &);
void validate(const Sampling &);

} // namespace local_chat::detail
