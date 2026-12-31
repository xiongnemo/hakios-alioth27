# Starts iOS on the phone from this folder, all in its RAM: nothing of the phone's storage is written or erased, and a restart
# brings Android back. Made by scripts/ram-package.py; for Windows PowerShell 5.1 and later.
#   -Serial S      one phone of several            -DryRun      says what it would do, talks to no phone
#   -Screenshot F  a picture of the running iOS as raw pixels, and nothing else
param([string]$Serial = '', [switch]$DryRun, [string]$Screenshot = '')
$ErrorActionPreference = 'Stop'
$Product = '@PRODUCT@'                  # what the phone's own fastboot calls it
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Adb = Join-Path $Here 'bin\adb.exe'
$Fastboot = Join-Path $Here 'bin\fastboot.exe'
$script:Phase = 'android'               # (-DryRun: where the made-up phone is)

function Say([string]$Text) { Write-Host ''; Write-Host "== $Text" -ForegroundColor Cyan }

# a command with a time limit: fastboot waits for ever for a phone that is not there
function Invoke-Tool([string]$Exe, [string[]]$Arguments, [int]$Seconds = 30) {
    $line = ($Arguments | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } }) -join ' '
    if ($DryRun) {
        Write-Host "  [dry run] $(Split-Path -Leaf $Exe) $line" -ForegroundColor DarkGray
        if ($line -match 'reboot bootloader$') { $script:Phase = 'fastboot' }
        if ($line -match ' boot ') { $script:Phase = 'loader' }
        if ($line -eq 'devices') {
            $id = if ($Serial) { $Serial } else { 'PHONE' }
            if ($Exe -eq $Adb) { return $(if ($script:Phase -eq 'android') { "$id`tdevice" } else { '' }) }
            return $(if ($script:Phase -eq 'android') { '' } else { "$id`tfastboot" })
        }
        if ($line -match 'boot_completed') { return '1' }
        if ($line -match 'getprop') { return $Product }
        if ($line -match 'getvar product') { return 'product: ' + $(if ($script:Phase -eq 'loader') { 'xnuloader' } else { $Product }) }
        return 'OKAY'
    }
    $start = New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName = $Exe; $start.Arguments = $line; $start.UseShellExecute = $false; $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true; $start.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::Start($start)
    $out = $process.StandardOutput.ReadToEndAsync(); $err = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($Seconds * 1000)) {
        try { $process.Kill() } catch { }
        throw "no answer in $Seconds s: $(Split-Path -Leaf $Exe) $line"
    }
    $text = "$($out.Result)$($err.Result)".Trim()
    if ($process.ExitCode -ne 0) { throw "$(Split-Path -Leaf $Exe) ${line}: $text" }
    return $text
}

function Get-Listed([string]$Exe, [string]$State) {
    # (an emulator on this computer is no phone: not even asked what it is)
    (Invoke-Tool $Exe @('devices') 20) -split "`r?`n" | Where-Object { $_ -match "^\S+\s+$State\s*$" } |
        ForEach-Object { ($_ -split '\s+')[0] } | Where-Object { $_ -notmatch '^(\?+|emulator-\d+|127\.0\.0\.1:\d+|localhost:\d+)$' }
}

