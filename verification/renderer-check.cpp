#include "jinja/parser.h"
#include "marked-text.h"
#include "render-limits.h"
#include <stdexcept>

void check_renderer_values() {
    for (int64_t n : { -2000000000LL, -1LL, 0LL, 1LL, 2000000000LL }) {
        jinja::value_int_t i(n);
        jinja::value_float_t f(n == 0 ? -0.0 : static_cast<double>(n));
        if (!(i == f) || i.unique_hash().digest() != f.unique_hash().digest())
            throw std::runtime_error("Equivalent numeric keys hash differently");
    }
    auto run = [](const std::string &source, size_t allowance) {
        auto ast = jinja::parse_from_tokens(jinja::lexer{}.tokenize(source));
        jinja::context ctx(source);
        local_chat::detail::RenderScope scope;
        scope.copied = allowance;
        return jinja::render_string_parts(jinja::runtime::gather_string_parts(jinja::runtime(ctx).execute(ast)));
    };
    for (std::string source : {
             "{% set a = range(100) %}{% set b=a.slice(0,100,1) %}{{ b | length }}",
             "{% set a = ['long text', 'more text'] %}{% set b = a | tojson %}{{ b }}"}) {
        bool limited = false;
        try { run(source, 64); }
        catch (const std::exception &) { limited = true; }
        if (!limited || run(source, 1u << 20).empty()) throw std::runtime_error("Materialization guard or reuse failed");
    }
    {
        local_chat::detail::RenderScope scope;
        scope.copied = 80;
        bool preflight = false;
        try {
            local_chat::detail::marked::replace(jinja::string(std::string(16, 'a')), jinja::string("a"),
                                               jinja::string("12345678"), -1);
        } catch (const std::length_error &) { preflight = scope.copied == 80; }
        if (!preflight) throw std::runtime_error("Growing replacement started copying before preflight");
    }
    for (const std::string source : {
            "{{ 'aaaa'.replace('a', 'abcdefghijklmnop') }}",
            "{% set discarded = 'aaaa'.replace('', 'abcdefghijklmnop') %}ok"}) {
        bool refused = false;
        try { run(source, 32); } catch (const std::exception &e) {
            refused = std::string_view(e.what()).find("materialization or work limit") != std::string_view::npos;
        }
        if (!refused || run(source, 8192).empty()) throw std::runtime_error("Replacement preflight or reuse failed");
    }
    if (run("{{ 'aba'.replace('a','XX') }}|{{ 'ab'.replace('',':') }}|{{ 'abc'.replace('b','') }}", 8192)
            != "XXbXX|:a:b:|ac") throw std::runtime_error("Replacement bytes differed");
    const std::string nested = "{{ " + std::string(200, '(') + "1" + std::string(200, ')') + " }}";
    bool rejected = false;
    try { run(nested, 1u << 20); }
    catch (const std::exception &) { rejected = true; }
    if (!rejected) throw std::runtime_error("Expected native recursion refusal");
}
