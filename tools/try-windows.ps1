# After install.ps1: runs ddak from cmd, Windows PowerShell 5.1 and PowerShell 7, each with the PATH a new terminal gets.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::UTF8
$user = [Environment]::GetEnvironmentVariable('Path', 'User')
$n = @($user -split ';' | Where-Object { $_ -match '\\Ddak\\bin$' }).Count
if ($n -ne 1) { throw "PATH에 $n 번 있습니다: $user" }
$env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::ExpandEnvironmentVariables($user)
$dir = Join-Path ([IO.Path]::GetTempPath()) '딸깍 시험'
New-Item -ItemType Directory -Force $dir | Out-Null
[IO.File]::WriteAllText("$dir\안녕.ddak", 'import os; int main() { cout << "안녕 " << os.args()[0] << " " << number(0.1) + 0.2 << endl; }')
Push-Location $dir
$want = '안녕 세계 0.3'
$got = [ordered]@{
    cmd        = cmd /d /c 'ddak 안녕.ddak 세계'
    powershell = powershell -NoProfile -c '[Console]::OutputEncoding = [Text.Encoding]::UTF8; $x = ddak 안녕.ddak 세계; $x'
    pwsh       = pwsh -NoProfile -c '[Console]::OutputEncoding = [Text.Encoding]::UTF8; $x = ddak 안녕.ddak 세계; $x'
}
Pop-Location
$bad = 0
foreach ($k in $got.Keys) { if ("$($got[$k])" -eq $want) { "ok $k" } else { "FAIL ${k}: $($got[$k])"; $bad++ } }
foreach ($t in 'math', 'number', 'go', 'stl', 'bigint', 'pick') {
    foreach ($o in '--no-jit', '') {
        $in = if (Test-Path "tests\lang\$t.in") { "tests\lang\$t.in" } else { 'NUL' }
        cmd /d /c "ddak $o tests\lang\$t.ddak < $in > out.txt 2>&1"
        $a = [IO.File]::ReadAllText("$PWD\out.txt"); $b = [IO.File]::ReadAllText("$PWD\tests\lang\$t.out").Replace("`r`n", "`n")
        if ($LASTEXITCODE -or $a -ne $b) { "FAIL $t $o ($LASTEXITCODE)"; Get-Content out.txt -TotalCount 5; $bad++ } else { "ok $t $o" }
    }
}
cmd /d /c 'ddak tests\lib\gui.ddak > out.txt 2>&1'
if ($LASTEXITCODE) { "FAIL gui"; Get-Content out.txt -TotalCount 5; $bad++ } else { 'ok gui' }
if ($bad) { throw "$bad 개 실패" }
