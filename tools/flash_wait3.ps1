# 只轮询握手，不碰任何控制线：适合「按住 BOOT + 拔插 USB」进入下载模式后自动接管烧录
param(
    [string]$Port = "COM10",
    [int]$Tries = 120,
    [string]$Repo = "C:\Users\Administrator\Doubao\chats\2026-12-31\new-chat\xiaozhi-esp32"
)

$py = "C:\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe"
$log = Join-Path $Repo "flash_wait3.log"
function Log($m) { $line = "[{0}] {1}" -f (Get-Date -Format "HH:mm:ss"), $m; $line | Tee-Object -FilePath $log -Append }

$connected = $false
for ($i = 1; $i -le $Tries; $i++) {
    $out = & $py -m esptool --chip esp32s3 -p $Port -b 460800 --before no-reset --after no-reset read-mac 2>&1
    $t = ($out | Out-String)
    if ($t -match "MAC:") { Log ("CONNECTED @ try {0}" -f $i); Log $t.Trim(); $connected = $true; break }
    if ($i % 5 -eq 0) { Log ("still waiting ({0}/{1})" -f $i, $Tries) }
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
