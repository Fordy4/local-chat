"""Package the Local Chat v1.0.0 Release targets (Python 3.12)."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import zipfile


DOCS = Path(__file__).resolve().parent
ROOT = DOCS.parent
DEPS = ROOT / "build/deps"
VERSION = "1.0.0"
CRT = {
    "msvcp140.dll": "0f885b509a685d2bbfa652fed26b5fb31d88fbdab0a978c641d1c7b8aa460aa9",
    "vcruntime140.dll": "d5e4d9a3e835fa679450145d6a7d94e36573a509317111904d9b3712c30d9066",
    "vcruntime140_1.dll": "1f2d41c4aa5db0bc33ebf7b66d72943a817d7ce6cbe880502a9403823633093f",
}
BLAS = {
    "cublas64_13.dll": "91200c2ff57b8477e94254a4501030d75e1bb35a2de3a476e7ab66df897cb046",
    "cublasLt64_13.dll": "8f54d7b3e5173bf2659f45bad6ae789ffef8218ab6254f10c0cc0cc5e3ec874c",
}
MS_TERMS = "Microsoft Visual Studio 2022 Distributable Code terms"
NV_TERMS = "NVIDIA CUDA Toolkit EULA section 1.1.2 and Attachment A"
WINDOWS = {"ole32.dll", "shell32.dll", "d3d11.dll", "d3dcompiler_47.dll",
           "dwmapi.dll", "kernel32.dll", "user32.dll", "imm32.dll", "advapi32.dll"}


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def copy_checked(source, destination, expected):
    if digest(source) != expected:
        raise ValueError(f"Unexpected input: {source.name}")
    shutil.copyfile(source, destination)


def cache_value(tree, key):
    match = re.search(rf"^{key}:[^=]+=(.*)$", (tree / "CMakeCache.txt").read_text(), re.M)
    if not match:
        raise ValueError(f"Missing CMake setting {key}")
    return match[1]


def inspect_image(dumpbin, image, variant, local):
    def dump(option):
        return subprocess.check_output([dumpbin, "/nologo", option, image], text=True)

    headers = dump("/headers")
    if "8664 machine (x64)" not in headers:
        raise ValueError(f"Wrong architecture: {image.name}")
    # /DEPENDENTS lists both directories, with a separate delay-load heading.
    direct, _, delayed = dump("/dependents").partition("delay load dependencies")
    def names(section):
        return sorted(set(re.findall(r"^    ([\w.-]+\.dll)\s*$", section.lower(), re.M)))
    direct, delayed = names(direct), names(delayed)
    for dll in direct + delayed:
        if dll in local or dll in WINDOWS or dll.startswith("api-ms-win-crt-"):
            continue
        if variant == "vulkan" and dll == "vulkan-1.dll":
            continue
        raise ValueError(f"Unclassified {image.name} dependency: {dll}")
    return {"machine": "x64", "direct": direct, "delay": delayed}


def make_package(variant, out, previous_run=None):
    tree = ROOT / ("build-" + variant)
    vs = Path(cache_value(tree, "CMAKE_GENERATOR_INSTANCE"))
    dumpbin = vs / "VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/dumpbin.exe"
    cuda = Path(os.environ["CUDA_PATH"]) if variant == "cuda" else None
    stage = out / "stage" / variant
    stage.mkdir(parents=True)
    files = {}

    def entry(name, component, version, origin, purpose, terms):
        files[name] = (component, version, origin, purpose, terms)
        return stage / name

    exe = entry("local-chat.exe", "Local Chat", VERSION, "Local Chat production Release x64",
                f"{variant} text chat with built-in CPU", "MIT for first-party code; see THIRD-PARTY.txt")
    qualified = previous_run / "extracted" / variant if previous_run else None
    if qualified:
        manifest = json.loads((previous_run / "manifest.json").read_text(encoding="utf-8"))
        copy_checked(qualified / exe.name, exe, manifest[variant]["files"][exe.name]["sha256"])
    else:
        shutil.copyfile(tree / "Release/local-chat.exe", exe)
    if variant == "cuda":
        if json.loads((cuda / "version.json").read_text())["libcublas"]["version"] != "13.4.1.3":
            raise ValueError("Unexpected cuBLAS version")
        for name, sha in BLAS.items():
            dest = entry(name, "NVIDIA cuBLAS", "13.4.1.3", "CUDA 13.2.2 bin/x64",
                         "CUDA matrix operations", NV_TERMS)
            copy_checked((qualified or cuda / "bin/x64") / name, dest, sha)
        license_file = entry("NVIDIA-LICENSE.txt", "NVIDIA SDK agreement and third-party notices",
                             "13.2.2", "Installed CUDA Toolkit LICENSE", "License text", NV_TERMS)
        copy_checked(cuda / "LICENSE", license_file, "088381bc2d891e719a2a9398645b00bb45f3b24231473a8283ac7e3e66b8a028")
    else:
        redist = vs / "VC/Redist/MSVC/14.44.35112/x64/Microsoft.VC143.CRT"
        for name, sha in CRT.items():
            dest = entry(name, "Microsoft VC143 CRT", "14.44.35211.0", "VS 2022 Redist/x64/Microsoft.VC143.CRT",
                         "C++ library" if name.startswith("msvcp") else "MSVC runtime support", MS_TERMS)
            copy_checked((qualified or redist) / name, dest, sha)

    dest = entry("Apache-LLVM.txt", "Apache 2.0 and LLVM exception", "2.0",
                 "Standard license texts", "MSVC STL and applicable CCCL header notices", "Apache-2.0 WITH LLVM-exception")
    shutil.copyfile(DOCS / dest.name, dest)
    terms = entry("RUNTIME-TERMS.txt", "Binary component terms", VERSION, "Local Chat",
                  "Recipient and redistribution terms", "Applicable Microsoft and NVIDIA terms")
    shutil.copyfile(DOCS / terms.name, terms)
    license_file = entry("LICENSE.txt", "Local Chat first-party license", VERSION, "Local Chat source LICENSE",
                         "License text and copyright attribution", "MIT")
    shutil.copyfile(ROOT / "LICENSE", license_file)
    readme = entry("README.txt", "Release instructions", VERSION, "Local Chat", "User guide", "MIT")
    shutil.copyfile(DOCS / readme.name, readme)
    notices = [(DOCS / "THIRD-PARTY.txt").read_text(encoding="utf-8")]
    if variant == "vulkan":
        notices.append("Vulkan-Headers / Vulkan-Hpp, copyright 2015-2026 The Khronos Group Inc. "
                       "The MIT option applies. SPIRV-Headers, copyright 2014-2024 The Khronos Group Inc., MIT. "
                       "Headers from LunarG SDK 1.4.357.0. The MIT permission and warranty terms follow.")
    if variant == "cuda":
        notices.append("NVIDIA CUDA 13.2.2, including hybrid runtime linkage and cuBLAS 13.4.1.3. "
                       "The accompanying NVIDIA components are supplied solely for use with Local Chat, "
                       "subject to the included NVIDIA license and third-party notices. "
                       "The bundled tooling uses CCCL 3.2.0. Header code from nv/target is "
                       "copyright (c) 2023 NVIDIA CORPORATION & AFFILIATES, Apache-2.0 WITH LLVM-exception. "
                       "See Apache-LLVM.txt.")
    for source in (DEPS / "llama.cpp/LICENSE", DEPS / "llama.cpp/licenses/LICENSE-jsonhpp", DEPS / "imgui/LICENSE.txt"):
        notices.append(source.read_text(encoding="utf-8"))
    dest = entry("THIRD-PARTY.txt", "Incorporated component notices", VERSION, "Pinned sources and SDK records",
                 "Attribution and license terms", "Individual component licenses")
    dest.write_text("\n\n".join(n.strip() for n in notices) + "\n", encoding="utf-8", newline="\n")

    local = {name.lower() for name in files if name.endswith(".dll")}
    imports = {name: inspect_image(dumpbin, stage / name, variant, local)
               for name in files if name.endswith((".exe", ".dll"))}
    expected = local | ({"vulkan-1.dll"} if variant == "vulkan" else set())
    if not expected.issubset(imports[exe.name]["direct"]):
        raise ValueError("Production backend or CRT imports changed")
    (out / f"{variant}-imports.json").write_text(json.dumps(imports, indent=2), encoding="utf-8")
    inventory = stage / "INVENTORY.csv"
    fields = ["Filename", "Component", "Version", "Origin", "Purpose", "License or redistribution basis", "Bytes", "SHA256"]
    with inventory.open("w", encoding="utf-8", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(fields)
        for name, info in sorted(files.items()):
            path = stage / name
            writer.writerow((name, *info, path.stat().st_size, digest(path)))
    names = sorted([*files, inventory.name])
    if names != sorted(p.name for p in stage.iterdir()):
        raise ValueError("Unexpected staged file")
    archive = out / f"local-chat-v{VERSION}-windows-x64-{variant}.zip"
    extracted = out / "extracted" / variant
    extracted.mkdir(parents=True)
    with zipfile.ZipFile(archive, "x") as z:
        for name in names:
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 0
            info.external_attr = 0x20
            with (stage / name).open("rb") as src, z.open(info, "w") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
    with zipfile.ZipFile(archive) as z:
        if z.namelist() != names:
            raise ValueError("Archive member mismatch")
        z.extractall(extracted)
    sizes = {}
    for name in names:
        path = extracted / name
        if digest(path) != digest(stage / name):
            raise ValueError(f"Extraction mismatch: {name}")
        sizes[name] = {"bytes": path.stat().st_size, "sha256": digest(path)}
    return archive, {"files": sizes, "compressed": archive.stat().st_size,
                     "extracted": sum(x["bytes"] for x in sizes.values()), "sha256": digest(archive)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", help="Fresh directory name under build/packages/")
    parser.add_argument("--from-run", help="Reuse the executable and DLLs from a qualified package run.")
    args = parser.parse_args()
    for name in (args.run, args.from_run):
        if name is not None and not re.fullmatch(r"[a-z0-9]+(?:-[a-z0-9]+)*", name):
            parser.error("Use a lowercase alphanumeric run name with optional hyphens.")
    runs = ROOT / "build/packages"
    previous_run = runs / args.from_run if args.from_run else None
    out = runs / args.run
    out.mkdir(parents=True, exist_ok=False)
    results, checksums = {}, []
    for variant in ("cpu", "cuda", "vulkan"):
        archive, results[variant] = make_package(variant, out, previous_run)
        checksums.append(f"{results[variant]['sha256']}  {archive.name}")
    (out / "SHA256SUMS.txt").write_text("\n".join(checksums) + "\n", encoding="ascii", newline="\n")
    (out / "manifest.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
