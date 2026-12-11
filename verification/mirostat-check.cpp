#include "local-llama-sampler.cpp"
#include "mirostat-oracle.inc"
#include <bit>
#include <iostream>

namespace {
void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

template<typename F>
void rejects(const char *diagnostic, F run) {
    try { run(); }
    catch (const std::runtime_error &e) {
        if (std::string(e.what()).find(diagnostic) != std::string::npos) return;
        throw;
    }
    throw std::runtime_error(std::string("Missing diagnostic: ") + diagnostic);
}

using Owner = std::unique_ptr<llama_sampler, decltype(&llama_sampler_free)>;
Owner stage(int mode, uint32_t seed, float tau = 3, float eta = 0.05f) {
    return {mode == 1 ? llama_sampler_init_mirostat(128, seed, tau, eta, 100)
                      : llama_sampler_init_mirostat_v2(seed, tau, eta), llama_sampler_free};
}

template<typename State>
void same_state(const Owner &actual, const Owner &expected) {
    auto &a = *static_cast<State *>(actual->ctx);
    auto &b = *static_cast<State *>(expected->ctx);
    check(std::bit_cast<uint32_t>(a.mu) == std::bit_cast<uint32_t>(b.mu) &&
          a.rng == b.rng && a.seed_cur == b.seed_cur, "Native adaptive or RNG state differs");
}

void compare(int mode, uint32_t seed) {
    auto actual = stage(mode, seed), expected = stage(mode, seed);
    for (int step = 0; step < 64; ++step) {
        std::array<llama_token_data, 128> data;
        for (int i = 0; i < int(data.size()); ++i) {
            const int rank = (i * 17 + step) % 128;
            data[i] = {i, -1.8f * logf(float(rank + 1)), 0};
        }
        auto reference = data;
        llama_token_data_array a{data.data(), data.size(), -1, false};
        llama_token_data_array b{reference.data(), reference.size(), -1, false};
        llama_sampler_apply(actual.get(), &a);
        if (mode == 1) {
            reference_llama_sampler_mirostat_apply(expected.get(), &b);
            same_state<llama_sampler_mirostat>(actual, expected);
        } else {
            reference_llama_sampler_mirostat_v2_apply(expected.get(), &b);
            same_state<llama_sampler_mirostat_v2>(actual, expected);
        }
        check(a.size == b.size && a.selected == b.selected &&
              a.data[a.selected].id == b.data[b.selected].id, "Native selection differs");
    }
}

void boundaries() {
    const float limit = float(INT_MAX);
    for (float k : {NAN, INFINITY, -1.f, limit})
        rejects("integer range", [&] { mirostat_candidate_count(k, 9); });
    check(mirostat_candidate_count(std::nextafter(limit, 0.f), 9) == 9 &&
          mirostat_candidate_count(0.25f, 9) == 1 && mirostat_candidate_count(3.75f, 9) == 3,
          "Native top-k bounds differ");
    llama_token_data data[] = {{0, 2, 0}, {1, 1, 0}, {2, 0, 0}};
    llama_token_data_array a{data, 3, -1, false};
    rejects("probability total", [&] { mirostat_check_weights(a); });
    for (float p : {NAN, INFINITY, -1.f}) {
        data[1].p = p;
        rejects("probability weight", [&] { mirostat_check_weights(a); });
    }
    data[1].p = 1;
    mirostat_check_weights(a); // Individual zero weights are valid.
    for (int mode : {1, 2}) {
        auto s = stage(mode, 42);
        a.size = 0;
        rejects("candidate count", [&] { llama_sampler_apply(s.get(), &a); });
        a.size = 3;
        for (float x : {NAN, INFINITY}) {
            data[0].logit = x;
            rejects("transformed logits", [&] { llama_sampler_apply(s.get(), &a); });
        }
        for (auto &item : data) item.logit = -INFINITY;
        rejects("all candidates", [&] { llama_sampler_apply(s.get(), &a); });
    }
    auto v1 = stage(1, 42);
    data[0].logit = 0;
    rejects("zero probability", [&] { llama_sampler_apply(v1.get(), &a); });
    for (auto &item : data) item.logit = 1;
    rejects("probability slope", [&] { llama_sampler_apply(v1.get(), &a); });
    a.size = 1;
    rejects("multiple candidates", [&] { llama_sampler_apply(v1.get(), &a); });
    auto v2 = stage(2, 42, 1e30f, 1e30f);
    rejects("state overflow", [&] { llama_sampler_apply(v2.get(), &a); });
    check(a.selected == -1, "Failed sample published a selection");
}
}

int main() {
    try {
        boundaries();
        for (int mode : {1, 2})
            for (uint32_t seed : {0u, 42u, 731u}) compare(mode, seed);
        std::cout << "Mirostat boundaries and 384 native token, candidate count, mu and RNG comparisons passed\n";
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
