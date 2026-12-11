"""Extract offline text-chat units from verified b13065 inputs at configure time."""
from pathlib import Path
import hashlib
import sys

root, output, inventory = map(Path, sys.argv[1:])
output.mkdir(parents=True, exist_ok=True)
for entry in inventory.read_text().splitlines():
    expected, name = entry.split()
    data = (root / name).read_bytes()
    header = f"blob {len(data)}\0".encode()
    if hashlib.sha1(header + data).hexdigest() != expected:
        sys.exit(f"Unexpected pinned chat source: {name}")

def select(name, ranges, directory="common"):
    lines = (root / directory / name).read_text(encoding="utf-8").splitlines(keepends=True)
    return "".join("".join(lines[first - 1:last]) for first, last in ranges)

def emit(name, text):
    path = output / name
    data = text.encode("utf-8")
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)

# Keep chat application and all registered text handlers. Omit the speech include,
# members, entry points and dictionary loading from template initialization.
chat = select("chat.cpp", [
    (1, 5), (7, 320), (323, 864), (990, 1090), (1120, None)
])
# Expose the existing PEG outcome alongside its mapped fields. An empty
# message alone cannot distinguish a successful alternative from a partial AST.
start = chat.index("common_chat_msg common_chat_peg_parse(")
end = chat.index(") {", start)
signature = chat[start:end]
checked = signature.replace("common_chat_peg_parse(", "common_chat_peg_parse_with_status(")
chat = '#include "native-parse.h"\n' + chat[:start] + checked + ", local_chat::detail::NativeParseStatus *status" + chat[end:]
flags = "common_peg_parse_flags flags = COMMON_PEG_PARSE_FLAG_LENIENT;"
chat = chat.replace(flags, "common_peg_parse_flags flags = status && status->strict ? COMMON_PEG_PARSE_FLAG_NONE : COMMON_PEG_PARSE_FLAG_LENIENT;")
result = "    auto result = parser.parse(ctx);"
chat = chat.replace(result, result + """
    if (status) {
        status->observe(ctx, result, is_partial, params.generation_prompt.size());
        if (status->strict && !status->matched) return {};
    }""", 1)
chat += "\n" + signature + """) {
    return common_chat_peg_parse_with_status(src_parser, input, is_partial, params, nullptr);
}
"""
emit("local-chat-common.cpp", chat)
# Model sampling metadata, pure string operations and native token conversion.
emit("local-chat-utils.cpp", '#include "sampling.h"\n#include <regex>\n#include <cstdarg>\n' +
     select("common.cpp", [(70, 77), (464, 511), (528, 591), (1079, 1137),
                           (1863, 1941)]).replace("static void common_init_sampler_from_model(",
                                                    "void common_init_sampler_from_model("))
# The excluded performance-report function references process memory fitting.
sampling = select("sampling.cpp", [(1, 3), (5, 559), (606, None)])
first = sampling.index("struct common_sampler * common_sampler_init(")
last = sampling.index("void common_sampler_free(", first)
prefix, sampling, suffix = sampling[:first], sampling[first:last], sampling[last:]
# Scope every native handle returned to the common constructor. The native
# chain takes a stage only after its vector insertion succeeds.
def change(old, new, count=1):
    global sampling
    if sampling.count(old) != count:
        sys.exit("Unexpected pinned sampler construction site: " + old)
    sampling = sampling.replace(old, new)

change("llama_sampler * grmr = nullptr;\n    llama_sampler * rbudget = nullptr;\n    llama_sampler * chain = llama_sampler_chain_init(lparams);",
       """using Owner = std::unique_ptr<llama_sampler, decltype(&llama_sampler_free)>;
    Owner grmr(nullptr, llama_sampler_free), rbudget(nullptr, llama_sampler_free);
    Owner chain(llama_sampler_chain_init(lparams), llama_sampler_free);
    if (!chain) throw std::bad_alloc();""")
change("std::vector<llama_sampler *> samplers;", """auto add_stage = [&](llama_sampler *stage) {
        Owner pending(stage, llama_sampler_free);
        if (!pending) throw std::bad_alloc();
        llama_sampler_chain_add(chain.get(), pending.get());
        pending.release();
    };""")
change("samplers.push_back(", "add_stage(", 17)
for name in ("llama_sampler_init_llg", "llama_sampler_init_grammar_lazy_patterns", "llama_sampler_init_grammar"):
    start = sampling.index("grmr = " + name + "(")
    old = sampling[start:sampling.index(";", start)]
    change(old, "grmr.reset(" + old.split(" = ", 1)[1] + ")")
