# Distributing Local Chat v1.0.0

## Source

Fordy4 licenses the first-party source under MIT. Preserve the copyright notice and grant. Keep the source repository free of model weights, development SDKs, redistributable DLLs and Windows fonts. The build guide obtains dependencies from their upstream sources. Original dependency notices, including those in adapted source, retain their own terms. [First-party license](LICENSE) · [Build guide](BUILD.md)

## Binary packages

| Edition | Proprietary components supplied with the application |
| --- | --- |
| CPU and Vulkan | Unmodified x64 Release copies of `msvcp140.dll`, `vcruntime140.dll` and `vcruntime140_1.dll` from the licensed VC143 Redist directory. |
| CUDA | Microsoft runtime linked into the executable, CUDA runtime code and the unmodified `cublas64_13.dll` and `cublasLt64_13.dll` from CUDA 13.2.2. |

**Microsoft.** Community 2022 section 4 permits distribution of specified object code with an application that adds significant primary functionality. It requires distributors and external end users to agree to terms that protect the Distributable Code at least as much as the Visual Studio agreement. Apply this to all three editions. The Distributable List identifies eligible runtime files and excludes debug redistributables. Preserve Microsoft’s notices, observe section 4’s exclusions on prerelease components, trademark use and excluded licenses, and use the applicable licensed development environment. End users do not need Visual Studio. [Community 2022 agreement](https://visualstudio.microsoft.com/license-terms/vs2022-ga-community/) · [Distributable List, Visual C++ Runtime Files](https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution#visual-c-runtime-files)

**NVIDIA.** Attachment A identifies the Windows runtime and cuBLAS libraries, including versioned library names. Section 1.1.2 requires material additional application functionality and access to the distributed components only by that application. Downstream terms must preserve the applicable grants, restrictions and NVIDIA’s intellectual-property protections. Distributors must protect users’ privacy, security and legal rights, notify NVIDIA in writing of known or suspected noncompliant distribution or use, and enforce the applicable terms. Preserve notices, including the specified attribution if distributing modified or derived NVIDIA sample source. Section 1.2 also limits reverse engineering, standalone redistribution and relicensing. Keep the original installed agreement with its third-party notices in the CUDA installer payload. [CUDA Toolkit 13.2.2 agreement](https://docs.nvidia.com/cuda/archive/13.2.2/eula/index.html)

Each package includes first-party and third-party notices, runtime terms and an inventory. The packager appends the original llama.cpp, nlohmann JSON and ImGui licenses and edition-specific notices. The Apache 2.0 text and LLVM exception accompany the MSVC STL header attribution in all editions and the CCCL attribution in CUDA. The graphics driver and Windows fonts come from the user’s system. [Package notice template](packaging/THIRD-PARTY.txt) · [Binary component terms](packaging/RUNTIME-TERMS.txt)

## Recipient agreement and installer framework

The offline wizard displays the complete edition-specific recipient agreement before installation. It starts with acceptance cleared. All editions incorporate the applicable Microsoft runtime protections and show the full Community 2022 agreement as reference. CUDA also displays the complete original toolkit license and notices, including the application-only restriction. The same agreement remains available as `Recipient-Agreement.txt` after installation. The wizard also displays the first-party MIT grant and Inno Setup license as separate notices. The application's open-source components retain their own grants. [Recipient terms](packaging/RUNTIME-TERMS.txt) · [Microsoft reference text](packaging/Microsoft-Community-2022.txt)

Setup requires an interactive affirmative choice on each run. Silent setup aborts. A saved settings file can select installation preferences, but cannot supply assent. The wizard collects no personal identifier and sends no acceptance record. A recipient who distributes the program must satisfy the onward-agreement and other vendor obligations.

The unmodified Inno Setup 7.1.1 framework retains its embedded copyright notices and addresses. The installer includes the framework license, and the installation guide credits Jordan Russell and Martijn Laan. The license permits commercial use and binary redistribution subject to its notice and origin requirements. The authors request a purchase for qualifying commercial use. Their FAQ describes the threshold and states that purchase is voluntary. [Inno Setup license](https://jrsoftware.org/files/is/license.txt) · [Commercial-use FAQ](https://jrsoftware.org/inno-setup/purchase)

Setup is made using RemObjects Pascal Script by Carlo Kok and RemObjects Software, LLC. The installed guide credits the scripting engine and identifies its source. It also identifies the LZMA and zlib decompression components. [Pascal Script source](https://github.com/remobjects/pascalscript) · [Pascal Script license](https://github.com/jrsoftware/issrc/blob/is-7_1_1/Components/UniPs/LICENSE.md) · [Inno Setup 7.1.1 component inventory](https://github.com/jrsoftware/issrc/blob/is-7_1_1/SBOM.spdx.json)

Inno's two-phase uninstaller removes the program, shortcuts and uninstall entry. Its temporary executable and a completion marker can remain in the user's temporary directory. A subsequent Inno uninstall checks for completed temporary uninstall directories. [Inno Setup 7.1.1 uninstall implementation](https://github.com/jrsoftware/issrc/blob/is-7_1_1/Projects/Src/Setup.Uninstall.pas)

## Release assets

The intended v1.0.0 binary assets are the three `local-chat-v1.0.0-windows-x64-{cpu,cuda,vulkan}-setup.exe` files and `SHA256SUMS.txt`. Keep the intermediate ZIPs out of public releases. Identify each edition, link the versioned recipient and vendor terms in the release description, and publish the verified checksums.

The wizard makes assent a condition of installation. Anyone with a public asset URL can receive, copy or inspect the installer before running it. Third-party extraction and simulated UI input are outside the wizard's enforcement. Before publication, the publisher must determine whether the terms and timing of assent meet Microsoft's agreement requirement for distributors and external end users, and NVIDIA's conditions for CUDA. If acceptance must precede delivery of the installer, use delivery gated on prior agreement. The technical checks do not settle that legal question.
