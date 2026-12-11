set(chat_inventory "${CMAKE_CURRENT_LIST_DIR}/../verification/chat-source-inventory.txt")
set(chat_selector "${CMAKE_CURRENT_LIST_DIR}/select-chat.py")
set(chat_generated "${CMAKE_CURRENT_BINARY_DIR}/native-chat")
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(STRINGS "${chat_inventory}" inventory)
set(chat_sources)
foreach(entry IN LISTS inventory)
    string(REGEX REPLACE "^[0-9a-f]+ " "" path "${entry}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source_dir}/${path}")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${chat_selector}" "${chat_inventory}"
    "${CMAKE_CURRENT_LIST_DIR}/mirostat-checks.h")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${chat_selector}" "${source_dir}" "${chat_generated}" "${chat_inventory}"
                COMMAND_ERROR_IS_FATAL ANY)
# Reviewed compilation allowlist, independent of files staged for inspection or tests.
set(chat_units chat-auto-parser-generator chat-auto-parser-helpers chat-diff-analyzer
    chat-peg-parser json-schema-to-grammar json-schema peg-parser reasoning-budget trie)
set(chat_handlers apertus cohere2moe deepseek functionary-v3-2 gemma4 gigachat-v3
    gpt-oss harmony-xml inkling k2-horizon kimi-k2 kimi-k3 lfm2 ling3 llm-jp-harmony
    minicpm5 minimax-m3 ministral3 muse-glimmer muse-spark olala parsers qwen3-coder translate-gemma)
foreach(unit IN LISTS chat_units)
    list(APPEND chat_sources "${common_dir}/${unit}.cpp")
endforeach()
foreach(unit IN LISTS chat_handlers)
    list(APPEND chat_sources "${common_dir}/parsers/${unit}.cpp")
endforeach()
function(add_chat_helpers target)
    add_library(${target} STATIC EXCLUDE_FROM_ALL ${chat_sources}
        "${chat_generated}/local-chat-common.cpp" "${chat_generated}/local-chat-utils.cpp"
        "${chat_generated}/local-chat-sampling.cpp" "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/chat-log.cpp")
    target_compile_features(${target} PUBLIC cxx_std_20)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE /utf-8 /bigobj)
    target_include_directories(${target} PUBLIC "${common_dir}" PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
    target_link_libraries(${target} PUBLIC llama vendor::nlohmann)
endfunction()
add_chat_helpers(native-chat)
add_chat_helpers(reference-native-chat)

# Keep the pinned native factories and algorithms with scoped handle adoption.
get_target_property(llama_sources llama SOURCES)
if(NOT "llama-sampler.cpp" IN_LIST llama_sources)
    message(FATAL_ERROR "Unexpected native sampler build inputs")
endif()
list(REMOVE_ITEM llama_sources "llama-sampler.cpp")
list(APPEND llama_sources "${chat_generated}/local-llama-sampler.cpp")
set_property(TARGET llama PROPERTY SOURCES "${llama_sources}")
# These C-linkage APIs are implemented by C++ factories and a vector.
# MSVC /EHsc otherwise assumes the calls cannot unwind on allocation failure.
set_source_files_properties("${chat_generated}/local-llama-sampler.cpp" TARGET_DIRECTORY llama
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON COMPILE_OPTIONS /EHsc-)
set_source_files_properties("${chat_generated}/local-chat-sampling.cpp" PROPERTIES COMPILE_OPTIONS /EHsc-)

get_target_property(ggml_sources ggml SOURCES)
foreach(unit IN ITEMS ggml-backend-dl.cpp ggml-backend-reg.cpp)
    if(NOT unit IN_LIST ggml_sources)
        message(FATAL_ERROR "Unexpected pinned ggml registry build inputs")
    endif()
    list(REMOVE_ITEM ggml_sources "${unit}")
endforeach()
list(APPEND ggml_sources "${chat_generated}/builtin-registry.cpp")
set_property(TARGET ggml PROPERTY SOURCES "${ggml_sources}")
target_include_directories(ggml PRIVATE "${source_dir}/ggml/src")
