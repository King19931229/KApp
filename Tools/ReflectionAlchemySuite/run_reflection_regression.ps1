param(
    [switch]$Build,
    [switch]$Skip4K,
    [switch]$SkipValidation,
    [double]$Max4kReflMs = 2.50
)

$ErrorActionPreference = "Stop"
$SuiteDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = "D:\KApp"
$ReportDir = Join-Path $SuiteDir "reports\latest"
$ExePath = Join-Path $SuiteDir "bin\reflection_regression_suite.exe"
$MsBuild = "d:\Program Files (x86)\Microsoft Visual Studio\2019\Professional\MSBuild\Current\Bin\MSBuild.exe"

New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null

if ($Build -or -not (Test-Path $ExePath)) {
    Write-Host "=== [BUILD] Compiling KRender -> KEngine -> reflection_regression_suite ===" -ForegroundColor Cyan
    & $MsBuild "$RepoRoot\KRender\KRender.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "KRender build failed" }
    & $MsBuild "$RepoRoot\KEngine\KEngine.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "KEngine build failed" }
    & $MsBuild "$SuiteDir\reflection_regression_suite.vcxproj" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "reflection_regression_suite build failed" }
}

$env:PATH = "$RepoRoot\Product\Binaries\x64\Release;" + $env:PATH
$overallPass = $true

Write-Host "`n=== [STEP 1/3] Running Reflection Quality & Anti-Ghost Gates (1080p, TAA=OFF) ===" -ForegroundColor Cyan
$env:KAPP_FRAME_PROFILE = ""
$env:KAPP_VULKAN_VALIDATION = ""
& $ExePath --out $ReportDir
if ($LASTEXITCODE -ne 0) { $overallPass = $false }

if (-not $Skip4K) {
    Write-Host "`n=== [STEP 2/3] Running Gate 7: True 4K (3840x2160) Hardware GPU Reflection Perf <= ${Max4kReflMs} ms ===" -ForegroundColor Cyan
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
# 72 frames Hybrid Stat (take 30..70), 48 frames Hybrid Sprint (76..118), 48 frames Pure RTR (128..166)
def slice_frames(a, b):
    return [fr for fr in frames if a <= fr < b]
hyb_stat = slice_frames(30, 70)
hyb_spr  = slice_frames(76, 118)
rtr_stat = slice_frames(128, 166)
def get_stats(flist, key="HybridReflection"):
    vals = [by_frame[fr][key] for fr in flist if key in by_frame[fr]]
    return (statistics.mean(vals), statistics.median(vals)) if vals else (0.0, 0.0)
hs_m, hs_med = get_stats(hyb_stat)
hr_m, hr_med = get_stats(hyb_spr)
rt_m, rt_med = get_stats(rtr_stat)
ok = (hs_m <= limit_ms) and (hr_m <= limit_ms)
print(f"  [{'PASS' if ok else 'FAIL'}] Gate 7: True 4K GPU Reflection | HybridStat={hs_m:.3f}ms(med {hs_med:.3f}) | HybridSprint={hr_m:.3f}ms(med {hr_med:.3f}) | PureRTR={rt_m:.3f}ms(med {rt_med:.3f}) [limit <= {limit_ms:.2f}ms]")
subpasses = [
    "Reflection_RayGen", "Reflection_SSRTrace", "Reflection_RTCompactArgs",
    "Reflection_RTTraceIndirect", "Reflection_RTShadeIndirect",
    "Reflection_RayReuse", "Reflection_Temporal", "Reflection_BlitOutlier", "Reflection_Atrous5x5"
]
for k in subpasses:
    a = get_stats(hyb_stat, k)[0]
    b = get_stats(hyb_spr, k)[0]
    c = get_stats(rtr_stat, k)[0]
    if a > 0 or b > 0 or c > 0:
        print(f"         {k:28s}: HybStat={a:.3f}ms  HybSprint={b:.3f}ms  PureRTR={c:.3f}ms")
sys.exit(0 if ok else 1)
'@ | python - $profileCsv $Max4kReflMs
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
    Write-Host "  ALL REFLECTION ALCHEMY REGRESSION GATES PASSED!" -ForegroundColor Green
    exit 0
} else {
    Write-Host "  ONE OR MORE REFLECTION GATES FAILED! Inspect $ReportDir" -ForegroundColor Red
    exit 1
}
