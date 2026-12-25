# Регрессионный харнесс KINII для Windows (паритет с tests/run_all.sh, задача H-4.3).
# Собирает kinic напрямую g++ (нужен MinGW-w64 в PATH), гоняет:
#  - точные тесты: examples/*.vc + tests/probes/*.vc против tests/expected/*.out
#  - smoke-тесты: modern/map_demo/for_map_demo (маркер в выводе)
#  - негативные тесты: broken_*.vc обязаны падать с кодом != 0
#  - known-failures (H-5): пробы AUDIT, ещё сломаны; на exit code не влияют
# Использование: pwsh tests/run_all.ps1 [подстрока]   (из корня репозитория)
# С подстрокой гоняются только тесты, чьё имя её содержит (kinic test <имя>).
param([string]$TestFilter = '')
$ErrorActionPreference = 'Continue'
Set-Location (Join-Path $PSScriptRoot '..')
$CXX = if ($env:CXX) { $env:CXX } else { 'g++' }
$WORK = Join-Path ([System.IO.Path]::GetTempPath()) ("kinii_tests_" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $WORK | Out-Null
$KINIC = Join-Path $WORK 'kinic.exe'
$script:PASS = 0; $script:FAIL = 0

function Ok  ($n) { $script:PASS++; Write-Host "ok   $n" }
function Bad ($n) { $script:FAIL++; Write-Host "FAIL $n"; Write-Host "::error title=harness-fail::$n" }
function Want ($n) {
    if ([string]::IsNullOrEmpty($TestFilter)) { return $true }
    return $n.Contains($TestFilter)
}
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
        if (-not (Want $n)) { return }
        if (Test-Path "tests/expected/$n.out") { Run-Exact $_.FullName $n }
    }
    foreach ($n in 'demo', 'sem_check', 'pipe_demo', 'kir_test', 'opt_demo', 'priv_pub_demo') {
        if (Want $n) { Run-Exact "examples/$n.vc" $n }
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
    if (Want 'modern') { Run-Smoke 'modern' 'готово' }
    if (Want 'map_demo') { Run-Smoke 'map_demo' 'столица греции' }
    if (Want 'for_map_demo') { Run-Smoke 'for_map_demo' 'сумма через fn с map-параметром' }

    Write-Host '--- негативные тесты ---'
    foreach ($n in 'broken', 'broken_parse', 'broken_sema', 'broken_break') {
        if (-not (Want $n)) { continue }
        & $KINIC check "examples/$n.vc" examples/util.ctos examples/util2.ctos | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad "$n (должен падать, а проходит)" } else { Ok "$n (негатив)" }
    }
    Get-ChildItem 'tests/probes/broken_*.vc' | ForEach-Object {
        if (-not (Want $_.BaseName)) { return }
        & $KINIC check $_.FullName | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad "$($_.BaseName) (должен падать, а проходит)" }
        else { Ok "$($_.BaseName) (негатив)" }
    }

    if (Want 'priv_call') {
        & $KINIC check examples/priv_caller.vc examples/priv_fixture.ctos | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad 'priv_call (должен падать K2022, а проходит)' } else { Ok 'priv_call (негатив)' }
    }

    # F: точные коды и число диагностик (каскадов быть не должно)
    function DiagExpect($name, $code, $want) {
        if (-not (Want $name)) { return }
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
    DiagExpect 'broken_lambda_capture' 'K2025' 1
    DiagExpect 'broken_list_size_prop' 'K2007' 1
    DiagExpect 'broken_string_size_prop' 'K2007' 1
    DiagExpect 'broken_map_bad_prop' 'K2007' 1
    DiagExpect 'broken_bare_method_len' 'K2007' 1
    DiagExpect 'broken_chained_size_prop' 'K2007' 1
    DiagExpect 'broken_map_method_arg' 'K2003' 1
    DiagExpect 'broken_channel_in_list' 'K2003' 1
    DiagExpect 'broken_channel_in_map' 'K2003' 1
    DiagExpect 'broken_print_list' 'K3001' 1
    DiagExpect 'broken_lambda_channel_capture' 'K2003' 1
    DiagExpect 'broken_string_plus_list' 'K3001' 1
    DiagExpect 'broken_comprehension_channel' 'K2003' 1
    DiagExpect 'broken_channel_param_container' 'K2003' 1
    DiagExpect 'broken_lambda_selfref' 'K2025' 1
    DiagExpect 'broken_channel_type' 'K2003' 1
    DiagExpect 'broken_channel_copy' 'K2003' 1

    # N-1.2: freestanding Windows (kernel32) — fs_demo/fs_rnd печатают и выходят честно
    if (Want 'fs_demo') {
        $fsExe = Join-Path $WORK 'fs_demo.exe'
        & $KINIC build 'examples/fs_demo.vc' --freestanding -o $fsExe | Out-Null
        if ($LASTEXITCODE -ne 0) { Bad 'fs_demo (freestanding-сборка упала)' }
        else {
            $got = ((& $fsExe | Out-String) -replace "`r`n", "`n").Trim()
            if ($got -eq "333`n43`n444`n1`n44") { Ok 'fs_demo (freestanding win)' }
            else { Bad "fs_demo (вывод разошёлся: '$got')" }
        }
    }
    if (Want 'fs_rnd_demo') {
        $fsExe = Join-Path $WORK 'fs_rnd_demo.exe'
        & $KINIC build 'examples/fs_rnd_demo.vc' --freestanding -o $fsExe | Out-Null
        if ($LASTEXITCODE -ne 0) { Bad 'fs_rnd_demo (freestanding-сборка упала)' }
        else {
            $got = (& $fsExe | Out-String)
            $ec = $LASTEXITCODE
            if ($ec -eq 44 -and $got -match '1111' -and $got -match '2222') { Ok 'fs_rnd_demo (freestanding win, exit 44)' }
            else { Bad "fs_rnd_demo (ждали exit 44 и маркеры, exit=$ec)" }
        }
    }
    # N-2.2: словарь в freestanding — честный K3001 на build под флагом
    if (Want 'broken_fs_map') {
        $out = (& $KINIC build 'examples/broken_fs_map.vc' --freestanding -o (Join-Path $WORK 'broken_fs_map.exe') 2>&1 | Out-String)
        if ($LASTEXITCODE -ne 0 -and $out -match 'K3001') { Ok 'broken_fs_map (негатив K3001)' }
        else { Bad "broken_fs_map (ждали отказ K3001, exit=$LASTEXITCODE)" }
    }

    # M-2.3: ctos-bc — золотой байтовый вектор bootlog-минимума (байт-в-байт)
    if (Want 'bootlog_bc') {
        $outCtos = Join-Path $WORK 'bootlog_bc.ctos'
        & $KINIC build 'tests/probes/bootlog_bc.vc' --backend ctos-bc -o $outCtos | Out-Null
        $got = (Get-FileHash $outCtos -Algorithm SHA256).Hash
        $exp = (Get-FileHash 'tests/expected/bootlog_bc.ctos' -Algorithm SHA256).Hash
        if ($got -eq $exp) { Ok 'bootlog_bc (ctos-bc золотой вектор)' }
        else { Bad 'bootlog_bc (ctos-bc: байты разошлись с эталоном)' }
    }
    # ST-2.1: лексер стадии-1 на KINII-S — золотой вектор (поведение — VM MiniOS)
    if (Want 'stage1_lexer') {
        $lx = Join-Path $WORK 'stage1_lexer.ctos'
        & $KINIC build 'bootstrap/stage1_lexer.vc' --backend ctos-bc -o $lx | Out-Null
        $g3 = (Get-FileHash $lx -Algorithm SHA256).Hash
        $e3 = (Get-FileHash 'tests/expected/stage1_lexer.ctos' -Algorithm SHA256).Hash
        if ($g3 -eq $e3) { Ok 'stage1_lexer (ctos-bc золотой вектор)' }
        else { Bad 'stage1_lexer (ctos-bc: байты разошлись с эталоном)' }
    }
    # ST-2.2/ST-2.3/ST-4.4/A-1: парсер, кодогенератор, selftest и bootlog-порт — золотые векторы (VM MiniOS)
    foreach ($p in @('stage1_parser', 'stage1', 'stage1_selftest', 'bootlog_full')) {
        if (Want $p) {
            $o = Join-Path $WORK ($p + '.ctos')
            & $KINIC build ("bootstrap/${p}.vc") --backend ctos-bc -o $o | Out-Null
            $g4 = (Get-FileHash $o -Algorithm SHA256).Hash
            $e4 = (Get-FileHash ("tests/expected/${p}.ctos") -Algorithm SHA256).Hash
            if ($g4 -eq $e4) { Ok "${p} (ctos-bc золотой вектор)" }
            else { Bad "${p} (ctos-bc: байты разошлись с эталоном)" }
        }
    }
    # ST-2.4: ctos-bc списки и sys-поток — золотые векторы (поведение — VM MiniOS)
    foreach ($p in @('ctos_list', 'ctos_sys_stream')) {
        if (Want $p) {
            $o = Join-Path $WORK ($p + '.ctos')
            & $KINIC build ("tests/probes/${p}.vc") --backend ctos-bc -o $o | Out-Null
            $g2 = (Get-FileHash $o -Algorithm SHA256).Hash
            $e2 = (Get-FileHash ("tests/expected/${p}.ctos") -Algorithm SHA256).Hash
            if ($g2 -eq $e2) { Ok "${p} (ctos-bc золотой вектор)" }
            else { Bad "${p} (ctos-bc: байты разошлись с эталоном)" }
        }
    }
    # M-2: неподдерживаемое в ctos-bc — честный отказ на build, файла нет
    # DOC-3.1: learn-сниппеты собираются и печатают эталонный вывод
    Get-ChildItem 'examples/learn/*.vc' | ForEach-Object {
        $n = $_.BaseName
        if (Want "learn_$n") {
            $bin = Join-Path $WORK ($n + '.exe')
            & $KINIC build $_.FullName -o $bin | Out-Null
            $got = ((& $bin | Out-String).Trim())
            $exp = ((Get-Content "tests/expected/learn_$n.out" -Raw).Trim())
            if ($got -eq $exp) { Ok "learn_$n (сниппет компилируется и работает)" }
            else { Bad "learn_$n (сборка или вывод разошлись с эталоном)" }
        }
    }
    if (Want 'ctos_mul_unsupported') {
        $badCtos = Join-Path $WORK 'bad.ctos'
        if (Test-Path $badCtos) { Remove-Item $badCtos }
        & $KINIC build 'tests/probes/ctos_mul_unsupported.vc' --backend ctos-bc -o $badCtos | Out-Null
        if ($LASTEXITCODE -eq 0) { Bad 'ctos_mul_unsupported (должен отказывать K3001, а собрал)' }
        elseif (Test-Path $badCtos) { Bad 'ctos_mul_unsupported (отказ, но файл записан)' }
        else { Ok 'ctos_mul_unsupported (честный K3001 без файла)' }
    }

    # L-12: гонка в isolate — предупреждение K2026, check при этом успешен (exit 0)
    if (Want 'isolate_race_warn') {
        $out = (& $KINIC check 'tests/probes/isolate_race_warn.vc' 2>&1 | Out-String)
        $ec = $LASTEXITCODE
        $n = ([regex]::Matches($out, 'warning\[K2026\]')).Count
        if ($n -eq 1 -and $ec -eq 0) { Ok 'isolate_race_warn (warning K2026 x1)' }
        else { Bad "isolate_race_warn (warning: ждали K2026 x1 и exit 0, получили n=$n exit=$ec)" }
    }

    # G-8: app_entry строго один — проверяется на build (K3002/K4005), не на check
    function BuildExpect($name, $code) {
        if (-not (Want $name)) { return }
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
    if (Want 'opt_dead_scope') {
    $optOut = (& $KINIC opt tests/probes/opt_dead_scope.vc 2>&1 | Out-String)
    $nVictim = ([regex]::Matches($optOut, [regex]::Escape("мёртвый код: 'victim'"))).Count
    if ($nVictim -eq 1) { Ok 'opt_dead_scope (scope x1)' } else { Bad "opt_dead_scope (scope: ждали 1, получили $nVictim)" }
    }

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
    if (Want 'panic_probe') {
    $p = BuildOne 'panic_probe'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -ne 0 -and $out -match 'panic:') { Ok 'panic_probe (panic exit)' } else { Bad "panic_probe (panic exit: rc=$rc)" }
    }
    if (Want 'missing_key') {
    $p = BuildOne 'missing_key'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -ne 0 -and $out -match 'нет ключа' -and $out -notmatch 'after') { Ok 'missing_key (panic S-5.2)' } else { Bad "missing_key (panic S-5.2: rc=$rc)" }
    }
    if (Want 'read_int_probe') {
    $p = BuildOne 'read_int_probe'
    if ($p) { $out = ('41' | & $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -eq 0 -and $out -match '42') { Ok 'read_int_probe (stdin)' } else { Bad "read_int_probe (stdin: rc=$rc)" }
    }
    if (Want 'sys_exit_probe') {
    $p = BuildOne 'sys_exit_probe'
    if ($p) { $out = (& $p 2>&1 | Out-String); $rc = $LASTEXITCODE } else { $out = ''; $rc = -1 }
    if ($p -and $rc -eq 4 -and $out -match 'before' -and $out -notmatch 'after') { Ok 'sys_exit_probe (exit 4)' } else { Bad "sys_exit_probe (exit 4: rc=$rc)" }
    }

    # E-7: fmt идемпотентен; битый ввод — отказ ≠0, файл не трогаем
    # (Start-Process с редиректом в файлы: байт-в-байт, без кодировочных игр pwsh;
    #  ::error:: — аннотации CI видны в API даже когда логи недоступны)
    if (Want 'fmt') {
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
    }
    if (Want 'fmt_broken') {
    $brokenCopy = Join-Path $WORK 'fmt_broken.vc'
    Copy-Item 'tests/probes/broken_fraction.vc' $brokenCopy
    $before = (Get-FileHash $brokenCopy).Hash
    & $KINIC fmt -i $brokenCopy *> $null
    $fmtRc = $LASTEXITCODE
    $after = (Get-FileHash $brokenCopy).Hash
    if ($fmtRc -ne 0 -and $before -eq $after) { Ok 'fmt_broken (exit!=0, untouched)' } else { Bad "fmt_broken (exit!=0, untouched: rc=$fmtRc)" }
    }

    # Фаза B: CLI — help, --target, kinic run, project.kinii, пропуск пересборки, kinic test
    if (Want 'help_snapshot') {
        $hOut = (& $KINIC help 2>&1 | Out-String)
        $hOk = $true
        foreach ($needle in 'kinic run', 'kinic test', '--target', '--force', 'Коды выхода', 'kinic fmt') {
            if ($hOut -notmatch [regex]::Escape($needle)) { $hOk = $false; Write-Host "::error title=help::$needle отсутствует" }
        }
        if ($hOk) { Ok 'help_snapshot' } else { Bad 'help_snapshot' }
    }
    if (Want 'target_bogus') {
        & $KINIC build --target bogus examples/demo.vc *> $null
        if ($LASTEXITCODE -eq 2) { Ok 'target_bogus (usage 2)' } else { Bad "target_bogus (rc=$LASTEXITCODE, ждали 2)" }
    }
    if (Want 'target_win') {
        $tdir = Join-Path $WORK 'target_win'
        New-Item -ItemType Directory -Force $tdir | Out-Null
        Copy-Item 'tests/probes/sys_args.vc' (Join-Path $tdir 'prog.vc')
        Push-Location $tdir
        & $KINIC build --target win prog.vc *> $null
        Pop-Location
        if (Test-Path (Join-Path $tdir 'kinic_build/prog.exe')) { Ok 'target_win (.exe)' } else { Bad 'target_win (.exe не найден)' }
    }
    if (Want 'run_cmd') {
        # Start-Process: полный контроль аргументов (включая '--')
        $rdir = Join-Path $WORK 'run_cmd'
        New-Item -ItemType Directory -Force $rdir | Out-Null
        @'
app_entry {
    let a = sys.args();
    print(a.len());
    if (a.len() > 0) {
        print(a[0]);
    }
}
'@ | Set-Content (Join-Path $rdir 'args.vc') -Encoding UTF8
        @'
app_entry {
    sys.exit(4);
}
'@ | Set-Content (Join-Path $rdir 'exit4.vc') -Encoding UTF8
        $rOutF = Join-Path $WORK 'run_cmd.out'; $rErrF = Join-Path $WORK 'run_cmd.err'
        $pr = Start-Process -FilePath $KINIC -ArgumentList @('run', 'args.vc', '--', 'one', 'two') -WorkingDirectory $rdir -RedirectStandardOutput $rOutF -RedirectStandardError $rErrF -Wait -PassThru -NoNewWindow
        $rOut = Get-Content $rOutF -Raw
        if ($pr.ExitCode -eq 0 -and $rOut -match '(?m)^2\r?$' -and $rOut -match '(?m)^one\r?$') { Ok 'run_cmd (args)' } else { Bad "run_cmd (args: rc=$($pr.ExitCode))" }
        $pr = Start-Process -FilePath $KINIC -ArgumentList @('run', 'args.vc', '--', '--color') -WorkingDirectory $rdir -RedirectStandardOutput $rOutF -RedirectStandardError $rErrF -Wait -PassThru -NoNewWindow
        $rOut = Get-Content $rOutF -Raw
        if ($pr.ExitCode -eq 0 -and $rOut -match '(?m)^--color\r?$') { Ok 'run_cmd (аргумент после --)' } else { Bad "run_cmd (--color после --: rc=$($pr.ExitCode))" }
        $pr = Start-Process -FilePath $KINIC -ArgumentList @('run', 'exit4.vc') -WorkingDirectory $rdir -RedirectStandardOutput $rOutF -RedirectStandardError $rErrF -Wait -PassThru -NoNewWindow
        if ($pr.ExitCode -eq 4) { Ok 'run_cmd (exit passthrough 4)' } else { Bad "run_cmd (exit: rc=$($pr.ExitCode), ждали 4)" }
    }
    if (Want 'project_parse') {
        $pdir = Join-Path $WORK 'project_parse'
        New-Item -ItemType Directory -Force (Join-Path $pdir 'src/deep') | Out-Null
        New-Item -ItemType Directory -Force (Join-Path $pdir 'lib') | Out-Null
        @'
app_entry {
    print(helper());
    print(deep_fn());
}
'@ | Set-Content (Join-Path $pdir 'main.vc') -Encoding UTF8
        @'
fn helper() -> u32 {
    return 7;
}
'@ | Set-Content (Join-Path $pdir 'lib/helper.vc') -Encoding UTF8
        @'
fn deep_fn() -> u32 {
    return 9;
}
'@ | Set-Content (Join-Path $pdir 'src/deep/util.vc') -Encoding UTF8
        @'
files: src/**/*.vc, lib/
entry: main.vc
'@ | Set-Content (Join-Path $pdir 'project.kinii') -Encoding UTF8
        Push-Location $pdir
        & $KINIC check . *> $null
        $pRc = $LASTEXITCODE
        Pop-Location
        if ($pRc -eq 0) { Ok 'project_parse (glob/dir)' } else { Bad "project_parse (rc=$pRc)" }
    }
    if (Want 'project_win_path') {
        # entry — абсолютный Windows-путь с диском: не должен префиксоваться папкой проекта
        $wdir = Join-Path $WORK 'project_win'
        New-Item -ItemType Directory -Force $wdir | Out-Null
        @'
app_entry {
    print("win");
}
'@ | Set-Content (Join-Path $wdir 'main.vc') -Encoding UTF8
        "entry: $($wdir)\main.vc // винда" | Set-Content (Join-Path $wdir 'project.kinii') -Encoding UTF8
        Push-Location $wdir
        & $KINIC check . *> $null
        $wRc = $LASTEXITCODE
        Pop-Location
        if ($wRc -eq 0) { Ok 'project_win_path (абсолютный entry)' } else { Bad "project_win_path (rc=$wRc)" }
    }
    if (Want 'build_skip') {
        $sdir = Join-Path $WORK 'build_skip'
        New-Item -ItemType Directory -Force $sdir | Out-Null
        @'
app_entry {
    print("skip");
}
'@ | Set-Content (Join-Path $sdir 'prog.vc') -Encoding UTF8
        Push-Location $sdir
        & $KINIC build prog.vc > b1.log 2>&1
        & $KINIC build prog.vc > b2.log 2>&1
        & $KINIC build prog.vc --force > b3.log 2>&1
        Pop-Location
        $b2 = Get-Content (Join-Path $sdir 'b2.log') -Raw
        $b3 = Get-Content (Join-Path $sdir 'b3.log') -Raw
        if ($b2 -match 'без изменений' -and $b3 -notmatch 'без изменений' -and $b3 -match 'собрано') { Ok 'build_skip (B-8 + --force)' } else { Bad 'build_skip' }
    }
    if (Want 'kinic_test_smoke') {
        $tOut = (& $KINIC test demo 2>&1 | Out-String); $tRc = $LASTEXITCODE
        if ($tRc -eq 0 -and $tOut -match 'demo') { Ok 'kinic_test_smoke (kinic test demo)' } else { Bad "kinic_test_smoke (rc=$tRc)" }
    }

    # known-failures закрыты фазой O: SIDE-пробы переехали в точные тесты

    Write-Host "::notice title=harness-summary::PASS=$script:PASS FAIL=$script:FAIL"
    Write-Host "== итог: PASS=$script:PASS FAIL=$script:FAIL =="
    if (-not [string]::IsNullOrEmpty($TestFilter) -and ($script:PASS + $script:FAIL) -eq 0) {
        Write-Host "::error title=harness-filter::по фильтру '$TestFilter' ни одного теста не нашлось"
        exit 2
    }
    if ($script:FAIL -eq 0) { exit 0 } else { exit 1 }
}
finally {
    Remove-Item -Recurse -Force $WORK -ErrorAction SilentlyContinue
}
