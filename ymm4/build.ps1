# AI-VideoProtect YMM4 プラグイン ビルドスクリプト
# 使い方:
#   $env:YMM4_PATH = "C:\YMM4\"   # 末尾の \ 必須
#   .\build.ps1                   # ビルドして YMM4 の user\plugin へ配置
#   .\build.ps1 -NoDeploy         # 配置しない
param([switch]$NoDeploy, [string]$Configuration = "Release")
$ErrorActionPreference = "Stop"

if (-not $env:YMM4_PATH) {
    throw "環境変数 YMM4_PATH に YMM4 のインストールフォルダ（末尾 \ 付き）を設定してください。例: `$env:YMM4_PATH = 'C:\YMM4\'"
}
if (-not (Test-Path (Join-Path $env:YMM4_PATH "YukkuriMovieMaker.Plugin.dll"))) {
    throw "YukkuriMovieMaker.Plugin.dll が見つかりません: $env:YMM4_PATH"
}

$proj = Join-Path $PSScriptRoot "src\AI-VideoProtect.YMM4\AI-VideoProtect.YMM4.csproj"
$deploy = if ($NoDeploy) { "false" } else { "true" }
dotnet build $proj -c $Configuration -p:DeployToYmm4=$deploy
if ($LASTEXITCODE -ne 0) { throw "ビルドに失敗しました。" }

$dll = Join-Path $PSScriptRoot "src\AI-VideoProtect.YMM4\bin\$Configuration\net10.0-windows10.0.19041.0\AI-VideoProtect.YMM4.dll"
Write-Host "ビルド完了: $dll"
if (-not $NoDeploy) {
    Write-Host "配置先: $($env:YMM4_PATH)user\plugin\AI-VideoProtect\"
    Write-Host "YMM4 を再起動し、設定→プラグイン→プラグイン一覧に表示されるか確認してください。"
}
