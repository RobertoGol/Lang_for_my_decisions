# Регрессионный харнесс KINII для Windows (паритет с tests/run_all.sh, задача H-4.3).
# Собирает kinic напрямую g++ (нужен MinGW-w64 в PATH), гоняет:
#  - точные тесты: examples/*.vc + tests/probes/*.vc против tests/expected/*.out
#  - smoke-тесты: modern/map_demo/for_map_demo (маркер в выводе)
#  - негативные тесты: broken_*.vc обязаны падать с кодом != 0
#  - known-failures (H-5): пробы AUDIT, ещё сломаны; на exit code не влияют
# Использование: pwsh tests/run_all.ps1   (из корня репозитория)
$ErrorActionPreference = 'Continue'
Set-Location (Join-Path $PSScriptRoot '..')
$CXX = if ($env:CXX) { $env:CXX } else { 'g++' }
$WORK = Join-Path ([System.IO.Path]::GetTempPath()) ("kinii_tests_" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $WORK | Out-Null
$KINIC = Join-Path $WORK 'kinic.exe'
$script:PASS = 0; $script:FAIL = 0; $script:KF_OPEN = 0; $script:KF_FIXED = 0

function Ok  ($n) { $script:PASS++; Write-Host "ok   $n" }
function Bad ($n) { $script:FAIL++; Write-Host "FAIL $n" }
function Norm($s) {
    if ($null -eq $s) { return '' }
    return (($s -replace "`r`n", "`n").TrimEnd("`n"))
}
function Invoke-Captured($exe, $outFile) {
    # Запуск exe, stdout+stderr в строку (для сравнения с .out)
    $raw = (& $exe 2>&1 | Out-String)
    if ($LASTEXITCODE -ne 0) { return $null }
    return (Norm $raw)
}

try {
    Write-Host '== сборка kinic =='
    & $CXX -std=c++20 -O2 -Icompiler/include compiler/src/*.cpp -o $KINIC | Out-Null
    if ($LASTEXITCODE -ne 0) { Write-Host 'FAIL: kinic не собрался'; exit 1 }

    function Run-Exact($src, $name) {
        $dir = Join-Path $WORK $name
        New-Item -ItemType Directory -Path $dir | Out-Null
        Copy-Item 'examples/*.ctos' $dir -ErrorAction SilentlyContinue
        Copy-Item $src (Join-Path $dir 'prog.vc')
        Push-Location $dir
        & $KINIC build prog.vc -o prog | Out-Null
        $built = ($LASTEXITCODE -eq 0)
        Pop-Location
        if (-not $built) { Bad "$name (build)"; return }
        $out = Invoke-Captured (Join-Path $dir 'prog.exe') $null
        if ($null -eq $out) { Bad "$name (run)"; return }
        $want = Norm (Get-Content "tests/expected/$name.out" -Raw)
        if ($out -eq $want) { Ok $name }
        else {
            Bad "$name (output)"
            Write-Host '--- ожидается:'; Write-Host $want
            Write-Host '--- получено:';  Write-Host $out
        }
    }
    Get-ChildItem 'tests/probes/*.vc' | ForEach-Object {
        $n = $_.BaseName
        if (Test-Path "tests/expected/$n.out") { Run-Exact $_.FullName $n }
    }
    foreach ($n in 'demo', 'sem_check', 'pipe_demo', 'kir_test', 'opt_demo', 'priv_pub_demo') {
        Run-Exact "examples/$n.vc" $n
    }

    function Run-Smoke($name, $marker) {
        $dir = Join-Path $WORK $name
        New-Item -ItemType Directory -Path $dir | Out-Null
        Copy-Item 'examples/*.ctos' $dir -ErrorAction SilentlyContinue
        Copy-Item "examples/$name.vc" (Join-Path $dir 'prog.vc')
        Push-Location $dir
        & $KINIC build prog.vc -o prog | Out-Null
        $built = ($LASTEXITCODE -eq 0)
        Pop-Location
        if (-not $built) { Bad "$name (build)"; return }
        $out = (& (Join-Path $dir 'prog.exe') 2>&1 | Out-String)
        if ($out -match [regex]::Escape($marker)) { Ok "$name (smoke)" }
        else { Bad "$name (smoke: нет маркера)" }
    }
    Run-Smoke 'modern' 'готово'
    Run-Smoke 'map_demo' 'столица греции'
    Run-Smoke 'for_map_demo' 'сумма через fn с map-параметром'

    Write-Host '--- негативные тесты ---'
    foreach ($n in 'broken', 'broken_parse', 'broken_sema', 'broken_break') {
        & $KINIC check "examples/$n.vc" examples/util.ctos examples/util2.ctos | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad "$n (должен падать, а проходит)" } else { Ok "$n (негатив)" }
    }
    Get-ChildItem 'tests/probes/broken_*.vc' | ForEach-Object {
        & $KINIC check $_.FullName | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad "$($_.BaseName) (должен падать, а проходит)" }
        else { Ok "$($_.BaseName) (негатив)" }
    }

    & $KINIC check examples/priv_caller.vc examples/priv_fixture.ctos | Out-Null
    if ($LASTEXITCODE -eq 0) { Bad 'priv_call (должен падать K2022, а проходит)' } else { Ok 'priv_call (негатив)' }

    # F: точные коды и число диагностик (каскадов быть не должно)
    function DiagExpect($name, $code, $want) {
        $out = (& $KINIC check "tests/probes/$name.vc" 2>&1 | Out-String)
        $n = ([regex]::Matches($out, 'error\[')).Count
        if ($n -eq $want -and $out -match $code) { Ok "$name (diag $code x$want)" }
        else { Bad "$name (diag: ждали $code x$want, получили ошибок=$n)" }
    }
    DiagExpect 'broken_fraction' 'K0007' 1
    DiagExpect 'broken_named_args' 'K1016' 1
    DiagExpect 'broken_phantom' 'K1017' 1
    DiagExpect 'broken_bin_digit' 'K0003' 1
    DiagExpect 'broken_unclosed' 'K1008' 1
    DiagExpect 'broken_nested_fn' 'K2024' 1

    # G-8: app_entry строго один — проверяется на build (K3002/K4005), не на check
    function BuildExpect($name, $code) {
        $dir = Join-Path $WORK "build_$name"
        New-Item -ItemType Directory -Force $dir | Out-Null
        Copy-Item "tests/probes/$name.vc" (Join-Path $dir 'prog.vc')
        Push-Location $dir
        $out = (& $KINIC build prog.vc -o prog 2>&1 | Out-String)
        $rc = $LASTEXITCODE
        Pop-Location
        if ($rc -ne 0 -and $out -match $code) { Ok "$name (build $code)" }
        else { Bad "$name (build: ждали $code, rc=$rc)" }
    }
    BuildExpect 'two_entries' 'K3002'
    BuildExpect 'no_entry' 'K4005'

    Write-Host '--- known-failures (H-5, на exit code не влияют) ---'
    Get-ChildItem 'tests/probes/knownfail/*.vc' | ForEach-Object {
        $name = $_.BaseName
        $mode = ((Get-Content $_.FullName -TotalCount 1) -replace '.*expect-mode:\s*', '').Trim()
        if ($mode -eq 'check-fail') {
            & $KINIC check $_.FullName | Out-Null
            if ($LASTEXITCODE -eq 0) {
                $script:KF_OPEN++; Write-Host "KNOWN-FAIL $name`: check проходит, а должен падать (ждёт фазу T)"
            } else {
                $script:KF_FIXED++; Write-Host "FIXED?     $name`: check теперь отклоняет — перенеси в broken_*"
            }
        } elseif ($mode -like 'run-exact*') {
            $marker = ($mode -replace '^run-exact\s*', '').Trim()
            $dir = Join-Path $WORK "kf_$name"
            New-Item -ItemType Directory -Path $dir | Out-Null
            Copy-Item 'examples/*.ctos' $dir -ErrorAction SilentlyContinue
            Copy-Item $_.FullName (Join-Path $dir 'prog.vc')
            Push-Location $dir
            & $KINIC build prog.vc -o prog | Out-Null
            $built = ($LASTEXITCODE -eq 0)
            Pop-Location
            $hit = $false
            if ($built) {
                $lines = & (Join-Path $dir 'prog.exe') 2>$null
                $hit = ($lines -contains $marker)
            }
            if ($hit) {
                $script:KF_FIXED++; Write-Host "FIXED?     $name`: печатает '$marker' — перенеси в точные тесты"
            } else {
                $script:KF_OPEN++; Write-Host "KNOWN-FAIL $name`: не собирается или не печатает '$marker' (ждёт фазу T/O)"
            }
        } else {
            Write-Host "KNOWN-FAIL $name`: нет expect-mode в первой строке"
        }
    }
    Write-Host "== known-failures: открыто=$script:KF_OPEN, ожидает переноса=$script:KF_FIXED (на PASS/FAIL не влияют) =="

    Write-Host "== итог: PASS=$script:PASS FAIL=$script:FAIL =="
    if ($script:FAIL -eq 0) { exit 0 } else { exit 1 }
}
finally {
    Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue
}