# the payload with this moment's time and the arguments of settings.txt: "XNUP", bytes; entries name[16], bytes, 0, data
# padded to 16; an entry without a name at the end (arch/arm64/boot/mkpayload.py)
function New-RunPayload([string]$From, [string]$To, [string[]]$Settings) {
    $data = [IO.File]::ReadAllBytes($From)
    if ($data.Length -lt 32 -or [Text.Encoding]::ASCII.GetString($data, 0, 4) -ne 'XNUP' -or
        [BitConverter]::ToUInt32($data, 4) -ne $data.Length - 8) { throw "$From is no payload" }
    $body = New-Object IO.MemoryStream
    $write = New-Object IO.BinaryWriter($body)
    $at = 8; $line = $null
    while ($at + 24 -le $data.Length) {
        $name = [Text.Encoding]::ASCII.GetString($data, $at, 16).TrimEnd([char]0)
        $size = [int][BitConverter]::ToUInt32($data, $at + 16)
        if (-not $name) { break }
        $padded = $size + (16 - $size % 16) % 16
        if ($at + 24 + $padded -gt $data.Length) { throw "$From is cut short" }
        if ($name -eq 'cmdline') {
            $words = @([Text.Encoding]::ASCII.GetString($data, $at + 24, $size - 1) -split '\s+' | Where-Object { $_ })
            foreach ($setting in @($Settings) + "epoch=$([DateTimeOffset]::UtcNow.ToUnixTimeSeconds())") {
                if (-not $setting) { continue }
                $key = ($setting -split '=', 2)[0]          # (the kernel takes the first of a name: the old one goes)
                $words = @($words | Where-Object { ($_ -split '=', 2)[0] -ne $key }) + $setting
            }
            $line = $words -join ' '
            if ($line.Length -gt 800) { throw "the boot arguments are $($line.Length) bytes, more than 800: take some out of settings.txt" }
            $bytes = [Text.Encoding]::ASCII.GetBytes($line + [char]0)
            $write.Write($data, $at, 16); $write.Write([uint32]$bytes.Length); $write.Write([uint32]0); $write.Write($bytes)
            $write.Write((New-Object byte[] ((16 - $bytes.Length % 16) % 16)))
        } else {
            $write.Write($data, $at, 24 + $padded)
        }
        $at += 24 + $padded
    }
    if ($null -eq $line) { throw "$From has no boot arguments" }
    $write.Write((New-Object byte[] 24)); $write.Flush()
    $file = [IO.File]::Create($To)
    try {
        $file.Write([Text.Encoding]::ASCII.GetBytes('XNUP'), 0, 4)
        $file.Write([BitConverter]::GetBytes([uint32]$body.Length), 0, 4)
        $body.WriteTo($file)
    } finally { $file.Dispose() }
    return $line
}

foreach ($file in $Adb, $Fastboot) {
    if (-not $DryRun -and -not (Test-Path -LiteralPath $file)) { throw "no $file (Google's SDK Platform-Tools for Windows)" }
}
if ($Screenshot) {
    $script:Phase = 'loader'
    # (the running loader has a USB serial of its own: the phone's, as Android says it, does not name it)
    $loader = @(Get-Listed $Fastboot 'fastboot')
    if ($Serial -and $loader -ccontains $Serial) { $loader = @($Serial) }
    if ($loader.Count -ne 1) { throw 'no iOS started from here is running' }
    $s = @('-s', $loader[0])
    if ((Invoke-Tool $Fastboot ($s + @('getvar', 'product'))) -notmatch 'product:\s*xnuloader(\s|$)') { throw 'the phone is in its own fastboot' }
    $null = Invoke-Tool $Fastboot ($s + @('oem', 'screenshot')) 60
    $null = Invoke-Tool $Fastboot ($s + @('get_staged', $Screenshot)) 120
    Write-Host "$Screenshot : BGRA; width, height, bytes a row: $(Invoke-Tool $Fastboot ($s + @('getvar', 'screen')))"
    exit 0
}
$image = Join-Path $Here 'boot\loader.img'
$payload = Join-Path $Here 'boot\run.payload'
$system = Join-Path $Here 'boot\system.apfs'
foreach ($file in $image, $payload, $system) { if (-not (Test-Path -LiteralPath $file)) { throw "no $file" } }
$settings = @()
$own = Join-Path $Here 'settings.txt'
if (Test-Path -LiteralPath $own) {
    foreach ($raw in [IO.File]::ReadAllLines($own)) {
        foreach ($word in (($raw -replace '#.*$', '') -split '\s+' | Where-Object { $_ })) {
            if ($word -match '^[A-Za-z0-9_.]+=[\x21-\x7e]*$') { $settings += $word }
            else { Write-Host "settings.txt: '$word' is no NAME=VALUE, left out" -ForegroundColor Yellow }
        }
    }
}

