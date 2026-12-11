# Local Chat

Local Chat is a Windows 11 desktop app for chatting with a language model on your own computer. Bring a compatible GGUF file and you can use the app entirely offline. It needs no account, inference server or model download service.

The native C++20 application uses Win32, DirectX 11 and Dear ImGui for the interface, llama.cpp for inference and SQLite for chat history. It uses the model’s own chat template and native sampling behavior, without adding hidden system instructions or behavioral filters.

## Choose an edition

All three editions require Windows 11 x64, Direct3D 11 graphics and a CPU with AVX2, FMA, F16C and BMI2. Allow enough RAM for the model, context and working buffers. GPU offload also consumes VRAM.

| Edition | Choose it when |
| --- | --- |
| CPU | You want inference on the processor, including on systems without a compatible GPU compute driver. |
| CUDA | You have an NVIDIA GPU and a driver supporting CUDA 13.2. The build includes native targets SM 75, 80, 86, 89, 90 and 120a. |
| Vulkan | Your driver supplies a Vulkan 1.2 or newer loader, a compute queue and 16-bit storage buffer access. |

Both GPU editions include CPU inference and require their driver runtime even with zero layers offloaded. GPU testing covered a GeForce RTX 3080. AMD and Intel Vulkan hardware remains unverified.

## Start a chat

1. Download the CPU, CUDA or Vulkan offline installer and the release checksum file. For example, run `Get-FileHash .\local-chat-v1.0.0-windows-x64-cpu-setup.exe` in PowerShell and compare its SHA-256 with the matching entry in `SHA256SUMS.txt`.
2. Run Setup, review the edition's runtime agreement and select **I accept the agreement** to proceed. Installation is per user and defaults to `%LOCALAPPDATA%\Programs\Local Chat`. Choose an empty local folder and launch Local Chat from the Start menu or the optional desktop shortcut. The installer is unsigned and Windows may show a reputation warning.
3. Open the model selector and choose a **single-file text GGUF** on a fixed local disk. Local Chat registers the file in place. When the model shows **Ready**, type a message and press **Enter**. **Shift+Enter** inserts a new line.

Replies stream into the conversation. You can stop generation, regenerate the latest reply, expand available reasoning, select text and copy code blocks. Use the sidebar to resume, rename, pin or delete chats. Settings include context size, output length, sampling, supported thinking modes and GPU layers.

To change editions or reinstall, close Local Chat and uninstall the current edition through **Settings > Apps > Installed apps**. Then run the new installer. Your chats, settings, registered models and model files are preserved.

## Models and privacy

Obtain models from trusted sources and check their published hashes when available. Local Chat is not a hardened sandbox for malicious model files. Compatibility depends on the model architecture, tokenizer, template and available memory. Split GGUFs and multimodal inputs are unsupported. If a model runs out of memory, try a smaller context or model. Generated links, tool calls and commands remain inert.

Each launch opens an empty conversation. Saved chats and drafts are available in the sidebar. All editions share the **unencrypted** database at `%LOCALAPPDATA%\LocalChat\chat.sqlite3`. The directory also contains a SQLite journal that can retain earlier content. Anyone with access to these files may be able to read messages, model paths and settings. For a separate data location, set `LOCALCHAT_DATA_DIR` to a writable absolute directory on a fixed local disk before launching.

The app performs inference in its own process and has no network client, listening service, telemetry or automatic updates. Offline operation is an application property. Windows and installed drivers operate under their own system settings.

## Source and licenses

To build any edition, follow the pinned source and toolchain instructions in [BUILD.md](BUILD.md).

Copyright (c) 2026 Fordy4. First-party source is available under the [MIT License](LICENSE). Incorporated libraries and the Microsoft and NVIDIA binary components retain their own terms. See the [third-party notices](packaging/THIRD-PARTY.txt) and [binary distribution terms](packaging/RUNTIME-TERMS.txt).
