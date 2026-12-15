# Builds every host program with MinGW-w64 and runs the host tests.
#   scripts\build-host.ps1 [-NoTest]
# .build\host:   mango-supervisor.exe (the supervisory controller, same source as the QNX build),
#                mango-learn-report.exe (learned-rules experiment metrics), mango-identify.exe
#                (--classify <file>), and the portable C unit tests
# .build\studio: mango-host.exe and mango-host.exe (C++17; CMake fetches HiGHS on the first build) and studio_test.exe
# Needs gcc, g++ and cmake on PATH (a Chocolatey MinGW-w64 in C:\ProgramData\mingw64 is found by itself).
param([switch]$NoTest)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Out = Join-Path $Root '.build\host'
$StudioOut = Join-Path $Root '.build\studio'
$choco = 'C:\ProgramData\mingw64\mingw64\bin'
if (-not (Get-Command gcc -ErrorAction SilentlyContinue) -and (Test-Path (Join-Path $choco 'gcc.exe'))) { $env:Path = "$choco;$env:Path" }
foreach ($tool in @('gcc', 'g++', 'cmake')) { if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on PATH (MinGW-w64 and CMake)" } }
New-Item -ItemType Directory -Force $Out | Out-Null

# Runs a native command, prints its output, returns its exit code.
function Invoke-Native([string]$exe, [string[]]$arguments) {
    $ErrorActionPreference = 'Continue'
    & $exe @arguments 2>&1 | ForEach-Object { Write-Host "$_" }
    return $LASTEXITCODE
}

$flags = @('-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-static')
$programs = [ordered]@{
    'mango-supervisor'   = @('src\supervisor\memgov_supervisor.c', '-lpthread', '-lm')
    'mango-learn-report' = @('src\tools\memgov_learn_report.c')
    'mango-session'      = @('src\tools\memgov_session_main.c', '-lws2_32')
    'memgov_session_test' = @('tests\memgov_session_test.c', '-lws2_32')
    'memgov_rules_test'   = @('tests\memgov_rules_test.c')
    'memgov_agent_test'   = @('tests\memgov_agent_test.c', '-lm')
    'mango-identify'     = @('src\memgov\memgov_identify.c')
    'memgov_platform_test' = @('tests\memgov_platform_test.c')
    'memgov_policy_test'   = @('tests\memgov_policy_test.c')
    'memgov_ai_modes_test' = @('tests\memgov_ai_modes_test.c')
    'memgov_solver_test'   = @('tests\memgov_solver_test.c', '-lm')
    'memgov_advisor_test'  = @('tests\memgov_advisor_test.c', '-lpthread', '-lm')
    'bounded_cache_test'   = @('tests\bounded_cache.c')
    'buffer_pool_test'     = @('tests\buffer_pool.c')
    'workload_telemetry_test' = @('tests\workload_telemetry.c')
}
foreach ($name in $programs.Keys) {
    $src = $programs[$name][0]
    Write-Host "+ gcc $src -> .build\host\$name.exe"
    $code = Invoke-Native 'gcc' ($flags + @((Join-Path $Root $src), '-o', (Join-Path $Out "$name.exe")) + @($programs[$name] | Select-Object -Skip 1))
    if ($code -ne 0) { throw "gcc failed for $src" }
}
$web = New-Item -ItemType Directory -Force (Join-Path $Out 'web')
foreach ($name in @('index.html')) {
    Copy-Item -LiteralPath (Join-Path $Root "host/memgov-studio/web/$name") -Destination $web.FullName -Force
}

Write-Host '+ cmake host\memgov-studio -> .build\studio'
if (-not (Test-Path (Join-Path $StudioOut 'CMakeCache.txt'))) {
    $code = Invoke-Native 'cmake' @('-S', (Join-Path $Root 'host\memgov-studio'), '-B', $StudioOut, '-G', 'MinGW Makefiles')
    if ($code -ne 0) { throw 'cmake configure failed for MANGO host and Studio' }
}
$code = Invoke-Native 'cmake' @('--build', $StudioOut, '-j', [string][Environment]::ProcessorCount)
if ($code -ne 0) { throw 'MANGO host and Studio build failed' }

if (-not $NoTest) {
    $fixtures = Join-Path $Root 'tests\fixtures\platform'
    $tests = @('memgov_policy_test', 'memgov_rules_test', 'memgov_agent_test', 'memgov_platform_test', 'memgov_ai_modes_test', 'memgov_solver_test', 'memgov_advisor_test',
               'bounded_cache_test', 'buffer_pool_test', 'workload_telemetry_test') |
        ForEach-Object { Join-Path $Out "$_.exe" }
    foreach ($exe in $tests + @(Join-Path $StudioOut 'studio_test.exe')) {
        $testArgs = @(if ($exe -like '*platform_test*') { $fixtures })
        if ($exe -like '*ai_modes_test*') {
            $work = Join-Path $Out 'ai-modes'
            New-Item -ItemType Directory -Force $work | Out-Null
            $testArgs = @((Join-Path $Out 'mango-supervisor.exe'), (Join-Path $Root 'tests\fixtures\ai-replay.ndjson'), $work)
        }
        # Native stderr is diagnostic output; only the executable's exit code decides success.
        $previousPreference = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            $result = & $exe @testArgs 2>&1 | Select-Object -Last 1
            $testExitCode = $LASTEXITCODE
        } finally { $ErrorActionPreference = $previousPreference }
        Write-Host "$([IO.Path]::GetFileNameWithoutExtension($exe)) : $result"
        if ($testExitCode -ne 0) { throw "$exe failed" }
    }
    & (Join-Path $Out 'memgov_session_test.exe') (Join-Path $Out 'session-tests')
    if ($LASTEXITCODE -ne 0) { throw 'memgov_session_test failed' }
}
Write-Output "Built into $Out and $StudioOut"
