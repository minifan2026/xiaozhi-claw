# 自动烧录：循环「拉 EN 复位 -> 试连接」，用户在复位前按住 BOOT 即可进下载模式
param(
    [string]$Port = "COM10",
    [int]$Tries = 18,
    [string]$Repo = "C:\Users\Administrator\Doubao\chats\2026-12-31\new-chat\xiaozhi-esp32"
)

$py = "C:\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe"
$log = Join-Path $Repo "flash_auto.log"
function Log($m) { $line = "[{0}] {1}" -f (Get-Date -Format "HH:mm:ss"), $m; $line | Tee-Object -FilePath $log -Append }

function Reset-Chip {
    try {
        $sp = New-Object System.IO.Ports.SerialPort $Port, 115200, "None", 8, "One"
        $sp.Open(); $sp.DtrEnable = $false; $sp.RtsEnable = $false
        Start-Sleep -Milliseconds 120
        $sp.DtrEnable = $true; Start-Sleep -Milliseconds 220; $sp.DtrEnable = $false
        Start-Sleep -Milliseconds 80
        $sp.Close()
        Start-Sleep -Milliseconds 250
    } catch { Log ("reset failed: " + $_.Exception.Message) }
}

$connected = $false
for ($i = 1; $i -le $Tries; $i++) {
    Log ("try {0}/{1}" -f $i, $Tries)
    Reset-Chip
    $out = & $py -m esptool --chip esp32s3 -p $Port -b 460800 --before no-reset --after no-reset read-mac 2>&1
    $t = ($out | Out-String)
    if ($t -match "MAC:") { Log "CONNECTED"; Log $t.Trim(); $connected = $true; break }
    Start-Sleep -Seconds 2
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
