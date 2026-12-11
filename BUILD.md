# Build Local Chat for Windows x64

Once the public v1.0.0 tag is available, obtain the **Source code (zip)** archive for that tag from the repository’s GitHub release page and extract it to a local working directory. The build also accepts a checkout of the same tag. Run the blocks below in order from the directory containing the root `CMakeLists.txt`. Dependency acquisition uses the network. After the sources and tools are present, configuration, compilation, packaging and inference run locally.

## Tools

Use an x64 developer shell for licensed Visual Studio Community 2022 17.14.46 with Desktop development with C++, the v143 x64 toolset (14.44.35207, compiler 19.44.35230), its x64 Release redistributables and Windows SDK 10.0.26100.0. The package script expects the VC Redist directory version 14.44.35112 and CRT DLL version 14.44.35211.0. Select this VS instance explicitly if several are installed.

Use PowerShell 7.4 or later, CMake 4.4.4 (project minimum 3.27), Git for Windows and Python 3.12 on PATH as `python`. These tools are only needed for development.

- **CUDA** needs Toolkit 13.2 Update 2, nvcc 13.2.86, Visual Studio integration, bundled CCCL 3.2.0 and cuBLAS/cuBLASLt 13.4.1.3. Install the Windows x86-64 development components. Check the installer’s NVIDIA signature and the toolkit component versions against the vendor manifest. [CUDA archive](https://developer.nvidia.com/cuda-13-2-2-download-archive) · [Component manifest](https://developer.download.nvidia.com/compute/cuda/redist/redistrib_13.2.2.json)
- **Vulkan** needs LunarG Windows x64 SDK 1.4.357.0 with headers, x64 import library, glslc and SPIRV-Headers CMake metadata. Installer SHA-256 is `81f474711e9042f4cd22b31b2f7a8870db2e428b21586fb43dd80150be97310d`. [Versioned installer](https://sdk.lunarg.com/sdk/download/1.4.357.0/windows/vulkansdk-windows-X64-1.4.357.0.exe)
- CPU-only development needs neither GPU SDK. Packaging all three editions needs both. For execution, consult the [hardware and driver table](README.md#choose-an-edition).

## Acquire and verify the source inputs

The build expects three directories under `build/deps`. The following commands use the upstream tag to fetch each tree, check the full commit and materialize only the selected files. Preserve upstream file bytes, including line endings. The Git operations below act on the dependency directories.

```powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$deps = 'build/deps'
New-Item -Type Directory -Force $deps | Out-Null
$llama = "$deps/llama.cpp"
$imgui = "$deps/imgui"

function Get-PinnedSource($dir, $url, $tag, $pin, $paths) {
    git clone --depth 1 --filter=blob:none --no-checkout --branch $tag $url $dir
    if ((git -C $dir rev-parse HEAD) -ne $pin) { throw "Unexpected $tag commit" }
    git -C $dir -c core.autocrlf=false restore --source=HEAD --staged --worktree -- @paths
    # Check the bytes of each materialized file against the pinned Git index.
    @'
import hashlib, pathlib, subprocess, sys
root = pathlib.Path(sys.argv[1])
rows = subprocess.check_output(["git", "-C", root, "ls-files", "--stage", "-z"])
for row in rows.split(b"\0"):
    if not row:
        continue
    meta, path = row.split(b"\t", 1)
    data = (root / path.decode("utf-8")).read_bytes()
    header = f"blob {len(data)}\0".encode()
    if hashlib.sha1(header + data).hexdigest() != meta.split()[1].decode():
        raise SystemExit(f"Git blob mismatch: {path!r}")
'@ | python - $dir
}

$chatFiles = Get-Content verification/chat-source-inventory.txt |
    ForEach-Object { ($_ -split ' ', 2)[1] }
$llamaFiles = @('CMakeLists.txt','LICENSE','cmake','ggml','include','src','vendor','licenses',
    'common/jinja','common/json.cpp','common/json.h','common/unicode.cpp','common/unicode.h') + $chatFiles
Get-PinnedSource $llama https://github.com/ggml-org/llama.cpp.git b13065 5bc3f57a4c96b5dc1e3537404643a969db190c2e $llamaFiles

$imguiFiles = @('LICENSE.txt','docs/FONTS.md','imconfig.h','imgui.h','imgui_internal.h',
    'imstb_rectpack.h','imstb_textedit.h','imstb_truetype.h','imgui.cpp','imgui_draw.cpp',
    'imgui_tables.cpp','imgui_widgets.cpp','backends/imgui_impl_win32.cpp',
    'backends/imgui_impl_win32.h','backends/imgui_impl_dx11.cpp','backends/imgui_impl_dx11.h')
Get-PinnedSource $imgui https://github.com/ocornut/imgui.git v1.93.1 1ddd7ee13d12cf2663ca175141e38398fab39711 $imguiFiles
```

SQLite 3.55.0 uses two files from the official 3550000 amalgamation. Check the ZIP with **SHA3-256** before extracting. CMake separately checks the SHA-256 of both extracted files. [SQLite amalgamation](https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip)

```powershell
Invoke-WebRequest https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip -OutFile "$deps/sqlite.zip"
@'
from pathlib import Path
import hashlib, zipfile
root = Path("build/deps")
archive = root / "sqlite.zip"
if hashlib.sha3_256(archive.read_bytes()).hexdigest() != "d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214":
    raise SystemExit("Unexpected SQLite ZIP")
out = root / "sqlite"
out.mkdir()
with zipfile.ZipFile(archive) as z:
    for name in ("sqlite3.c", "sqlite3.h"):
        (out / name).write_bytes(z.read("sqlite-amalgamation-3550000/" + name))
'@ | python -
```

The chat inventory includes required upstream headers, parser units, six templates and four reference test sources. Configuration validates all inventory blobs, the renderer SHA-256 list and the loader and vocabulary input hashes. It generates the local-file loader ownership changes, marked-input tokenizer, built-in backend registry, selected chat and sampler code (including Mirostat arithmetic checks), and bounded Jinja renderer in each build tree. Keep the selectors, renderer patch and its context lines intact. No manual patching or separate llama.cpp build is needed.

## Configure and build

Open the x64 developer shell for the chosen installation and start PowerShell 7 in it. Check that `VSINSTALLDIR` identifies that installation, `CUDA_PATH` points to Toolkit 13.2 and `VULKAN_SDK` points to 1.4.357.0. The CUDA selector uses the installed toolkit's own Visual Studio integration files under `extras/visual_studio_integration/MSBuildExtensions`. Run only the configuration lines for the editions you need. Use fresh, separate build directories.

```powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$env:WindowsSDKVersion = '10.0.26100.0\'
if (!$env:VSINSTALLDIR) { throw 'Start the Visual Studio x64 developer shell' }
$instance = (Resolve-Path $env:VSINSTALLDIR).Path.TrimEnd('\')
$base = @('-G','Visual Studio 17 2022','-A','x64',
    "-DCMAKE_GENERATOR_INSTANCE=$instance",'-DCMAKE_CONFIGURATION_TYPES=Release')
cmake -S . -B build-cpu @base -T v143 -DGGML_CUDA=OFF -DGGML_VULKAN=OFF
cmake -S . -B build-cuda @base -T "v143,cuda=$env:CUDA_PATH" -DGGML_CUDA=ON -DGGML_VULKAN=OFF
cmake -S . -B build-vulkan @base -T v143 -DGGML_CUDA=OFF -DGGML_VULKAN=ON
foreach ($edition in 'cpu','cuda','vulkan') {
    cmake --build "build-$edition" --config Release --target local-chat --parallel 2 -- /p:CL_MPCount=1 /p:MultiProcMaxCount=1
    pwsh -NoProfile -File verification/audit-model.ps1 -Variant $edition -Target local-chat
}
```

For a single edition, limit the loop to that edition. The root project sets offline build options and CUDA architectures. CPU and Vulkan use the dynamic Release CRT. CUDA uses the static Release CRT and the toolkit’s hybrid runtime linkage. The executable is at `build-<edition>/Release/local-chat.exe`. To run CUDA directly from its build directory, add `$env:CUDA_PATH\bin\x64` to the current process’s PATH.

## Verification and packaging

The audit above checks the reachable projects, compile records, link inputs and PE imports. In all three trees the expected SHA-256 of `native-chat/local-llama-sampler.cpp` is `d0c47e6048151bc7aab2787fb50389bc5f03068e35ff7b8248cf33bef0c77e32`. For model-independent sampler and native chat comparisons, use the separate verification project in its own CPU tree and the same shell.

```powershell
cmake -S verification -B build/check @base -T v143 -DGGML_CUDA=OFF -DGGML_VULKAN=OFF
cmake --build build/check --config Release --target mirostat-check chat-reference chat-candidate --parallel 2
& ./build/check/Release/mirostat-check.exe
python verification/compare-chat.py build/check/Release/chat-reference.exe build/check/Release/chat-candidate.exe
```

After building and auditing all three production editions, package their fresh executables. Use a new output run name each time.

```powershell
python packaging/package.py v1-final
Get-Content build/packages/v1-final/SHA256SUMS.txt
Get-FileHash build/packages/v1-final/*.zip -Algorithm SHA256
```

The packager checks pinned vendor DLL hashes, x64 imports, ZIP membership and extracted file hashes. It emits three intermediate payload ZIPs, per-edition inventories, a manifest and checksums. Test the extracted apps on Windows with the required drivers and no development tools on PATH. With connectivity unavailable, load a trusted local GGUF, send a message, quit, reopen the saved chat and send a follow-up on each intended backend. Record driver versions and any globally installed redistributable when qualifying portability. A static import check alone cannot establish runtime network behavior.

## Build the offline installers

Use the x64 edition of Inno Setup **7.1.1**. The installer build takes local ZIPs and their verified checksum list as input. It runs offline and wraps the existing files. Install the compiler on the build machine only. [Inno Setup downloads](https://jrsoftware.org/inno-setup/downloads)

From the source root, run the following with a new output directory. Supply the location of the pinned compiler if it was installed elsewhere.

```powershell
$compiler = Join-Path $env:ProgramFiles 'Inno Setup 7\ISCC.exe'
python packaging/build-installers.py build/packages/v1-final build/installers/v1-final --iscc $compiler
Get-FileHash build/installers/v1-final/*-setup.exe -Algorithm SHA256
Get-Content build/installers/v1-final/SHA256SUMS.txt
```

Verify the input SHA-256 values against the independently approved payload hashes before invoking the wrapper. For each edition it checks the archive hash before and after compilation, checks the member list and embedded inventory, and invokes the shared Inno script. The output directory receives the three setup executables and their checksum file once all editions succeed. The build preserves the application payload and adds the edition's agreement, an installation guide and the compiler's original license.

For release qualification, compare each installed member with its ZIP, read the full license page, exercise decline, cancel, silent and saved-settings paths, and check per-user registration, shortcuts, local inference and uninstall with isolated app data. Review the recipient terms and the publication conditions. [Distribution guide](DISTRIBUTION.md)
