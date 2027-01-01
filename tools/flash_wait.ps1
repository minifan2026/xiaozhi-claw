# 等待手动进入下载模式（按住 BOOT + 点 RST），连上后自动烧录
param(
    [string]$Port = "COM10",
    [int]$Baud = 460800,
    [int]$Tries = 20,
    [string]$Repo = "C:\Users\Administrator\Doubao\chats\2026-12-31\new-chat\xiaozhi-esp32"
)

$py = "C:\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe"
$env:PYTHONPATH = ""

function Try-Connect {
    $out = & $py -m esptool --chip esp32s3 -p $Port -b $Baud --before no-reset --after no-reset flash-id 2>&1
    $text = ($out | Out-String)
    return @{ ok = ($text -match "Detected flash size"); text = $text }
}

$connected = $false
for ($i = 1; $i -le $Tries; $i++) {
    Write-Output ("[{0}] try {1}/{2} ..." -f (Get-Date -Format "HH:mm:ss"), $i, $Tries)
    $r = Try-Connect
    if ($r.ok) {
        Write-Output $r.text
        $connected = $true
        break
    }
    Start-Sleep -Seconds 4
}

if (-not $connected) {
    Write-Output "NOT_CONNECTED: 未检测到下载模式（需要按住 BOOT 再点 RST）"
    exit 2
}

$b = Join-Path $Repo "build"
$cmd = @(
    "-m", "esptool",
    "--chip", "esp32s3",
    "-p", $Port,
    "-b", $Baud,
    "--before", "no-reset",
    "--after", "hard-reset",
    "write-flash",
    "--flash-mode", "dio",
    "--flash-size", "16MB",
    "--flash-freq", "80m",
    "0x0", "$b\bootloader\bootloader.bin",
    "0x8000", "$b\partition_table\partition-table.bin",
    "0xd000", "$b\ota_data_initial.bin",
    "0x20000", "$b\xiaozhi.bin",
    "0x800000", "$b\generated_assets.bin"
)
Write-Output "=== 开始烧录"
& $py @cmd 2>&1 | ForEach-Object { $_ }
Write-Output ("flash exit=" + $LASTEXITCODE)
