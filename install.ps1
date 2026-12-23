# Installs Ddak for the current user on Windows, from cmd, Windows PowerShell 5.1 or PowerShell 7:
#   powershell -c "irm https://raw.githubusercontent.com/onecu-21/ddak/main/install.ps1 | iex"
# Takes the ready-made program when there is one for this CPU, and builds from source when there is not (Windows on ARM).
# Settings, as environment variables:
#   DDAK_VERSION   this release, like v0.2.0 (default: the latest; a build takes the main branch)
#   DDAK_BUILD=1   build even if there is a ready-made one
#   DDAK_SOURCE    build from this copy of the source
#   DDAK_SETUP     install from this setup file instead of downloading one
# To uninstall: Settings, Apps, Ddak. A build is removed by deleting %LOCALAPPDATA%\Programs\Ddak.
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'  # the bar of 5.1 makes downloads many times slower
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
    $repo = 'https://github.com/onecu-21/ddak'
    $app = Join-Path $env:LOCALAPPDATA 'Programs\Ddak'
    $bin = Join-Path $app 'bin'
    $tmp = Join-Path ([IO.Path]::GetTempPath()) ('ddak-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))

    # $false when there is no such file; anything else that goes wrong ends the script
    function Get-File($url, $to) {
        try { Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $to; return $true }
        catch {
            $r = $_.Exception.Response
            if ($r -and [int]$r.StatusCode -eq 404) { return $false }
            throw "받지 못했습니다: $url`n$($_.Exception.Message)"
        }
    }
    function Invoke-Setup($file) {
        $p = Start-Process -FilePath $file -ArgumentList '/VERYSILENT', '/CURRENTUSER', '/SUPPRESSMSGBOXES', '/NORESTART' -Wait -PassThru
        if ($p.ExitCode) { throw "설치 프로그램이 실패했습니다 (코드 $($p.ExitCode))" }
    }
    # The user's PATH, keeping entries like %USERPROFILE% as they are
    function Add-UserPath($dir) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
        try {
            $old = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $have = $old -split ';' | Where-Object { $_ -and ([Environment]::ExpandEnvironmentVariables($_).TrimEnd('\') -eq $dir) }
            if (-not $have) { $key.SetValue('Path', (($old.TrimEnd(';'), $dir | Where-Object { $_ }) -join ';'), [Microsoft.Win32.RegistryValueKind]::ExpandString) }
        } finally { $key.Close() }
        # Setting any variable this way tells open windows that the environment changed
        [Environment]::SetEnvironmentVariable('DDAK_PATH_CHANGED', '1', 'User')
        [Environment]::SetEnvironmentVariable('DDAK_PATH_CHANGED', $null, 'User')
    }
    function Install-Ready($cpu) {
        if ($env:DDAK_SETUP) { Invoke-Setup (Resolve-Path $env:DDAK_SETUP).Path; return $true }
        if ($env:DDAK_BUILD -or $env:DDAK_SOURCE) { return $false }
        $name = "ddak-windows-$cpu-setup.exe"
        $base = if ($env:DDAK_VERSION) { "$repo/releases/download/$env:DDAK_VERSION" } else { "$repo/releases/latest/download" }
        Write-Host "받는 중: $base/$name"
        $file = Join-Path $tmp $name
        $sums = Join-Path $tmp 'SHA256SUMS'
        if (-not (Get-File "$base/$name" $file)) { Write-Host "$cpu 용으로 미리 만든 것이 없습니다."; return $false }
        if (-not (Get-File "$base/SHA256SUMS" $sums)) { throw 'SHA256SUMS가 없습니다' }
        $line = Get-Content $sums | Where-Object { ($_ -split '\s+')[1] -eq $name }
        if (-not $line -or ($line -split '\s+')[0] -ne (Get-FileHash $file -Algorithm SHA256).Hash) { throw '받은 파일이 깨졌습니다. 다시 실행해 주세요' }
        Invoke-Setup $file
        return $true
    }
    # With a copy of MSYS2 of its own, deleted at the end
    function Install-Build($cpu) {
        $sys, $pre, $cxx = if ($cpu -eq 'arm64') { 'CLANGARM64', 'mingw-w64-clang-aarch64', 'clang' } else { 'UCRT64', 'mingw-w64-ucrt-x86_64', 'gcc' }
        Write-Host '소스에서 빌드합니다. 10분쯤 걸리고, 빌드하는 동안 디스크를 5GB쯤 씁니다.'
        if (Test-Path $app) {
            if (-not (Test-Path (Join-Path $app 'lib\ddak\libddakrt.a'))) { throw "$app 에 다른 파일이 있어 멈춥니다" }
        }
        $sfx = Join-Path $tmp 'msys2.exe'
        if (-not (Get-File 'https://github.com/msys2/msys2-installer/releases/latest/download/msys2-base-x86_64-latest.sfx.exe' $sfx)) { throw 'MSYS2를 받을 수 없습니다' }
        & $sfx -y "-o$tmp" | Out-Null
        $src = $env:DDAK_SOURCE
        if ($src) { $src = (Resolve-Path $src).Path }
        else {
            $ref = if ($env:DDAK_VERSION) { $env:DDAK_VERSION } else { 'main' }
            $zip = Join-Path $tmp 'src.zip'
            if (-not (Get-File "$repo/archive/$ref.zip" $zip)) { throw "$ref 라는 버전이 없습니다" }
            Expand-Archive $zip (Join-Path $tmp 'src')
            $src = (Get-ChildItem (Join-Path $tmp 'src'))[0].FullName
        }
        $saved = @{}
        foreach ($k in 'MSYSTEM', 'CHERE_INVOKING', 'MSYS2_PATH_TYPE', 'DDAK_SRC', 'DDAK_OUT') { $saved[$k] = [Environment]::GetEnvironmentVariable($k) }
        try {
            $env:MSYSTEM = $sys; $env:CHERE_INVOKING = '1'; $env:MSYS2_PATH_TYPE = 'minimal'
            $env:DDAK_SRC = $src; $env:DDAK_OUT = Join-Path $tmp 'out'
            $bash = Join-Path $tmp 'msys64\usr\bin\bash.exe'
            # Native programs write their progress to stderr, which 5.1 would take for an error
            function Invoke-Bash($cmd) {
                $ErrorActionPreference = 'Continue'
                # From a file, because 5.1 drops the quotes inside an argument
                $sh = Join-Path $tmp 'step.sh'
                [IO.File]::WriteAllText($sh, "$cmd`n")
                & $bash -l $sh.Replace('\', '/') 2>&1 | ForEach-Object { Write-Host "$_" }
                if ($LASTEXITCODE) { throw "빌드에 실패했습니다: $cmd" }
            }
            Invoke-Bash 'true'
            Invoke-Bash 'pacman -Syuu --noconfirm'  # may end the shell when it updates itself, so once more
            $pk = ($cxx, 'cmake', 'ninja', 'pkgconf', 'llvm', 'gc', 'gmp', 'curl', 'openssl', 'sqlite3', 'qt6-base' | ForEach-Object { "$pre-$_" }) -join ' '
            Invoke-Bash "pacman -Syu --noconfirm --needed zip $pk"
            Invoke-Bash 'cp -r "$(cygpath -u "$DDAK_SRC")" /tmp/ddak && cd /tmp/ddak && rm -rf build dist && cmake -S . -B build -G Ninja -DDDAK_LLVM_VERSION= && ninja -k 0 -C build && tools/package.sh build && cp -r dist/ddak-windows-*/ "$(cygpath -u "$DDAK_OUT")"'
        } finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) } }
        $new = Join-Path $tmp 'out'
        & (Join-Path $new 'bin\ddak.exe') --version | Out-Null
        if ($LASTEXITCODE) { throw '빌드했지만 실행되지 않습니다' }
        if (Test-Path $app) { Remove-Item -Recurse -Force $app }
        New-Item -ItemType Directory -Force (Split-Path $app) | Out-Null
        Move-Item $new $app
        Add-UserPath $bin
    }

    # Of the machine, not of this process, which may be emulated
    $arch = [string](Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE
    $cpu = switch ($arch) { 'AMD64' { 'x64' } 'ARM64' { 'arm64' } default { throw "Ddak은 64비트 Windows에서만 됩니다 (여기: $arch)" } }
    New-Item -ItemType Directory $tmp | Out-Null
    try {
        if (-not (Install-Ready $cpu)) { Install-Build $cpu }
        $exe = Join-Path $bin 'ddak.exe'
        $v = & $exe --version
        if ($LASTEXITCODE) { throw '설치했지만 실행되지 않습니다. Windows 10 1903 이상인지 확인해 주세요' }
        if (($env:Path -split ';') -notcontains $bin) { $env:Path = $env:Path.TrimEnd(';') + ';' + $bin }  # for this window, when it is PowerShell
        Write-Host "설치했습니다: $v ($app)"
        Write-Host 'PATH에도 등록했습니다. ddak이 없다고 나오면 터미널을 새로 여세요.'
    } finally {
        # pacman leaves helpers running, which would keep the folder from being deleted
        Get-Process | Where-Object { $_.Path -and $_.Path.StartsWith($tmp, 'OrdinalIgnoreCase') } | Stop-Process -Force -ErrorAction SilentlyContinue
        for ($i = 0; $i -lt 5 -and (Test-Path $tmp); $i++) { Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue; if (Test-Path $tmp) { Start-Sleep 1 } }
        if (Test-Path $tmp) { Write-Host "임시 폴더가 남았습니다. 지워도 됩니다: $tmp" }
    }
}
