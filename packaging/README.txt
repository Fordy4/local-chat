Local Chat 1.0.0 for Windows x64

Choose your download

All three editions require Windows 11 x64, Direct3D 11 graphics, and a CPU
with AVX2, FMA, F16C and BMI2. Choose CPU for CPU inference. CUDA and Vulkan
also include CPU inference. Each GPU edition needs its graphics runtime
available at launch, even when you select zero GPU offload layers.

CUDA needs an NVIDIA driver supporting CUDA 13.2 and a compatible GPU.
The build contains native images for SM 75, 80, 86, 89, 90 and 120a.
Vulkan needs a driver with a Vulkan 1.2 or newer loader, a compute queue
and 16-bit storage buffer access (VK_KHR_16bit_storage). Both GPU editions
were exercised on a GeForce RTX 3080 with drivers 596.36 and 621.47. Other GPUs,
including AMD and Intel Vulkan devices, await physical testing.

Start a chat

1. Extract the entire ZIP into its own folder. Keep its DLLs beside
   local-chat.exe. Double-click local-chat.exe. The executable is unsigned.
   Windows may show a reputation warning. Verify the ZIP against the
   release checksum and follow your organization's security policy.
2. In the model selector, browse to a compatible text GGUF on local disk.
   Selecting it registers the existing file and begins loading. Wait for
   Ready, type a message and press Enter. Shift+Enter adds a new line.
3. Open Settings to change context size, response length, thinking,
   sampling or GPU offload. The starting context is 8192 tokens and the
   response budget is 4096 tokens including reasoning. Thinking starts
   disabled where the native template supports that request. Settings
   apply across chats and models. Some changes require a model reload.

Available RAM and VRAM must cover the weights, context and working buffers.
Model size, quantization and context affect memory use. Reduce the context
or GPU layers if memory is insufficient. The app reports unsupported model
architectures, templates and settings. A compatible GPU driver is enough
for the graphics backend. The CUDA Toolkit and Vulkan SDK are build tools.

Your data

Each launch opens an empty chat. Use the sidebar to reopen a saved chat.
The app remembers the selected model. Loading it at startup is optional in
Settings. Idle unloading defaults to five minutes. Select Unload in the
model menu to release weights sooner.

All editions share %LOCALAPPDATA%\LocalChat\chat.sqlite3 by default. Close
one edition before opening another with the same data directory. Chat data,
model paths and settings are unencrypted. The persistent SQLite journal
can retain earlier content. Protect access to the whole data directory.

For a separate portable data folder, open PowerShell in the extracted
folder and run these two lines. Use a writable folder on a fixed local disk.

    $env:LOCALCHAT_DATA_DIR = Join-Path $PWD.Path 'LocalChatData'
    .\local-chat.exe

Launch with the same absolute directory each time to reopen those chats.
The app runs inference locally and uses local files. It has no account,
model download, telemetry or update service. Model-generated links, tool
calls and commands are displayed as text. Supply a compatible single-file
text GGUF from a trusted source. Local Chat is not a hardened sandbox for
malicious model files.

The first-party code is licensed under the MIT License in LICENSE.txt.
See RUNTIME-TERMS.txt for the binary component terms, THIRD-PARTY.txt
for attributions and INVENTORY.csv for the components in this edition.
