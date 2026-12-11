#pragma once
#include "chat-peg-parser.h"

namespace local_chat::detail {

struct NativeParseStatus {
    bool strict = false;
    bool matched = false;
    bool needs_more_at_end = false;
    bool text_at_end = false;
    bool captures_prefill = false;

    void observe(const common_peg_parse_context &ctx, const common_peg_parse_result &result,
                 bool partial, size_t prefill) {
        if (result.end != ctx.input.size() || result.fail()) return;
        matched = result.success();
        needs_more_at_end = result.need_more_input();
        if (partial || (!strict && matched)) return;
        text_at_end = needs_more_at_end && ctx.input.size() == prefill;
        ctx.ast.visit(result, [&](const common_peg_ast_node &node) {
            if (node.start == node.end || (node.tag != common_chat_peg_builder::CONTENT &&
                                           node.tag != common_chat_peg_builder::REASONING)) return;
            if (node.start < prefill) captures_prefill = true;
            if (needs_more_at_end && node.end == result.end) text_at_end = true;
        });
    }
};
}

common_chat_msg common_chat_peg_parse_with_status(const common_peg_arena &, const common_chat_input &,
    bool partial, const common_chat_parser_params &, local_chat::detail::NativeParseStatus *);
