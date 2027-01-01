# 变体：不在脚本里拉线，直接让 esptool 自己复位（default-reset）。
# 适用场景：用户手动按住 BOOT 时，任何一次复位都会落到下载模式。
param(
    [string]$Port = "COM10",
    [int]$Tries = 40,
    [string]$Repo = "C:\Users\Administrator\Doubao\chats\2026-12-31\new-chat\xiaozhi-esp32"
)

$py = "C:\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe"
$log = Join-Path $Repo "flash_auto2.log"
function Log($m) { $line = "[{0}] {1}" -f (Get-Date -Format "HH:mm:ss"), $m; $line | Tee-Object -FilePath $log -Append }

$connected = $false
for ($i = 1; $i -le $Tries; $i++) {
    Log ("try {0}/{1}" -f $i, $Tries)
    $out = & $py -m esptool --chip esp32s3 -p $Port -b 460800 --before default-reset --after no-reset read-mac 2>&1
    $t = ($out | Out-String)
    if ($t -match "MAC:") { Log "CONNECTED"; Log $t.Trim(); $connected = $true; break }
    if ($t -match "could not open port|could not find file|FileNotFound") { Log "port busy/missing, wait" }
    Start-Sleep -Seconds 3
}

if (-not $connected) { Log "NOT_CONNECTED"; exit 2 }

$b = Join-Path $Repo "build"
Log "=== write-flash 开始"
$flashArgs = @(
    "-m", "esptool", "--chip", "esp32s3", "-p", $Port, "-b", "460800",
    "--before", "no-reset", "--after", "hard-reset",
    "write-flash", "--flash-mode", "dio", "--flash-size", "16MB", "--flash-freq", "80m",
    "0x0", "$b\bootloader\bootloader.bin",
    "0x8000", "$b\partition_table\partition-table.bin",
    "0xd000", "$b\ota_data_initial.bin",
    "0x20000", "$b\xiaozhi.bin",
    "0x800000", "$b\generated_assets.bin"
)
& $py @flashArgs 2>&1 | ForEach-Object { Log $_ }
Log ("flash exit=" + $LASTEXITCODE)
