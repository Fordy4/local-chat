"""Apply the reviewed unified hunks to the SHA-256-verified native Jinja inputs."""
from pathlib import Path
import re
import sys

source, output = map(Path, sys.argv[1:])
patch = Path(__file__).with_name("renderer.patch").read_text(encoding="utf-8").splitlines(keepends=True)
files = {
    "runtime.cpp": "native-runtime.cpp", "string.cpp": "native-string.cpp",
    "value.cpp": "native-value.cpp", "string.h": "local-chat-string.h",
    "value.h": "local-chat-value.h",
}

# Work entirely in memory. Require exact file names, offsets, context and
# hunk counts. Never fuzz a match or edit the dependency tree.
pos = 0
while pos < len(patch):
    original = patch[pos].removeprefix("--- ").rstrip("\n")
    target = files.pop(original)
    if patch[pos + 1] != f"+++ {target}\n":
        sys.exit(f"Unexpected renderer patch target for {original}")
    pos += 2
    lines = (source / original).read_text(encoding="utf-8").splitlines(keepends=True)
    consumed = 0
    result = []
    while pos < len(patch) and patch[pos].startswith("@@ "):
        header = re.fullmatch(r"@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@\n", patch[pos])
        if not header:
            sys.exit(f"Malformed renderer hunk in {original}")
        first, old_size, dest, new_size = (int(n or 1) for n in header.groups())
        start = first - 1
        if start < consumed or start > len(lines):
            sys.exit(f"Overlapping or invalid renderer hunk in {original}")
        result.extend(lines[consumed:start])
        if len(result) != dest - 1:
            sys.exit(f"Unexpected renderer destination offset in {original}")
        consumed = start
        pos += 1
        while pos < len(patch) and not patch[pos].startswith(("@@ ", "--- ")):
            op, body = patch[pos][0], patch[pos][1:]
            if op not in " +-":
                sys.exit(f"Malformed renderer edit in {original}")
            if op != "+":
                if consumed >= len(lines) or lines[consumed] != body:
                    sys.exit(f"Unexpected pinned renderer context in {original} at {consumed + 1}")
                consumed += 1
            if op != "-":
                result.append(body)
            pos += 1
        if consumed != start + old_size or len(result) != dest - 1 + new_size:
            sys.exit(f"Unexpected renderer hunk length in {original}")
    result.extend(lines[consumed:])
    data = "".join(result).encode("utf-8")
    path = output / target
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)
if files:
    sys.exit(f"Missing renderer adaptations for {list(files)}")
