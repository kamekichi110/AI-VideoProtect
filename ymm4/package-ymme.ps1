# .ymme パッケージ作成スクリプト
# 公式手順: プラグインを zip で圧縮し、拡張子を .ymme に変更するだけ。
# YMM4 本体の DLL は含めない。ffmpeg.exe を同梱したい場合は
# -FfmpegPath で指定すると ffmpeg\ フォルダに入る（ライセンス表記に注意）。
param(
    [string]$Configuration = "Release",
    [string]$FfmpegPath = "",
    [string]$OutDir = ""
)
$ErrorActionPreference = "Stop"
if (-not $OutDir) { $OutDir = Join-Path $PSScriptRoot "dist" }
New-Item -ItemType Directory -Force $OutDir | Out-Null

$dll = Join-Path $PSScriptRoot "src\AI-VideoProtect.YMM4\bin\$Configuration\net10.0-windows10.0.19041.0\AI-VideoProtect.YMM4.dll"
if (-not (Test-Path $dll)) {
    throw "DLL がありません。先に .\build.ps1 -NoDeploy を実行してください: $dll"
}

$stage = Join-Path ([IO.Path]::GetTempPath()) ("ai-videoprotect-ymme-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $stage | Out-Null
try {
    Copy-Item $dll $stage
    Copy-Item (Join-Path $PSScriptRoot "README.md") $stage
    if ($FfmpegPath) {
        if (-not (Test-Path $FfmpegPath)) { throw "ffmpeg が見つかりません: $FfmpegPath" }
        New-Item -ItemType Directory -Force (Join-Path $stage "ffmpeg") | Out-Null
        Copy-Item $FfmpegPath (Join-Path $stage "ffmpeg\ffmpeg.exe")
        Write-Warning "ffmpeg を同梱しました。配布時は FFmpeg のライセンス表記（LGPL/GPL、ビルド構成による）を必ず添えてください。"
    }
    $zip = Join-Path $OutDir "AI-VideoProtect.YMM4.zip"
    $ymme = Join-Path $OutDir "AI-VideoProtect.YMM4.ymme"
    if (Test-Path $zip) { Remove-Item $zip }
    if (Test-Path $ymme) { Remove-Item $ymme }
    Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip
    Rename-Item $zip $ymme
    Write-Host "作成完了: $ymme"
    Write-Host "ダブルクリックで YMM4 へインストールできます。"
}
finally {
    Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
}