Say 'the phone / 手机'
# The loader uses a common USB serial (arch/arm64/boot/src/usb.c). It must be new to this run.
$before = @(Get-Listed $Fastboot 'fastboot')
if ($before -contains 'xnuloader') { throw 'a loader is already connected: restart or disconnect it first / 请先重启或断开已连接的引导程序' }
$phones = @($before | Where-Object { -not $Serial -or $_ -ceq $Serial })
if ($phones.Count -gt 1) { throw 'multiple phones in fastboot: use -Serial to select one' }
if (-not $Serial -or $phones.Count -eq 0) {
    $listed = @(Get-Listed $Adb 'device' | Where-Object { -not $Serial -or $_ -ceq $Serial })
    if ($phones.Count -and $listed.Count) { throw 'devices in both Android and fastboot: use -Serial to select one' }
}
if ($phones.Count -eq 0) {
    $android = @($listed | Where-Object {
        (Invoke-Tool $Adb @('-s', $_, 'shell', 'getprop', 'ro.product.device') 15) -match "^$([regex]::Escape($Product))(in)?$" })
    if ($android.Count -ne 1) { throw "one $Product in Android with USB debugging on is wanted, there are $($android.Count) / 需要恰好一台已开启 USB 调试的 $Product" }
    if ((Invoke-Tool $Adb @('-s', $android[0], 'shell', 'getprop', 'sys.boot_completed') 15) -ne '1') { throw 'Android is still starting / Android 还没启动完' }
    try { $null = Invoke-Tool $Adb @('-s', $android[0], 'reboot', 'bootloader') } catch { }
    # Ignore other phones and incomplete serials during USB re-enumeration.
    for ($i = 0; $i -lt 40 -and $phones.Count -eq 0; $i++) {
        if (-not $DryRun) { Start-Sleep -Seconds 1 }
        $seen = @(Get-Listed $Fastboot 'fastboot')
        if ($seen -contains 'xnuloader') { throw 'another loader is already connected: disconnect it first' }
        $phones = @($seen | Where-Object { $_ -ceq $android[0] })
    }
    if ($phones.Count -ne 1) { throw "expected exactly one phone with serial $($android[0]) in fastboot. Check the USB driver and retry from fastboot." }
}
$phone = $phones[0]
$name = Invoke-Tool $Fastboot @('-s', $phone, 'getvar', 'product')
if ($name -match 'product:\s*xnuloader') { throw 'the loader is there already: restart the phone first / 请先重启手机' }
if ($name -notmatch "product:\s*$([regex]::Escape($Product))(in)?(\s|$)") { throw "this phone's fastboot says '$name', not $Product" }

Say 'the loader, into RAM / 引导程序（只进内存）'
$null = Invoke-Tool $Fastboot @('-s', $phone, 'boot', $image) 90
$up = $null
for ($i = 0; $i -lt 60 -and -not $up; $i++) {
    $candidates = @(Get-Listed $Fastboot 'fastboot' | Where-Object { $_ -ceq $phone -or $_ -ceq 'xnuloader' })
    if ($candidates.Count -gt 1) { throw 'multiple possible loaders: disconnect other phones and retry' }
    if ($candidates.Count -eq 1) {
        $candidate = $candidates[0]
        try { if ((Invoke-Tool $Fastboot @('-s', $candidate, 'getvar', 'product') 10) -match 'product:\s*xnuloader(\s|$)') { $up = $candidate } } catch { }
    }
    if (-not $up) { Start-Sleep -Seconds 1 }
}
if (-not $up) { throw 'the loader did not answer' }
$s = @('-s', $up)

Say 'the system image: two to three minutes, leave the cable in / 传系统镜像，两三分钟，别拔线'
$null = Invoke-Tool $Fastboot ($s + @('oem', 'ramdisk'))
$null = Invoke-Tool $Fastboot ($s + @('stage', $system)) 1800

Say 'the kernel / 内核'
$timed = Join-Path ([IO.Path]::GetTempPath()) "ios-run-$([guid]::NewGuid().ToString('N')).payload"
try {
    $line = New-RunPayload $payload $timed $settings
    if ($DryRun) { Write-Host "  [dry run] $($line -replace 'wifi_mac=\S+', 'wifi_mac=(the phone''s)')" -ForegroundColor DarkGray }
    $null = Invoke-Tool $Fastboot ($s + @('stage', $timed)) 300
} finally {
    Remove-Item -LiteralPath $timed -ErrorAction SilentlyContinue
}
$null = Invoke-Tool $Fastboot ($s + @('oem', 'run'))

Write-Host ''
Write-Host 'iOS is starting: the lock screen comes in about two minutes. Hold the power key for ten seconds to go back to Android.' -ForegroundColor Green
Write-Host 'iOS 正在启动，约两分钟后出现锁屏。长按电源键十秒回到 Android。' -ForegroundColor Green
