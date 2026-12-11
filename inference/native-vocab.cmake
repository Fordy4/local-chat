set(vocab "${source_dir}/src/llama-vocab.cpp")
file(SHA256 "${vocab}" digest)
if(NOT digest STREQUAL "8dae4ad0c94659f37ac34caca3d2eb7d73da8158bae84665bd0a5036c7f34af1")
    message(FATAL_ERROR "Unexpected pinned llama vocabulary")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vocab}")
file(READ "${vocab}" code)
# Preserve the original single tokenizer session. Skip only protected control
# matches in the special-token partition pass, before ordinary segmentation.
set(anchor "                    // no occurrences found, stop processing this fragment for a given special token")
string(FIND "${code}" "${anchor}" first)
string(FIND "${code}" "${anchor}" last REVERSE)
if(first LESS 0 OR NOT first EQUAL last)
    message(FATAL_ERROR "Unexpected native special-token partition sites")
endif()
set(check [=[
                    if (input_spans && (data.attr & (LLAMA_TOKEN_ATTR_CONTROL | LLAMA_TOKEN_ATTR_UNKNOWN))) {
                        const std::string_view fragment_text(raw_text.data(), raw_text_base_offset + raw_text_base_length);
                        while (match != std::string::npos) {
                            auto it_span = std::lower_bound(input_spans->begin(), input_spans->end(), match,
                                [](const auto & span, size_t pos) { return span.second <= pos; });
                            if (it_span == input_spans->end() || match + text.size() <= it_span->first) break;
                            match = fragment_text.find(text, it_span->second);
                        }
                    }
]=])
string(REPLACE "${anchor}" "${check}\n${anchor}" code "${code}")
set(prefix [=[
#include "prompt-tokens.h"
static thread_local const local_chat::detail::InputSpans * input_spans = nullptr;
]=])
set(suffix [=[
std::vector<llama_token> local_chat::detail::tokenize_marked(
        const llama_vocab & vocab, const std::string & text, const InputSpans & spans) {
    struct Restore {
        const InputSpans * previous;
        ~Restore() { input_spans = previous; }
    } restore{input_spans};
    input_spans = &spans;
    return vocab.tokenize(text, true, true);
}
]=])
set(output "${CMAKE_CURRENT_BINARY_DIR}/adapted-vocab.cpp")
configure_file("${CMAKE_CURRENT_LIST_DIR}/prompt-tokens.h" "${CMAKE_CURRENT_BINARY_DIR}/prompt-tokens.h" COPYONLY)
file(CONFIGURE OUTPUT "${output}" CONTENT "${prefix}\n@code@\n${suffix}\n" @ONLY)
get_target_property(sources llama SOURCES)
list(FIND sources llama-vocab.cpp index)
if(index LESS 0)
    message(FATAL_ERROR "Unexpected vocabulary source list")
endif()
list(REMOVE_AT sources ${index})
list(INSERT sources ${index} "${output}")
set_property(TARGET llama PROPERTY SOURCES "${sources}")
set_source_files_properties("${output}" TARGET_DIRECTORY llama PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
