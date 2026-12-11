// Included only in the pinned native sampler implementation, after its native helpers.
static void mirostat_check_input(const llama_token_data_array & candidates, float mu, float tau, float eta) {
    if (!candidates.data || !candidates.size || candidates.size > INT_MAX) {
        throw std::runtime_error("Mirostat: invalid candidate count");
    }
    if (!std::isfinite(mu) || !std::isfinite(tau) || !std::isfinite(eta)) {
        throw std::runtime_error("Mirostat: non-finite adaptive sampling state");
    }
    // Temperature or grammar masking may have changed the raw, already checked logits.
    bool has_finite = false;
    for (size_t i = 0; i < candidates.size; ++i) {
        const float x = candidates.data[i].logit;
        if (std::isnan(x) || x == INFINITY) {
            throw std::runtime_error("Mirostat: non-finite transformed logits");
        }
        has_finite |= std::isfinite(x);
    }
    if (!has_finite) throw std::runtime_error("Mirostat: all candidates are masked");
}

static void mirostat_check_weights(const llama_token_data_array & candidates) {
    double total = 0;
    for (size_t i = 0; i < candidates.size; ++i) {
        const float p = candidates.data[i].p;
        if (!std::isfinite(p) || p < 0) throw std::runtime_error("Mirostat: invalid probability weight");
        total += p;
    }
    if (!(total > 0) || !std::isfinite(total)) throw std::runtime_error("Mirostat: invalid probability total");
}

static int mirostat_candidate_count(float k, size_t count) {
    // float(INT_MAX) rounds up on x64. Compare in double before the native truncation.
    if (!std::isfinite(k) || k < 0 || double(k) > INT_MAX) {
        throw std::runtime_error("Mirostat v1: candidate estimate outside the integer range");
    }
    return std::clamp(int(k), 1, int(count));
}

static int mirostat_estimate(const llama_sampler_mirostat & state, const llama_token_data_array & candidates) {
    if (state.m < 2 || state.n_vocab < 2 || candidates.size < 2) {
        throw std::runtime_error("Mirostat v1: slope estimation requires multiple candidates");
    }
    // Same float operations and iteration order as b13065.
    float sum_ti_bi = 0;
    float sum_ti_sq = 0;
    for (size_t i = 0; i < size_t(state.m - 1) && i < candidates.size - 1; ++i) {
        if (!(candidates.data[i + 1].p > 0)) throw std::runtime_error("Mirostat v1: zero probability in slope estimation");
        const float ratio = candidates.data[i].p / candidates.data[i + 1].p;
        if (!std::isfinite(ratio) || ratio <= 0) throw std::runtime_error("Mirostat v1: invalid probability ratio");
        const float t_i = logf(float(i + 2) / float(i + 1));
        const float b_i = logf(ratio);
        sum_ti_bi += t_i * b_i;
        sum_ti_sq += t_i * t_i;
    }
    if (!(sum_ti_sq > 0)) throw std::runtime_error("Mirostat v1: undefined probability slope");
    const float s_hat = sum_ti_bi / sum_ti_sq;
    if (!std::isfinite(s_hat) || s_hat <= 0) throw std::runtime_error("Mirostat v1: invalid probability slope");
    const float epsilon_hat = s_hat - 1;
    const float numerator = epsilon_hat * powf(2, state.mu);
    const float denominator = 1 - powf(state.n_vocab, -epsilon_hat);
    const float exponent = 1 / s_hat;
    if (!std::isfinite(numerator) || !std::isfinite(denominator) || denominator == 0 || !std::isfinite(exponent)) {
        throw std::runtime_error("Mirostat v1: undefined candidate estimate");
    }
    const float base = numerator / denominator;
    if (!std::isfinite(base) || base < 0) throw std::runtime_error("Mirostat v1: invalid estimate base");
    return mirostat_candidate_count(powf(base, exponent), candidates.size);
}

template<typename State>
static void mirostat_finish(State & state, llama_token_data_array & candidates) {
    mirostat_check_weights(candidates);
    const int idx = llama_sample_dist(&candidates, state.rng);
    if (idx < 0 || size_t(idx) >= candidates.size || !(candidates.data[idx].p > 0)) {
        throw std::runtime_error("Mirostat: distribution returned an invalid selection");
    }
    const float observed_surprise = -log2f(candidates.data[idx].p);
    const float e = observed_surprise - state.tau;
    const float mu = state.mu - state.eta * e;
    if (!std::isfinite(mu)) throw std::runtime_error("Mirostat: adaptive sampling state overflow");
    state.mu = mu;
    candidates.selected = idx;
}
