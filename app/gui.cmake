set(sqlite_dir "${workspace}/build/deps/sqlite")
file(SHA256 "${sqlite_dir}/sqlite3.c" sqlite_c_hash)
file(SHA256 "${sqlite_dir}/sqlite3.h" sqlite_h_hash)
if(NOT sqlite_c_hash STREQUAL "d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a" OR
   NOT sqlite_h_hash STREQUAL "40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6")
    message(FATAL_ERROR "Unexpected SQLite amalgamation inputs")
endif()
add_library(local-chat-sqlite STATIC "${sqlite_dir}/sqlite3.c")
target_include_directories(local-chat-sqlite PUBLIC "${sqlite_dir}")
target_compile_definitions(local-chat-sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_WAL SQLITE_TEMP_STORE=3 SQLITE_MAX_ATTACHED=0)
add_library(local-chat-storage STATIC "${workspace}/app/storage.cpp")
target_include_directories(local-chat-storage PRIVATE "${workspace}/inference")
target_compile_features(local-chat-storage PUBLIC cxx_std_20)
target_compile_definitions(local-chat-storage PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(local-chat-storage PRIVATE /utf-8 /W4 /MP2)
target_link_libraries(local-chat-storage PRIVATE local-chat-sqlite ole32 shell32 uuid)

set(IMGUI_DIR "${workspace}/build/deps/imgui")
add_library(local-chat-imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp")
target_include_directories(local-chat-imgui PUBLIC "${IMGUI_DIR}" "${IMGUI_DIR}/backends")
target_compile_definitions(local-chat-imgui PUBLIC
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS IMGUI_DISABLE_FILE_FUNCTIONS
    IMGUI_DISABLE_DEMO_WINDOWS IMGUI_IMPL_WIN32_DISABLE_GAMEPAD IMGUI_USE_WCHAR32)
target_compile_features(local-chat-imgui PUBLIC cxx_std_20)
target_compile_options(local-chat-imgui PRIVATE /utf-8 /MP2)

add_executable(local-chat WIN32
    "${workspace}/app/main.cpp" "${workspace}/app/interface.cpp" "${workspace}/app/settings.cpp"
    "${workspace}/app/appearance.cpp" "${workspace}/app/chat.cpp" "${workspace}/app/picker.cpp"
    "${workspace}/app/picker.rc" "${workspace}/app/markdown.cpp" "${workspace}/app/local-chat.manifest")
target_compile_options(local-chat PRIVATE /utf-8 /W4 /permissive- /MP2)
target_link_libraries(local-chat PRIVATE local-chat-imgui local-chat-storage inference-session ole32 shell32 uuid advapi32 d3d11 dxgi d3dcompiler dwmapi)
