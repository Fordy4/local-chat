#include "ggml-alloc.h"
#include "ggml-backend.h"
#include "llama.h"

#include <array>
#include <cstdio>
#include <memory>
#include <string_view>

namespace {
bool check_device(ggml_backend_dev_t device) {
    const auto backend = std::unique_ptr<ggml_backend, decltype(&ggml_backend_free)>(
        ggml_backend_dev_init(device, nullptr), ggml_backend_free);
    if (!backend) {
        return false;
    }
    const auto ctx = std::unique_ptr<ggml_context, decltype(&ggml_free)>(
        ggml_init({1024 * 1024, nullptr, true}), ggml_free);
    if (!ctx) {
        return false;
    }
    constexpr std::array<float, 4> input{1, -2, 3, 0.5f};
    auto * left = ggml_new_tensor_1d(ctx.get(), GGML_TYPE_F32, input.size());
    auto * right = ggml_new_tensor_1d(ctx.get(), GGML_TYPE_F32, input.size());
    auto * sum = ggml_add(ctx.get(), left, right);
    auto * graph = ggml_new_graph_custom(ctx.get(), 16, false);
    ggml_build_forward_expand(graph, sum);
    const auto buffer = std::unique_ptr<ggml_backend_buffer, decltype(&ggml_backend_buffer_free)>(
        ggml_backend_alloc_ctx_tensors(ctx.get(), backend.get()), ggml_backend_buffer_free);
    if (!buffer) {
        return false;
    }
    ggml_backend_tensor_set(left, input.data(), 0, sizeof(input));
    ggml_backend_tensor_set(right, input.data(), 0, sizeof(input));
    if (ggml_backend_graph_compute(backend.get(), graph) != GGML_STATUS_SUCCESS) {
        return false;
    }
    std::array<float, 4> result{};
    ggml_backend_tensor_get(sum, result.data(), 0, sizeof(result));
    return result == std::array<float, 4>{2, -4, 6, 1};
}
} // namespace

int main() {
#ifdef EXPECT_GPU
    constexpr std::string_view gpu = EXPECT_GPU;
#else
    constexpr std::string_view gpu;
#endif
    const size_t expected_count = gpu.empty() ? 1 : 2;
    if (ggml_backend_reg_count() != expected_count || !ggml_backend_reg_by_name("CPU") ||
        (!gpu.empty() && !ggml_backend_reg_by_name(gpu.data()))) {
        std::fputs("Unexpected built-in backend registry\n", stderr);
        return 1;
    }

    llama_backend_init();
    bool passed = true;
    for (size_t i = 0; i < expected_count; ++i) {
        const auto reg = ggml_backend_reg_get(i);
        const auto count = ggml_backend_reg_dev_count(reg);
        std::printf("%s: %zu device(s)\n", ggml_backend_reg_name(reg), count);
        passed &= count != 0;
        for (size_t j = 0; j < count; ++j) {
            const auto dev = ggml_backend_reg_dev_get(reg, j);
            const bool ok = check_device(dev);
            std::printf("  %s (%s): %s\n", ggml_backend_dev_name(dev),
                        ggml_backend_dev_description(dev), ok ? "F32 add passed" : "FAILED");
            passed &= ok;
        }
    }
    llama_backend_free();
    return passed ? 0 : 1;
}
