#pragma once
#include <atomic>
#include <cstdint>
#include <stdexcept>

namespace local_chat::detail {
inline constexpr size_t render_byte_limit = 16u << 20;
struct Interrupted {};
struct RenderScope {
    inline static thread_local RenderScope *active = nullptr;
    RenderScope *previous = active;
    const std::atomic_bool *stop;
    size_t steps = 8u << 20;
    size_t copied = 512u << 20;
    explicit RenderScope(const std::atomic_bool *flag = nullptr) : stop(flag) { active = this; }
    ~RenderScope() { active = previous; }
    RenderScope(const RenderScope &) = delete;
    static void checkpoint(size_t bytes = 0) {
        if (!active) return;
        if (active->stop && active->stop->load(std::memory_order_relaxed))
            throw Interrupted{};
        if (!active->steps || bytes > active->copied)
            throw std::length_error("Chat template materialization or work limit exceeded");
        --active->steps;
        active->copied -= bytes;
    }
};
struct RepresentationFrame {
    inline static thread_local unsigned depth = 0;
    RepresentationFrame() {
        if (depth >= 128) throw std::length_error("Chat value representation exceeds native recursion limit");
        RenderScope::checkpoint();
        ++depth;
    }
    ~RepresentationFrame() { --depth; }
};
}
