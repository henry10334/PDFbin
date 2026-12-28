# Fetches Tesseract language data (tessdata) for PDFbin's OCR feature.
#
# OCR itself is MuPDF's pdfocr writer driving the Tesseract engine compiled into libmupdf
# (third_party\mupdf\thirdparty\tesseract, from https://github.com/tesseract-ocr/tesseract).
# The engine additionally needs language data files - <code>.traineddata holding the trained
# LSTM networks - which are not part of MuPDF or of this repository. They live in the
# tesseract-ocr organisation's tessdata_fast project (LSTM-only data, the set MuPDF's OCR is
# normally used with): https://github.com/tesseract-ocr/tessdata_fast
#
# Output: <OutDir>\<language>.traineddata (default build\tessdata\eng.traineddata).
# installer\PDFbin.iss ships the folder as {app}\tessdata, and the shell points MuPDF's OCR
# writer at it (src\shell_cmds.cpp, findOcrDataDir). Copying the file next to PDFbin.exe (or
# into a tessdata folder beside it) works too, as does browsing to any tessdata folder in
# the OCR dialog. This script FAILS HARD (non-zero exit) if no usable file was produced, so
# an installer build can never silently ship believing OCR data was bundled. The installer
# treats the folder as optional, though: without it OCR explains where the data goes.
#
# Usage:  pwsh -NoProfile -File tools/fetch_tessdata.ps1 [-Language eng] [-OutDir build\tessdata]
# Windows PowerShell 5.1 works as well.

param([string]$OutDir = "build\tessdata", [string]$Language = "eng")
$ErrorActionPreference = 'Stop'

if ($Language -notmatch '^[A-Za-z0-9_-]+$') { throw "Invalid language code '$Language' (letters, digits, '_' and '-' only)" }

$url = "https://github.com/tesseract-ocr/tessdata_fast/raw/main/$Language.traineddata"
$dest = Join-Path $OutDir "$Language.traineddata"

if ((Test-Path $dest) -and (Get-Item $dest).Length -gt 1MB) {
    Write-Host "Already fetched: $dest ($([math]::Round((Get-Item $dest).Length / 1MB, 1)) MB)"
    exit 0
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Write-Host "Downloading $url -> $dest"
Invoke-WebRequest -Uri $url -OutFile $dest -Headers @{ 'User-Agent' = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) PDFbin fetch_tessdata' }

$item = Get-Item $dest -ErrorAction SilentlyContinue
if (-not $item -or $item.Length -le 1MB) {
    throw "Downloaded tessdata looks wrong ($dest missing or suspiciously small); not bundling it. Check the language code - tessdata_fast publishes eng, deu, fra, hin, spa, ... (see https://github.com/tesseract-ocr/tessdata_fast)."
}
Write-Host "Bundled OCR language data ready: $dest ($([math]::Round($item.Length / 1MB, 1)) MB)"
