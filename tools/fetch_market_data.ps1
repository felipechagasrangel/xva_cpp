# Baixa as séries públicas usadas em data/market_history.csv para data/raw/.
# Depois rode:  build/Release/build_market_data.exe data/raw data/market_history.csv
#
# Fontes:
#   BCB/SGS       https://api.bcb.gov.br  (PTAX = série 1, IPCA = 433, CDI = 12)
#   Tesouro       https://www.tesourotransparente.gov.br (taxas diárias do Tesouro Direto, ~15 MB)
#   US Treasury   https://home.treasury.gov (par yields diários, um CSV por ano)
#
# Uso:  powershell -File tools/fetch_market_data.ps1 [-From 01/10/2021] [-To 28/11/2026]

param(
    [string]$From = "01/10/2021",
    [string]$To = (Get-Date -Format "dd/MM/yyyy")
)

$ErrorActionPreference = "Stop"
$raw = Join-Path $PSScriptRoot "..\data\raw"
New-Item -ItemType Directory -Force $raw | Out-Null

$sgs = @{ "ptax" = 1; "ipca" = 433; "cdi" = 12 }
foreach ($name in $sgs.Keys) {
    $url = "https://api.bcb.gov.br/dados/serie/bcdata.sgs.$($sgs[$name])/dados?formato=json&dataInicial=$From&dataFinal=$To"
    Write-Host "BCB $name"
    Invoke-WebRequest -Uri $url -OutFile (Join-Path $raw "bcb_$name.json") -UseBasicParsing
}

Write-Host "Tesouro Direto"
$tesouro = "https://www.tesourotransparente.gov.br/ckan/dataset/df56aa42-484a-4a59-8184-7676580c81e3/resource/796d2059-14e9-44e3-80c9-2d9e30b405c1/download/PrecoTaxaTesouroDireto.csv"
Invoke-WebRequest -Uri $tesouro -OutFile (Join-Path $raw "tesouro.csv") -UseBasicParsing

$y0 = [int]$From.Substring(6, 4)
$y1 = [int]$To.Substring(6, 4)
foreach ($y in $y0..$y1) {
    Write-Host "US Treasury $y"
    $url = "https://home.treasury.gov/resource-center/data-chart-center/interest-rates/daily-treasury-rates.csv/$y/all?type=daily_treasury_yield_curve&field_tdr_date_value=$y&page&_format=csv"
    Invoke-WebRequest -Uri $url -OutFile (Join-Path $raw "ust_$y.csv") -UseBasicParsing
}
Write-Host "OK"
