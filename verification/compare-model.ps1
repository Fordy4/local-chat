# Compare the native probes' JSON lines from identical prompts, placements and cache settings.
param(
    [string]$Results = "build/verification",
    [ValidateSet('cpu','no-repack')]
    [string]$ReferenceName = 'cpu',
    [ValidateSet('cpu','vulkan16','vulkan','cuda16','cuda')]
    [string[]]$Variants = @('cpu','vulkan16','vulkan','cuda16','cuda')
)
$ErrorActionPreference = 'Stop'

function Read-Suite($name) {
    $rows = @(Get-Content -LiteralPath (Join-Path $Results "model-$name.jsonl") | ForEach-Object { ConvertFrom-Json $_ })
    if ($rows[-1].stage -ne 'reloaded-and-released') { throw "$name incomplete" }
    if ($rows[0].ggml_commit -ne '5bc3f57a4c96b5dc1e3537404643a969db190c2e') { throw "$name revision mismatch" }
    $byCase = @{}
    foreach ($row in $rows) {
        if ($row.case -and $row.case -ne 'stop') { $byCase[$row.case] = $row }
    }
    if ($byCase['arithmetic'].answer.Trim() -ne '4' -or !$byCase['off-q8'].rejected) { throw "$name failed a control" }
    return $byCase
}

$reference = Read-Suite $ReferenceName
$outside = @()
foreach ($name in $Variants) {
    $suite = Read-Suite $name
    foreach ($case in 'auto-f16','warm-f16','on-f16','off-f16','on-q8','on-q4') {
        $row = $suite[$case]
        $baseline = $reference[$case]
        if ($row.logits.Count -ne 512 -or $baseline.logits.Count -ne 512 -or $row.processed -ne 30 -or
            $row.answer -notmatch '^\s*1\s*,\s*2\s*,\s*3\s*,\s*4(?:\s*,|\s*$)') { throw "$name $case prompt/output mismatch" }
        $squared = $dot = $normA = $normB = 0.0
        for ($i = 0; $i -lt 512; ++$i) {
            $a = [double]$baseline.logits[$i]
            $b = [double]$row.logits[$i]
            $squared += ($a - $b) * ($a - $b)
            $dot += $a * $b
            $normA += $a * $a
            $normB += $b * $b
        }
        $rms = [Math]::Sqrt($squared / 512)
        $cosine = $dot / [Math]::Sqrt($normA * $normB)
        $quant = $case -in 'on-q8','on-q4'
        $maxRms = if ($quant) { 0.30 } else { 0.15 }
        $minCosine = if ($quant) { 0.995 } else { 0.999 }
        $shared = 0.0
        foreach ($candidate in $row.leading) {
            $match = $baseline.leading | Where-Object id -eq $candidate.id
            if ($match) { $shared += [Math]::Min($candidate.probability, $match.probability) }
        }
        $variationBound = 1.0 - $shared
        '{0,-9} {1,-9} RMS {2:F5}  cosine {3:F7}  TV <= {4:F7}  prompt {5:F1} t/s  generation {6:F1} t/s' -f
            $name,$case,$rms,$cosine,$variationBound,$row.prompt_tps,$row.generation_tps
        if (!($rms -le $maxRms -and $cosine -ge $minCosine)) { $outside += "$name/$case" }
        if (!($variationBound -le 0.05)) { $outside += "$name/$case probability" }
    }
}
if ($outside.Count) { throw "Outside numerical tolerance: $($outside -join ', ')" }

