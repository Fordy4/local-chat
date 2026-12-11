$ErrorActionPreference = 'Stop'
$root = (Resolve-Path .).Path.Replace('\','/')
$scratch = "$root/build/verification/corrective/integrity"
$case = New-Item -ItemType Directory -Force "$scratch/case"
@'
cmake_minimum_required(VERSION 3.27)
project(verify_adaptations LANGUAGES CXX)
set(source_dir "${ROOT}/build/deps/llama.cpp")
if(BAD_LOADER)
    set(source_dir "${CMAKE_CURRENT_BINARY_DIR}/unexpected")
    file(MAKE_DIRECTORY "${source_dir}/src")
    file(WRITE "${source_dir}/src/llama-model-loader.cpp" "unexpected")
endif()
add_library(llama STATIC llama-model-loader.cpp llama-vocab.cpp)
include("${ROOT}/inference/native-loader.cmake")
if(BAD_VOCAB)
    set(source_dir "${CMAKE_CURRENT_BINARY_DIR}/unexpected")
    file(MAKE_DIRECTORY "${source_dir}/src")
    file(WRITE "${source_dir}/src/llama-vocab.cpp" "unexpected")
endif()
include("${ROOT}/inference/native-vocab.cmake")
set(common_dir "${source_dir}/common")
if(BAD_RENDERER)
    set(common_dir "${CMAKE_CURRENT_BINARY_DIR}/unexpected")
    file(MAKE_DIRECTORY "${common_dir}/jinja")
    file(WRITE "${common_dir}/jinja/caps.cpp" "unexpected")
endif()
include("${ROOT}/inference/bounded-renderer.cmake")
add_bounded_renderer(llama "${common_dir}")
'@ | Set-Content "$case/CMakeLists.txt"
$run = [Guid]::NewGuid().ToString('N')
foreach ($caseName in 'valid','BAD_LOADER','BAD_VOCAB','BAD_RENDERER') {
    $binary = "$scratch/$run-$caseName"
    $options = @("-DROOT=$root")
    if ($caseName -ne 'valid') { $options += "-D$caseName=ON" }
    cmake -G "Visual Studio 17 2022" -A x64 -S $case.FullName -B $binary @options > "$scratch/$caseName.log" 2>&1
    if ($caseName -eq 'valid') {
        if ($LASTEXITCODE) { throw "Clean regeneration failed (see $scratch/valid.log)" }
        $loader = Get-Content -Raw -LiteralPath "$binary/adapted-loader.cpp"
        $adoption = 'metadata_ptr\.reset\(gguf_init_from_file(?:_ptr)?\([^\n]*\);\s*ggml_context_ptr tensor_headers\(ctx\);\s*metadata = metadata_ptr\.get\(\);'
        if ([regex]::Matches($loader,$adoption).Count -ne 2 -or
            [regex]::Matches($loader,'contexts\.emplace_back\(std::move\(tensor_headers\)\)').Count -ne 2) {
            throw 'Native tensor headers must acquire an owner immediately and transfer that owner to the loader'
        }
        foreach ($relative in @('adapted-loader.cpp','adapted-vocab.cpp') + @(Get-ChildItem "$binary/native-renderer" -File |
                ForEach-Object { "native-renderer/$($_.Name)" })) {
            if ((Get-FileHash "$root/build-cpu/$relative").Hash -ne (Get-FileHash "$binary/$relative").Hash) {
                throw "Regenerated $relative differed"
            }
        }
    } else {
        $expected = if ($caseName -eq 'BAD_LOADER') { 'Unexpected pinned llama model loader' } elseif ($caseName -eq 'BAD_VOCAB') { 'Unexpected pinned llama vocabulary' } else { 'Unexpected pinned renderer source' }
        if (!$LASTEXITCODE -or !(Select-String -Quiet -SimpleMatch $expected "$scratch/$caseName.log")) {
            throw "Missing input rejection in $caseName"
        }
    }
    "$caseName passed"
}
$clean = "$scratch/$run-chat"
python "$root/inference/select-chat.py" "$root/build/deps/llama.cpp" $clean "$root/verification/chat-source-inventory.txt"
if ($LASTEXITCODE) { throw 'Clean chat selection failed' }
foreach ($file in Get-ChildItem -LiteralPath $clean -File) {
    if ((Get-FileHash $file.FullName).Hash -ne (Get-FileHash "$root/build-cpu/native-chat/$($file.Name)").Hash) {
        throw "Regenerated $($file.Name) differed"
    }
}
'chat regeneration passed'

# Verify the chat selection rejects a changed blob before slicing source.
$first = (Get-Content "$root/verification/chat-source-inventory.txt" -TotalCount 1).Split(' ')[1]
$inputRoot = "$scratch/$run-bad-chat"
$leaf = Join-Path $inputRoot $first
New-Item -ItemType Directory -Force (Split-Path $leaf) | Out-Null
Set-Content -LiteralPath $leaf 'unexpected'
python "$root/inference/select-chat.py" $inputRoot "$inputRoot/output" "$root/verification/chat-source-inventory.txt" *> "$scratch/BAD_CHAT.log"
if (!$LASTEXITCODE -or !(Select-String -Quiet -SimpleMatch 'Unexpected pinned chat source' "$scratch/BAD_CHAT.log")) {
    throw 'Missing chat input rejection'
}
'BAD_CHAT passed'
