# Only built-in local backends belong in the application or its probes.
foreach(flag BUILD_SHARED_LIBS LLAMA_USE_SYSTEM_GGML LLAMA_BUILD_COMMON LLAMA_BUILD_TOOLS
        LLAMA_BUILD_SERVER LLAMA_BUILD_APP LLAMA_BUILD_UI LLAMA_USE_PREBUILT_UI LLAMA_CONNECT
        LLAMA_BUILD_MTMD LLAMA_BUILD_EXAMPLES LLAMA_BUILD_TESTS LLAMA_TOOLS_INSTALL LLAMA_TESTS_INSTALL
        LLAMA_OPENSSL LLAMA_SUBPROCESS LLAMA_LLGUIDANCE GGML_BUILD_TESTS GGML_BUILD_EXAMPLES
        GGML_RPC GGML_VIRTGPU GGML_VIRTGPU_BACKEND GGML_BACKEND_DL GGML_CPU_ALL_VARIANTS
        GGML_NATIVE GGML_AVX512 GGML_BLAS GGML_LLAMAFILE GGML_OPENMP GGML_OPENMP_FETCH
        GGML_CCACHE GGML_STATIC GGML_CUDA_NCCL GGML_OPENCL GGML_HIP GGML_SYCL GGML_WEBGPU GGML_OPENVINO)
    set(${flag} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(flag GGML_CPU GGML_AVX2 GGML_BMI2 FETCHCONTENT_FULLY_DISCONNECTED)
    set(${flag} ON CACHE BOOL "" FORCE)
endforeach()
if(GGML_CUDA)
    set(GGML_CUDA_CCCL_VERSION "" CACHE STRING "" FORCE)
    set(GGML_CUDA_FA ON CACHE BOOL "" FORCE)
    set(GGML_CUDA_FA_ALL_QUANTS OFF CACHE BOOL "" FORCE)
    set(CMAKE_CUDA_RUNTIME_LIBRARY Shared)
    set(CMAKE_CUDA_ARCHITECTURES "75-real;80-real;86-real;89-real;90-real;120a-real" CACHE STRING "Native CUDA targets")
endif()
# Keep source diagnostics in the linked probes relative to this checkout.
get_filename_component(workspace "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
file(TO_NATIVE_PATH "${workspace}" workspace_native)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${workspace_native}>"
                    "$<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/d1trimfile:${workspace_native}>")

set(source_dir "${CMAKE_CURRENT_LIST_DIR}/../build/deps/llama.cpp")
if(LLAMA_BUILD_COMMON OR GGML_RPC OR GGML_BACKEND_DL OR GGML_VIRTGPU OR
   GGML_VIRTGPU_BACKEND OR NOT GGML_CPU OR (GGML_CUDA AND GGML_VULKAN))
    message(FATAL_ERROR "Verification requires built-in CPU and at most one local GPU backend")
endif()
# This is a verified source snapshot without upstream Git metadata. ggml's
# automatic probe otherwise finds the enclosing Local Chat checkout.
set(LLAMA_BUILD_COMMIT "5bc3f57a4c96b5dc1e3537404643a969db190c2e")
set(LLAMA_BUILD_NUMBER 13065)
set(GIT_EXE OFF)
add_subdirectory("${source_dir}" l EXCLUDE_FROM_ALL)

include("${CMAKE_CURRENT_LIST_DIR}/native-loader.cmake")

set(common_dir "${source_dir}/common")
include(${CMAKE_CURRENT_LIST_DIR}/native-chat.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/native-vocab.cmake)
add_library(inference-session STATIC
    ${CMAKE_CURRENT_LIST_DIR}/session.cpp ${CMAKE_CURRENT_LIST_DIR}/engine.cpp ${CMAKE_CURRENT_LIST_DIR}/chat-template.cpp ${CMAKE_CURRENT_LIST_DIR}/model-files.cpp)
target_include_directories(inference-session PUBLIC ${CMAKE_CURRENT_LIST_DIR} PRIVATE "${source_dir}/src")
target_compile_features(inference-session PUBLIC cxx_std_20)
target_compile_definitions(inference-session PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(inference-session PRIVATE /utf-8 /bigobj)
target_link_libraries(inference-session PRIVATE psapi PUBLIC native-chat)
include(${CMAKE_CURRENT_LIST_DIR}/bounded-renderer.cmake)
add_bounded_renderer(inference-session "${common_dir}")
if(GGML_CUDA)
    target_compile_definitions(inference-session PRIVATE LOCAL_CHAT_GPU="CUDA")
elseif(GGML_VULKAN)
    target_compile_definitions(inference-session PRIVATE LOCAL_CHAT_GPU="Vulkan")
endif()
