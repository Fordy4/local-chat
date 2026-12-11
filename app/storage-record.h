#pragma once
#include "chat.h"
#include <bit>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace ui::record {
// Version 1. Integers are little-endian. Strings and lists have a u32 length.
// Presence bits distinguish absent fields from zero and empty values.
inline void invalid() { throw std::runtime_error("Invalid saved record."); }

struct Writer {
    static constexpr bool reading = false;
    std::string bytes;
    void byte(unsigned char& n) { bytes.push_back(static_cast<char>(n)); }
    void string(std::string& value, uint32_t) { bytes.append(value); }
};
struct Reader {
    static constexpr bool reading = true;
    std::string_view bytes;
    void byte(unsigned char& n) {
        if (bytes.empty()) invalid();
        n = static_cast<unsigned char>(bytes.front());
        bytes.remove_prefix(1);
    }
    void string(std::string& value, uint32_t size) {
        if (size > bytes.size()) invalid();
        value.assign(bytes.substr(0,size));
        bytes.remove_prefix(size);
    }
};

template<class A, std::integral T> void field(A& a, T& value) {
    if constexpr (std::is_same_v<T,bool>) {
        unsigned char bit = value;
        a.byte(bit);
        if (bit > 1) invalid();
        if constexpr (A::reading) value = bit != 0;
    } else {
        using U = std::make_unsigned_t<T>;
        U bits = 0;
        if constexpr (!A::reading) bits = std::bit_cast<U>(value);
        for (size_t i = 0; i < sizeof(T); ++i) {
            unsigned char b = static_cast<unsigned char>(bits >> (8*i));
            a.byte(b);
            if constexpr (A::reading) bits |= U(b) << (8*i);
        }
        if constexpr (A::reading) value = std::bit_cast<T>(bits);
    }
}
template<class A, std::floating_point T> void field(A& a, T& value) {
    using U = std::conditional_t<sizeof(T)==4,uint32_t,uint64_t>;
    U bits = std::bit_cast<U>(value);
    field(a,bits);
    if constexpr (A::reading) value = std::bit_cast<T>(bits);
}
template<class A, class T> requires std::is_enum_v<T>
void field(A& a, T& value) {
    int32_t number = static_cast<int32_t>(value);
    field(a,number);
    if constexpr (A::reading) value = static_cast<T>(number);
}
template<class A> uint32_t length(A& a, size_t size) {
    if (size > UINT32_MAX) invalid();
    auto n = static_cast<uint32_t>(size);
    field(a,n);
    return n;
}
template<class A> void field(A& a, std::string& s) { a.string(s,length(a,s.size())); }
template<class A, class... T> void fields(A& a, T&... values);

template<class A, class T> void field(A& a, std::optional<T>& opt) {
    bool present = opt.has_value();
    field(a,present);
    if constexpr (A::reading) { if (present) opt.emplace(); else opt.reset(); }
    if (present) fields(a,*opt);
}
template<class A, class T> void field(A& a, std::vector<T>& list) {
    auto size = length(a,list.size());
    if constexpr (A::reading) {
        if (size > a.bytes.size()) invalid();
        for (uint32_t i=0; i<size; ++i) fields(a,list.emplace_back());
    } else for (auto& item : list) fields(a,item);
}
template<class A> void field(A& a, std::pair<std::string,std::string>& p) { fields(a,p.first,p.second); }
template<class A> void field(A& a, lc::ModelSettings& m) {
    fields(a,m.context,m.threads,m.gpu_layers,m.vram_headroom,m.flash,m.cache);
}
template<class A> void field(A& a, lc::Sampling& s) {
    fields(a,s.output_tokens,s.temperature,s.top_k,s.top_p,s.min_p,s.repetition_penalty,s.seed);
}
template<class A> void field(A& a, Preferences& p) { fields(a,p.model,p.sampling,p.system,p.thinking); }
template<class A> void field(A& a, lc::Memory::Gpu& g) { fields(a,g.total,g.free,g.vulkan_budget,g.weights,g.context,g.compute); }
template<class A> void field(A& a, lc::Memory& m) { fields(a,m.gpu,m.working_set,m.private_commit); }
template<class A> void field(A& a, lc::Statistics& s) {
    fields(a,s.prompt_tokens_per_second,s.generation_tokens_per_second,s.first_token_seconds,s.generation_seconds,
        s.prompt_tokens,s.processed_tokens,s.generated_tokens,s.context_capacity,s.completed_decode_steps,
        s.queued_answer_bytes,s.queued_reasoning_bytes,s.repeat_last_n,s.sampler_order,s.model_sampling_metadata,
        s.requested_sampling,s.effective_sampling,s.requested_thinking,s.enable_thinking,s.parser_supports_thinking,
        s.effective_seed,s.memory);
}
template<class A> void field(A& a, lc::GeneratedOutput& o) {
    fields(a,o.bytes,o.tokens,o.assistant.role,o.assistant.content,o.assistant.reasoning,o.replayable,o.partial,
        o.bytes_complete,o.parse_error,o.eog_token);
    if (o.assistant.role != lc::Role::assistant) invalid();
}
template<class A> void field(A& a, lc::Event& e) {
    // ModelInfo belongs to load completion; only generation dispositions live in turns.
    fields(a,e.type,e.request,e.text,e.statistics,e.finish,e.output);
    if (e.model || (e.type != lc::EventType::finished && e.type != lc::EventType::cancelled &&
        e.type != lc::EventType::error && e.type != lc::EventType::interrupted)) invalid();
}
template<class A> void field(A& a, Turn& t) {
    // Windows system_clock ticks since Unix epoch, in 100 ns units.
    using Ticks = std::chrono::duration<int64_t,std::ratio<1,10000000>>;
    auto ticks = std::chrono::duration_cast<Ticks>(t.created.time_since_epoch()).count();
    fields(a,t.user,t.text,t.reasoning,ticks,t.terminal,t.unsuccessful_regeneration,t.model_settings,
        t.system_prompt,t.sampling,t.thinking,t.attempt_text,t.attempt_reasoning);
    if constexpr (A::reading) t.created = std::chrono::system_clock::time_point(Ticks(ticks));
}
template<class A, class... T> void fields(A& a, T&... values) { (field(a,values),...); }

template<class... T> std::string pack(T&... values) {
    Writer writer;
    fields(writer,values...);
    return std::move(writer.bytes);
}
template<class... T> void unpack(std::string_view bytes, T&... values) {
    Reader reader{bytes};
    fields(reader,values...);
    if (!reader.bytes.empty()) invalid();
}
} // namespace ui::record
