param(
    [switch]$Build,
    [switch]$Skip4K,
    [switch]$SkipValidation,
    [double]$Max4kSdfgiMs = 2.00
)

$ErrorActionPreference = "Stop"
$SuiteDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = "D:\KApp"
$ReportDir = Join-Path $SuiteDir "reports\latest"
$ExePath = Join-Path $SuiteDir "bin\gi_regression_suite.exe"
$MsBuild = "d:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\MSBuild\Current\Bin\MSBuild.exe"

New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null

if ($Build -or -not (Test-Path $ExePath)) {
    Write-Host "=== [BUILD] Compiling KRender -> KEngine -> gi_regression_suite ===" -ForegroundColor Cyan
    & $MsBuild "$RepoRoot\KRender\KRender.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "KRender build failed" }
    & $MsBuild "$RepoRoot\KEngine\KEngine.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "KEngine build failed" }
    & $MsBuild "$SuiteDir\gi_regression_suite.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "gi_regression_suite build failed" }
}

$env:PATH = "$RepoRoot\Product\Binaries\x64\Release;" + $env:PATH
$overallPass = $true

Write-Host "`n=== [STEP 1/3] Running Quality & Stability Gates (1080p: 6-Bay Lab + Sponza) ===" -ForegroundColor Cyan
$env:KAPP_FRAME_PROFILE = ""
$env:KAPP_VULKAN_VALIDATION = ""
& $ExePath --out $ReportDir
if ($LASTEXITCODE -ne 0) { $overallPass = $false }

if (-not $Skip4K) {
    Write-Host "`n=== [STEP 2/3] Running Gate 7: True 4K (3840x2160) Hardware GPU Perf <= ${Max4kSdfgiMs} ms ===" -ForegroundColor Cyan
    $profileCsv = Join-Path $ReportDir "profile_4k.csv"
    if (Test-Path $profileCsv) { Remove-Item $profileCsv -Force }
    $env:KAPP_FRAME_PROFILE = $profileCsv
    $env:KAPP_VULKAN_VALIDATION = ""
    & $ExePath --perf4k --out $ReportDir
    if ($LASTEXITCODE -ne 0) { $overallPass = $false }
    $env:KAPP_FRAME_PROFILE = ""

    $pyResult = @'
import csv, collections, statistics, sys
csv_path = sys.argv[1]
limit_ms = float(sys.argv[2])
by_frame = collections.defaultdict(dict)
with open(csv_path) as f:
    for r in csv.DictReader(f):
        if r["domain"] == "GPU":
            by_frame[int(r["frame"])][r["pass"]] = float(r["ms"])
frames = sorted(by_frame.keys())
stat_f = frames[24:64] if len(frames) >= 64 else frames[-40:]
sprint_f = frames[-40:]
def stats(flist):
    vals = [by_frame[fr]["SDFGI"] for fr in flist if "SDFGI" in by_frame[fr]]
    return statistics.mean(vals), statistics.median(vals)
s_mean, s_med = stats(stat_f)
r_mean, r_med = stats(sprint_f)
ok = (s_mean <= limit_ms) and (r_mean <= limit_ms)
print(f"  [{'PASS' if ok else 'FAIL'}] Gate 7: True 4K Hardware GPU SDFGI | Stat={s_mean:.3f}ms (med {s_med:.3f}ms) | Sprint={r_mean:.3f}ms (med {r_med:.3f}ms) [limit <= {limit_ms:.2f}ms]")
for k in ["SDFGI_InjectResolve", "SDFGI_RadianceMip", "SDFGI_Trace", "SDFGI_ReSTIR_Temporal", "SDFGI_ReSTIR_Spatial", "SDFGI_Temporal", "SDFGI_Atrous", "SDFGI_Upsample", "GlobalSDF_Flood"]:
    sv = [by_frame[fr][k] for fr in stat_f if k in by_frame[fr]]
    rv = [by_frame[fr][k] for fr in sprint_f if k in by_frame[fr]]
    if sv and rv:
        print(f"         {k:22s}: Stat={statistics.mean(sv):.3f}ms  Sprint={statistics.mean(rv):.3f}ms")
sys.exit(0 if ok else 1)
'@ | python - $profileCsv $Max4kSdfgiMs
    $pyResult | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { $overallPass = $false }
}

if (-not $SkipValidation) {
    Write-Host "`n=== [STEP 3/3] Running Gate 8: Vulkan Validation Layer Check (0 Errors) ===" -ForegroundColor Cyan
    $valLog = Join-Path $ReportDir "vulkan_validation.log"
    $env:KAPP_VULKAN_VALIDATION = "1"
    $env:KAPP_FRAME_PROFILE = ""
    & $ExePath --validate --out $ReportDir *> $valLog
    $valExit = $LASTEXITCODE
    $env:KAPP_VULKAN_VALIDATION = ""
    $valErrs = Select-String -Path $valLog -Pattern "Validation Error|VUID-" -AllMatches
    $errCount = if ($valErrs) { $valErrs.Count } else { 0 }
    if ($valExit -eq 0 -and $errCount -eq 0) {
        Write-Host "  [PASS] Gate 8: Vulkan Validation Layer        | 0 Validation Errors" -ForegroundColor Green
    } else {
        Write-Host "  [FAIL] Gate 8: Vulkan Validation Layer        | exit=$valExit, errors=$errCount (see $valLog)" -ForegroundColor Red
        $overallPass = $false
    }
}

Write-Host "`n================================================================================" -ForegroundColor Cyan
if ($overallPass) {
    Write-Host "  ALL GI ALCHEMY REGRESSION GATES PASSED!" -ForegroundColor Green
    exit 0
} else {
    Write-Host "  ONE OR MORE REGRESSION GATES FAILED! Inspect $ReportDir" -ForegroundColor Red
    exit 1
}
