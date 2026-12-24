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
$script:PASS = 0; $script:FAIL = 0

function Ok  ($n) { $script:PASS++; Write-Host "ok   $n" }
function Bad ($n) { $script:FAIL++; Write-Host "FAIL $n"; Write-Host "::error title=harness-fail::$n" }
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
    if ($LASTEXITCODE -ne 0) { Write-Host 'FAIL: kinic не собрался'; Write-Host "::error title=build::kinic build failed rc=$LASTEXITCODE"; exit 1 }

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
        if ($out -eq $want) {
            # O-4.1: сборка без оптимизатора обязана дать тот же вывод
            Push-Location $dir
            & $KINIC build prog.vc -o prog_noopt --no-opt | Out-Null
            $built2 = ($LASTEXITCODE -eq 0)
            Pop-Location
            $out2 = if ($built2) { Invoke-Captured (Join-Path $dir 'prog_noopt.exe') $null }
            if ($built2 -and $out2 -eq $out) { Ok $name } else { Bad "$name (opt-эквивалентность)" }
        }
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
    DiagExpect 'broken_signed_overflow' 'K2005' 1
    DiagExpect 'broken_char_literal' 'K0012' 1
    DiagExpect 'broken_async' 'K1018' 1
    DiagExpect 'broken_string_method' 'K3001' 1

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
    BuildExpect 'dead_forbidden' 'K3001'

    # O-2: мёртвый let определяется СВОЕЙ областью, а не файлом целиком
    $optOut = (& $KINIC opt tests/probes/opt_dead_scope.vc 2>&1 | Out-String)
    $nVictim = ([regex]::Matches($optOut, [regex]::Escape("мёртвый код: 'victim'"))).Count
    if ($nVictim -eq 1) { Ok 'opt_dead_scope (scope x1)' } else { Bad "opt_dead_scope (scope: ждали 1, получили $nVictim)" }

    # S: рантайм-поведение (panic/ключи/stdin/exit) — свои проверки вместо точного stdout
    function BuildOne($name) {
        $dir = Join-Path $WORK "custom_$name"
        New-Item -ItemType Directory -Force $dir | Out-Null
        Copy-Item "tests/probes/$name.vc" (Join-Path $dir 'prog.vc')
        Push-Location $dir
        & $KINIC build prog.vc -o prog *> $null
        $built = ($LASTEXITCODE -eq 0)
        Pop-Location
        if ($built) { return (Join-Path $dir 'prog') } else { return $null }
    }
    $p = BuildOne 'panic_probe'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -ne 0 -and $out -match 'panic:') { Ok 'panic_probe (panic exit)' } else { Bad "panic_probe (panic exit: rc=$rc)" }
    $p = BuildOne 'missing_key'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -ne 0 -and $out -match 'нет ключа' -and $out -notmatch 'after') { Ok 'missing_key (panic S-5.2)' } else { Bad "missing_key (panic S-5.2: rc=$rc)" }
    $p = BuildOne 'read_int_probe'
    if ($p) { $out = ('41' | & $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -eq 0 -and $out -match '42') { Ok 'read_int_probe (stdin)' } else { Bad "read_int_probe (stdin: rc=$rc)" }
    $p = BuildOne 'sys_exit_probe'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -eq 4 -and $out -match 'before' -and $out -notmatch 'after') { Ok 'sys_exit_probe (exit 4)' } else { Bad "sys_exit_probe (exit 4: rc=$rc)" }

    # E-7: fmt идемпотентен; битый ввод — отказ ≠0, файл не трогаем
    # (Start-Process с редиректом в файлы: байт-в-байт, без кодировочных игр pwsh;
    #  ::error:: — аннотации CI видны в API даже когда логи недоступны)
    $fmtOk = $true
    $fmtFiles = @(Get-ChildItem examples -Filter *.vc) + @(Get-ChildItem tests/probes -Filter *.vc)
    foreach ($f in $fmtFiles) {
        if ($f.Name -like 'broken*') { continue }
        $o1file = Join-Path $WORK 'fmt1.out'
        $o2file = Join-Path $WORK 'fmt2.out'
        $tmpF = Join-Path $WORK 'fmt1.vc'
        $errF = Join-Path $WORK 'fmt.err'
        $pr = Start-Process -FilePath $KINIC -ArgumentList @('fmt', $f.FullName) -RedirectStandardOutput $o1file -RedirectStandardError $errF -Wait -PassThru -NoNewWindow
        if ($pr.ExitCode -ne 0) { $fmtOk = $false; Bad "fmt (parse fail: $($f.Name))"; Write-Host "::error title=fmt-parse::$($f.FullName) exit=$($pr.ExitCode)"; break }
        Copy-Item $o1file $tmpF -Force
        $pr = Start-Process -FilePath $KINIC -ArgumentList @('fmt', $tmpF) -RedirectStandardOutput $o2file -RedirectStandardError $errF -Wait -PassThru -NoNewWindow
        if ($pr.ExitCode -ne 0) { $fmtOk = $false; Bad "fmt (second fail: $($f.Name))"; Write-Host "::error title=fmt-second::$($f.Name) exit=$($pr.ExitCode)"; break }
        if ((Get-FileHash $o1file).Hash -ne (Get-FileHash $o2file).Hash) { $fmtOk = $false; Bad "fmt (not idempotent: $($f.Name))"; Write-Host "::error title=fmt-idem::$($f.Name) hashes differ"; break }
    }
    if ($fmtOk) { Ok 'fmt (idempotent)' }
    $brokenCopy = Join-Path $WORK 'fmt_broken.vc'
    Copy-Item 'tests/probes/broken_fraction.vc' $brokenCopy
    $before = (Get-FileHash $brokenCopy).Hash
    & $KINIC fmt -i $brokenCopy *> $null
    $fmtRc = $LASTEXITCODE
    $after = (Get-FileHash $brokenCopy).Hash
    if ($fmtRc -ne 0 -and $before -eq $after) { Ok 'fmt_broken (exit!=0, untouched)' } else { Bad "fmt_broken (exit!=0, untouched: rc=$fmtRc)" }

    # known-failures закрыты фазой O: SIDE-пробы переехали в точные тесты

    Write-Host "::notice title=harness-summary::PASS=$script:PASS FAIL=$script:FAIL"
    Write-Host "== итог: PASS=$script:PASS FAIL=$script:FAIL =="
    if ($script:FAIL -eq 0) { exit 0 } else { exit 1 }
}
finally {
    Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue
}
