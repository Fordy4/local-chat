cmake_minimum_required(VERSION 3.27)
if(GGML_CUDA)
    # The Windows CUDA driver-link shim is built against LIBCMT.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
project(LocalChat LANGUAGES C CXX)


if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Local Chat requires Windows x64 and MSVC.")
endif()

include(inference/session.cmake)
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib user32.lib gdi32.lib")
include(app/gui.cmake)