start = sampling.index("rbudget = common_reasoning_budget_init")
old = sampling[start:sampling.index(";", start)]
change(old, "rbudget.reset(" + old.split(" = ", 1)[1] + ")")
for handle in ("grmr", "rbudget"):
    change("llama_sampler_accept(" + handle + ", token)", "llama_sampler_accept(" + handle + ".get(), token)")
change("    for (auto * smpl : samplers) {\n        llama_sampler_chain_add(chain, smpl);\n    }\n", "")
for field, name in (("grmr    ", "grmr"), ("rbudget ", "rbudget"), ("chain   ", "chain")):
    change("/* ."+field+"= */ "+name+",", "/* ."+field+"= */ "+name+".get(),")
change("llama_sampler_get_seed(chain) ^", "llama_sampler_get_seed(chain.get()) ^")
change("    return result;\n}", """    grmr.release();
    rbudget.release();
    chain.release();
    return result;
}""")
emit("local-chat-sampling.cpp", "#include <memory>\n" + prefix + sampling + suffix)

# Native factories pass an allocated context to this handle constructor.
# Use the interface's own release operation if the final allocation fails.
core = select("llama-sampler.cpp", [(1, None)], directory="src")
start = core.index("    return new llama_sampler {", core.index("struct llama_sampler * llama_sampler_init("))
end = core.index("\n}", start)
core = core[:start] + """    llama_sampler pending{iface, ctx};
    try {
        return new llama_sampler(pending);
    } catch (const std::bad_alloc &) {
        if (iface->free) iface->free(&pending);
        throw;
    }""" + core[end:]
start = core.index("    auto * ctx = new llama_sampler_grammar;")
end = core.index("\n}", start)
core = core[:start] + """    auto ctx = std::make_unique<llama_sampler_grammar>();
    ctx->vocab = vocab;
    if (grammar_str && grammar_str[0]) {
        ctx->grammar_str = grammar_str;
        ctx->grammar_root = grammar_root;
        ctx->grammar = llama_grammar_init_impl(vocab, grammar_str, grammar_root, lazy,
            trigger_patterns, num_trigger_patterns, trigger_tokens, num_trigger_tokens);
        if (!ctx->grammar) return nullptr;
    }
    return llama_sampler_init(&llama_sampler_grammar_i, ctx.release());""" + core[end:]
# Scope the arithmetic checks to the two Mirostat callbacks. The original
# softmax, ordering, distribution and RNG implementations remain shared.
first = core.index("static void llama_sampler_mirostat_apply(")
last = core.index("static void llama_sampler_mirostat_v2_reset(", first)
miro = core[first:last]
softmax = "    llama_sampler_softmax_impl(cur_p, true);"
for name in ("mirostat", "mirostat_v2"):
    start = miro.index(softmax, miro.index("static void llama_sampler_" + name + "_apply("))
    miro = miro[:start] + "    mirostat_check_input(*cur_p, ctx->mu, ctx->tau, ctx->eta);\n" + miro[start:]
    start = miro.index("    const int idx = llama_sample_dist(", start)
    miro = miro[:start] + "    mirostat_finish(*ctx, *cur_p);" + miro[miro.index("\n}", start):]
start = miro.index("    // Estimate s_hat")
end = miro.index(softmax, start)
miro = miro[:start] + "    llama_sampler_top_k_impl(cur_p, mirostat_estimate(*ctx, *cur_p));\n\n" + miro[end:]
checks = Path(__file__).with_name("mirostat-checks.h").read_text(encoding="utf-8")
core = core[:first] + checks + "\n" + miro + core[last:]
emit("local-llama-sampler.cpp", "#include <climits>\n#include <memory>\n" + core)

# GGML_BACKEND_DL=OFF selects static backend targets, but b13065 also compiles
# DLL probing and a directory search into its registry. Keep built-in registry
# construction, enumeration and device initialization. Retain library ABI.
registry = select("ggml-backend-reg.cpp", [
    (1, 2), (4, 6), (8, 13), (29, 95), (114, 115), (117, 182),
    (193, 226), (297, 399)
], directory="ggml/src")
registry = registry.replace("ggml_backend_reg_t reg, dl_handle_ptr handle = nullptr", "ggml_backend_reg_t reg")
registry = registry.replace("{ reg, std::move(handle) }", "{ reg }")
emit("builtin-registry.cpp", registry + """
ggml_backend_reg_t ggml_backend_load(const char *) { return nullptr; }
void ggml_backend_unload(ggml_backend_reg_t) {}
void ggml_backend_load_all() {}
void ggml_backend_load_all_from_path(const char *) {}
""")
