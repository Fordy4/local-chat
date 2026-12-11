# Run in an x64 developer shell. Inspect an existing build without executing the probe.
param([Parameter(Mandatory)][ValidateSet('cpu','cuda','vulkan')][string]$Variant,
    [ValidateSet('model-check','session-check','local-chat')][string]$Target = 'model-check')
$ErrorActionPreference = 'Stop'
$dumpbin = (Get-Command dumpbin.exe -CommandType Application).Source
$build = (Resolve-Path "build-$Variant").Path
$cache = Get-Content -LiteralPath "$build/CMakeCache.txt"

$disabled = @(
    'LLAMA_BUILD_COMMON','LLAMA_BUILD_SERVER','LLAMA_BUILD_TOOLS','LLAMA_BUILD_APP','LLAMA_BUILD_UI',
    'LLAMA_USE_PREBUILT_UI','LLAMA_CONNECT','LLAMA_BUILD_MTMD','LLAMA_BUILD_TESTS','LLAMA_BUILD_EXAMPLES',
    'LLAMA_OPENSSL','LLAMA_SUBPROCESS','LLAMA_LLGUIDANCE','GGML_RPC','GGML_VIRTGPU','GGML_VIRTGPU_BACKEND',
    'GGML_BACKEND_DL','GGML_CUDA_NCCL','GGML_OPENMP_FETCH','GGML_OPENCL','GGML_WEBGPU','GGML_SYCL',
    'GGML_HIP','GGML_OPENVINO','BUILD_SHARED_LIBS'
)
foreach ($flag in $disabled) {
    if (!($cache -match "^$($flag):BOOL=OFF$")) { throw "Unexpected cache setting for $flag" }
}
$seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$queue = [Collections.Generic.Queue[string]]::new()
$queue.Enqueue("$build/$Target.vcxproj")
$linked = @()
while ($queue.Count) {
    $path = [IO.Path]::GetFullPath($queue.Dequeue())
    if (!$seen.Add($path)) { continue }
    [xml]$project = Get-Content -LiteralPath $path -Raw
    foreach ($ref in $project.SelectNodes('//*[local-name()="ProjectReference"][@Include]')) {
        $queue.Enqueue([IO.Path]::GetFullPath($ref.Include, (Split-Path $path)))
    }
    $linked += $project.SelectNodes('//*[local-name()="AdditionalDependencies"]') | ForEach-Object InnerText
}
$actual = $seen | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) } | Sort-Object -Unique
$expected = @($Target,'llama','ggml','ggml-base','ggml-cpu','ZERO_CHECK')
if ($Target -in 'session-check','local-chat') { $expected += 'inference-session','native-chat' }
if ($Target -eq 'local-chat') { $expected += 'local-chat-imgui','local-chat-storage','local-chat-sqlite' }
if ($Variant -ne 'cpu') { $expected += "ggml-$Variant" }
if ($Variant -eq 'vulkan') { $expected += 'vulkan-shaders-gen' }
if (Compare-Object $expected $actual) { throw "Unexpected project graph: $actual" }

$commands = "$build/$Target.dir/Release/$Target.tlog/link.command.1.tlog"
$linkCommand = Get-Content -Raw -LiteralPath $commands
$linked += $linkCommand
if ($Target -in 'session-check','local-chat') {
    $inventory = Get-Content "$PSScriptRoot/chat-source-inventory.txt" | ForEach-Object { ($_ -split ' ')[1] }
    $expectedUnits = @($inventory | Where-Object {
        $_ -match '^common/.*\.cpp$' -and $_ -notmatch '^common/(chat|common|sampling)\.cpp$'
    } | ForEach-Object { [IO.Path]::GetFileName($_) })
    $expectedUnits += 'local-chat-common.cpp','local-chat-utils.cpp','local-chat-sampling.cpp','chat-log.cpp'
    $items = Get-Content "$build/native-chat.dir/Release/native-chat.tlog/Cl.items.tlog"
    $units = $items | ForEach-Object { [IO.Path]::GetFileName(($_ -split ';')[0]) }
    if (Compare-Object ($expectedUnits | Sort-Object) ($units | Sort-Object)) { throw 'Unexpected native chat compilation inputs' }
    if ($linkCommand -notmatch 'native-chat\.lib' -or $linkCommand -notmatch 'inference-session\.lib') { throw 'Missing session archives in link command' }
    "Compiled native chat units: $($units -join ', ')"
}
$excludedUnit = '[/\\](cpp-httplib|httplib|download|subprocess|hf-cache|chat-tts-norm|ggml-backend-dl|ggml-backend-reg|rpc)[./\\-]'
foreach ($projectFile in $seen) {
    $name = [IO.Path]::GetFileNameWithoutExtension($projectFile)
    if ($name -notin 'ZERO_CHECK','vulkan-shaders-gen') {
        $release = Join-Path (Split-Path $projectFile) "$name.dir/Release"
        $folders = @(Get-ChildItem -LiteralPath $release -Directory -Filter "*.tlog")
        if ($folders.Count -ne 1) { throw "Expected one Release tracking directory for $name" }
        $tlogs = $folders[0].FullName
        $compiled = @(if (Test-Path "$tlogs/Cl.items.tlog") {
            Get-Content "$tlogs/Cl.items.tlog" | ForEach-Object { ($_ -split ';')[0] }
        })
        if (Test-Path "$tlogs/CudaCompile.read.1u.tlog") {
            $compiled += @(Get-Content "$tlogs/CudaCompile.read.1u.tlog" | Where-Object { $_ -match '^\^.*\.cu$' })
        }
        if (!$compiled.Count -or $compiled -match $excludedUnit) { throw "Unexpected or absent compile records for $name" }
        if ($name -eq 'local-chat-sqlite' -and
            ($compiled.Count -ne 1 -or [IO.Path]::GetFullPath($compiled[0]) -ne (Resolve-Path 'build/deps/sqlite/sqlite3.c').Path)) {
            throw 'Expected only the staged C amalgamation in the SQLite archive'
        }
        if ($name -eq 'llama' -and !($compiled -match '[/\\]local-llama-sampler\.cpp$')) {
            throw 'Adapted native sampler absent from compiler records'
        }
        "$name compile records ($($compiled.Count)): $($compiled -join ', ')"
    }
    [xml]$definition = Get-Content -Raw -LiteralPath $projectFile
    foreach ($node in $definition.SelectNodes('//*[local-name()="ClCompile" or local-name()="CudaCompile"][@Include]')) {
        if ($node.Include -match $excludedUnit) {
            throw "Excluded production source: $($node.Include)"
        }
    }
}
$exe = "$build/Release/$Target.exe"
$headers = & $dumpbin /nologo /headers $exe
if ($LASTEXITCODE -or !($headers -match '8664 machine \(x64\)')) { throw 'Expected an x64 PE' }
"Delay-import directory: $(($headers | Select-String 'Delay Import Directory' | ForEach-Object { $_.Line.Trim() }) -join ', ')"
$imports = & $dumpbin /nologo /imports $exe
if ($LASTEXITCODE) { throw 'PE import inspection failed' }
$forbidden = 'ws2_32|wsock32|mswsock|winhttp|wininet|urlmon|dnsapi|libcurl|libssl|libcrypto|cpp-httplib|ggml-rpc|nccl|llama-common|llama-server|WSAStartup'
if ($imports -match $forbidden -or $linked -match $forbidden) { throw 'Unexpected network component' }
if ($imports -match '\b(CreateProcess[AW]|ShellExecute(Ex)?[AW]|WinExec|_w?popen)\b') { throw 'Unexpected process-launch import' }

