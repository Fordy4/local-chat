#pragma once

#include "llama.h"
#include <string>
#include <utility>
#include <vector>

namespace local_chat::detail {
using InputSpans = std::vector<std::pair<size_t, size_t>>;
std::vector<llama_token> tokenize_marked(const llama_vocab &, const std::string &, const InputSpans &);
}
