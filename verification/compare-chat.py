"""Run the independent b13065 entry points and the production adapter as separate processes."""
from pathlib import Path
import subprocess
import sys
import json

output = Path("build/verification/native-chat")
output.mkdir(parents=True, exist_ok=True)
fixtures = Path("build/deps/llama.cpp/models/templates")
sources = [fixtures / (name + ".jinja") for name in (
    "Qwen3.5-4B", "Qwen-Qwen3-0.6B", "google-gemma-2-2b-it",
    "meta-llama-Llama-3.1-8B-Instruct", "openai-gpt-oss-120b", "inclusionai-ling-3.0-flash")]
for name, source in {
    "fixed": "{% for m in messages %}{{ m.content }}{% endfor %}|A",
    "macro": "{% macro label(m) %}{{ m['role'] | upper }}{% endmacro %}"
             "{% for m in messages %}{{ label(m) }}:{{ m.content | trim }}{% endfor %}"
             "{% if tools %}TOOLS{% endif %}{% if add_generation_prompt %}|A{% endif %}",
    "expressions": "{%- set ns = namespace(count=0) -%}{% for m in messages %}"
                   "{% set ns.count = ns.count + 3 * 2 %}{{ m.content }}{% endfor %}"
                   "{{ [ns.count, 2] | join('-') }}{% if add_generation_prompt is defined %} A {% endif %}",
    # Arithmetic and namespace lookups from the pinned test-jinja suite.
    "native-tests": "{% set a=2 %}{% set b=3 %}{% set c=4 %}{{ (a+b)*c }}"
                    "{% set d = namespace() %}{% set d.a = 123 %}{{ d['a'] == 123 }}{{ messages[0].content }}",
    "typed": "{% for m in messages %}{{ m.role }}:{{ m.content[0].text }}{% endfor %}|A"
}.items():
    path = output / (name + ".jinja")
    path.write_text(source, encoding="utf-8")
    sources.append(path)

reference = Path(sys.argv[1])
subprocess.run([reference], timeout=60, check=True)
for path in sources:
    args = [str(path)]
    expected = subprocess.check_output([reference, *args], timeout=60)
    if len(expected.splitlines()) != 9:
        sys.exit("Incomplete reference: " + path.name)
    (output / (path.stem + ".reference.jsonl")).write_bytes(expected)
    if len(sys.argv) > 2:
        actual = subprocess.check_output([sys.argv[2], *args], timeout=60)
        if actual != expected:
            (output / (path.stem + ".candidate.jsonl")).write_bytes(actual)
            sys.exit("Prompt parts, generation prefix or stops differ: " + path.name)
    print(path.name, "9 cases", flush=True)
streams = [
    (sources[0], "thinking</think>\n\nHello"),
    (sources[4], "<|channel|>analysis<|message|>thinking<|end|><|start|>assistant<|channel|>final<|message|>Hello"),
    (sources[4], "<|channel|>analysis<|message|>first<|end|><|start|>assistant<|channel|>analysis<|message|>second<|end|><|start|>assistant<|channel|>final<|message|>Hello"),
    (sources[5], "thinking</think>Hello"),
    (output / "fixed.jinja", "literal <think> and </think>"),
]
for source, stream in streams:
    args = [str(source), stream]
    expected = subprocess.check_output([reference, *args], timeout=60)
    if len(sys.argv) > 2 and expected != subprocess.check_output([sys.argv[2], *args], timeout=60):
        sys.exit("Stream differed: " + source.name)
    reasoning, answer, next_prompt = json.loads(expected)
    print(source.name, "stream", repr(reasoning), repr(answer), "next prompt bytes", len(next_prompt.encode()))

for source in ("{{ messages[ }}", "{% include 'local' %}", "{% macro unclosed() %}"):
    path = output / "invalid.jinja"
    path.write_text(source, encoding="utf-8")
    for executable in sys.argv[1:]:
        result = subprocess.run([executable, str(path)], timeout=60, capture_output=True)
        if result.returncode != 1 or not result.stderr.strip():
            sys.exit("Expected a controlled template error from " + executable)
print("3 invalid or unsupported templates rejected")

# The original renderer is the byte oracle here. Its lost origin spans in
# these operations are the defect; session-check compares IDs with the vocab.
if len(sys.argv) > 2:
    transformations = {
        "spread": "{{ dict(**dict(**{s: s})) | tojson }}|{{ dict(**{('a' ~ s):1}).keys()[0] | capitalize }}",
        "date": "{{ strftime_now(s ~ '%%') }}|{{ strftime_now(s ~ '%Y-%#d') == (s ~ strftime_now('%Y-%#d')) }}",
        "representation": "{{ [s.upper, {}[s]] | string }}",
        "disabled-replace": "{{ ('a' ~ s).replace('a','b',0) | capitalize }}|{{ ('a' ~ s).replace('a','a') | capitalize }}",
    }
    for name, expression in transformations.items():
        source = output / (name + ".jinja")
        source.write_text("{% set s=messages[0].content %}" + expression, encoding="utf-8")
        def rows(executable):
            data = subprocess.check_output([executable, str(source)], timeout=60)
            return [("".join(text for text, mark in parts), prefix, stops)
                    for parts, prefix, stops in map(json.loads, data.splitlines())]
        native = rows(reference)
        if len(native) != 9 or rows(sys.argv[2]) != native:
            sys.exit("Native transformation bytes differed: " + name)
        print(name, "9 native byte, generation prefix and stop comparisons")
