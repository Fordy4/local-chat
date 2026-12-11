"""Wrap verified Local Chat v1.0.0 packages using Inno Setup 7.1.1."""
import argparse
import csv
import hashlib
import re
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parent
EDITIONS = ("cpu", "cuda", "vulkan")
COMMON = {"local-chat.exe", "Apache-LLVM.txt", "LICENSE.txt", "README.txt",
          "INVENTORY.csv", "RUNTIME-TERMS.txt", "THIRD-PARTY.txt"}
CRT = {"msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"}
CUDA = {"cublas64_13.dll", "cublasLt64_13.dll", "NVIDIA-LICENSE.txt"}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify(path, expected):
    if digest(path) != expected:
        raise ValueError(f"SHA-256 mismatch for {path.name}")


def payload_hashes(payload):
    with (payload / "INVENTORY.csv").open(encoding="utf-8", newline="") as file:
        rows = list(csv.DictReader(file))
    names = {p.name for p in payload.iterdir()} - {"INVENTORY.csv"}
    if len(rows) != len(names) or {row["Filename"] for row in rows} != names:
        raise ValueError("Inventory and archive membership differ")
    for row in rows:
        path = payload / row["Filename"]
        verify(path, row["SHA256"])
        if path.stat().st_size != int(row["Bytes"]):
            raise ValueError(f"Size mismatch for {path.name}")


def prepare_terms(edition, payload, extras, compiler):
    terms = (payload / "RUNTIME-TERMS.txt").read_text(encoding="utf-8")
    if edition != "cuda":
        ms, heading, remainder = terms.partition("NVIDIA components (CUDA edition only)")
        _, footer, end = remainder.partition("The vendor agreements govern")
        if not heading or not footer:
            raise ValueError("Unexpected runtime terms format")
        terms = ms + footer + end
    terms = (f"Local Chat 1.0.0 | {edition.upper()} edition\n\n"
             "By selecting I accept the agreement, you agree to the following "
             "terms for the included proprietary runtime components, including "
             "the applicable onward-distribution obligations if you redistribute "
             "them. The first-party software remains licensed under MIT.\n\n" + terms)
    terms += ("\nMicrosoft Visual Studio Community 2022 agreement\n"
              "The incorporated protections for the Microsoft runtime apply. "
              "The full vendor text follows for reference.\n\n"
              + (SOURCE / "Microsoft-Community-2022.txt").read_text(encoding="utf-8"))
    if edition == "cuda":
        terms += "\nNVIDIA CUDA 13.2.2 agreement and notices\n\n"
        terms += (payload / "NVIDIA-LICENSE.txt").read_text(encoding="utf-8")
    # These notices keep the original grants separate from runtime assent.
    terms += "\nFirst-party MIT license (separate grant)\n\n"
    terms += (payload / "LICENSE.txt").read_text(encoding="utf-8")
    terms += "\nSetup framework notice (Inno Setup 7.1.1)\n\n"
    terms += compiler.with_name("license.txt").read_text(encoding="utf-8-sig")
    (extras / "Recipient-Agreement.txt").write_text(terms, encoding="utf-8-sig", newline="\r\n")
    shutil.copyfile(compiler.with_name("license.txt"), extras / "Inno-Setup-License.txt")
    shutil.copyfile(SOURCE / "INSTALLATION.txt", extras / "INSTALLATION.txt")


def build(edition, archive, expected, compiler, output, work):
    verify(archive, expected)
    payload = work / edition / "payload"
    extras = work / edition / "extras"
    payload.mkdir(parents=True)
    extras.mkdir()
    names = COMMON | (CUDA if edition == "cuda" else CRT)
    with zipfile.ZipFile(archive) as z:
        if sorted(z.namelist()) != sorted(names):
            raise ValueError(f"Unexpected members in {archive.name}")
        z.extractall(payload)
    payload_hashes(payload)
    prepare_terms(edition, payload, extras, compiler)
    subprocess.run([compiler, "--quiet-progress", "--no-ide-signtools",
                    f"--output-dir={output}", f"--define=Edition={edition}",
                    f"--define=Payload={payload}", f"--define=Extras={extras}",
                    SOURCE / "local-chat.iss"], check=True)
    payload_hashes(payload)
    verify(archive, expected)
    return output / f"{archive.stem}-setup.exe"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archives", type=Path, help="Qualified ZIPs and SHA256SUMS.txt")
    parser.add_argument("output", type=Path, help="New directory for four release files")
    parser.add_argument("--iscc", type=Path, required=True, help="Inno Setup 7.1.1 ISCC.exe")
    args = parser.parse_args()
    compiler = args.iscc.resolve(strict=True)
    version = subprocess.check_output([compiler, "--version"], text=True).strip()
    if version != "7.1.1":
        raise ValueError(f"Expected Inno Setup 7.1.1, found {version}")
    sums = {}
    for line in (args.archives / "SHA256SUMS.txt").read_text(encoding="ascii").splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  (local-chat-v1\.0\.0-windows-x64-(cpu|cuda|vulkan)\.zip)", line)
        if not match or match[3] in sums:
            raise ValueError("Invalid archive checksum list")
        sums[match[3]] = (args.archives / match[2], match[1])
    if set(sums) != set(EDITIONS):
        raise ValueError("Missing edition checksum")
    output = args.output.resolve()
    if output.exists():
        raise FileExistsError(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".local-chat-setup-") as stage:
        work = Path(stage)
        release = work / "release"
        release.mkdir()
        lines = []
        for edition in EDITIONS:
            setup = build(edition, *sums[edition], compiler, release, work)
            lines.append(f"{digest(setup)}  {setup.name}\n")
        (release / "SHA256SUMS.txt").write_text("".join(lines), encoding="ascii", newline="\n")
        release.rename(output)


if __name__ == "__main__":
    main()