$libs = @("$build/l/src/Release/llama.lib")
foreach ($core in 'ggml','ggml-base','ggml-cpu') { $libs += "$build/l/ggml/src/Release/$core.lib" }
if ($Variant -ne 'cpu') { $libs += "$build/l/ggml/src/ggml-$Variant/Release/ggml-$Variant.lib" }
if ($Target -in 'session-check','local-chat') { $libs += "$build/Release/inference-session.lib","$build/Release/native-chat.lib" }
if ($Target -eq 'local-chat') {
    $libs += "$build/Release/local-chat-imgui.lib","$build/Release/local-chat-storage.lib","$build/Release/local-chat-sqlite.lib"
    $sqlite = Get-Content -Raw "$build/local-chat-sqlite.vcxproj"
    foreach ($define in 'SQLITE_THREADSAFE=1','SQLITE_OMIT_LOAD_EXTENSION','SQLITE_OMIT_WAL','SQLITE_TEMP_STORE=3','SQLITE_MAX_ATTACHED=0') {
        if (!$sqlite.Contains($define)) { throw "Missing SQLite configuration $define" }
    }
    $symbols = & $dumpbin /nologo /linkermember:1 "$build/Release/local-chat-sqlite.lib"
    if ($LASTEXITCODE -or $symbols -match '\bsqlite3_(enable_load_extension|load_extension)\b') { throw 'SQLite extension loading present' }
    if ($Variant -eq 'cpu' -and $imports -match 'cublas|cudart|vulkan-1') { throw 'GPU runtime imported by CPU application' }
    [xml]$imguiProject = Get-Content -Raw "$build/local-chat-imgui.vcxproj"
    if (!($imguiProject.SelectNodes('//*[local-name()="PreprocessorDefinitions"]') |
        Where-Object { $_.InnerText -match 'IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS' })) { throw 'Missing ImGui shell exclusion' }
}
$registrySymbols = & $dumpbin /nologo /linkermember:1 "$build/l/ggml/src/Release/ggml.lib"
if ($LASTEXITCODE -or $registrySymbols -match 'dl_load_library|dl_get_sym|ggml_backend_load_best') {
    throw 'Dynamic backend discovery present in ggml archive'
}
$defaults = foreach ($lib in $libs) {
    $directives = & $dumpbin /nologo /directives $lib
    if ($LASTEXITCODE -or $directives -match $forbidden) { throw "Unexpected directives in $lib" }
    foreach ($hit in ($directives | Select-String -AllMatches '/DEFAULTLIB:"?([^"\s]+)')) {
        foreach ($match in $hit.Matches) { $match.Groups[1].Value }
    }
}
$defaults = $defaults | Sort-Object -Unique
if ($Variant -eq 'cuda' -and ('LIBCMT' -notin $defaults -or ($defaults -match '^(msvcrt|msvcprt)(\.lib)?$'))) {
    throw "Unexpected CUDA CRT directives: $defaults"
}
"Reachable projects: $($actual -join ', ')"
"Link dependencies: $(($linked | Sort-Object -Unique) -join ' / ')"
"Archive default libraries: $($defaults -join ', ')"
"Imported DLLs: $(($imports | Where-Object { $_ -match '^\s+[\w.-]+\.dll\s*$' } | ForEach-Object Trim) -join ', ')"
