# Fetches Tesseract language data (tessdata) for PDFbin's OCR feature.
#
# OCR itself is MuPDF's pdfocr writer driving the Tesseract engine compiled into libmupdf
# (third_party\mupdf\thirdparty\tesseract, from https://github.com/tesseract-ocr/tesseract;
# vendored version 5.5.2), with a direct-engine fallback using the same library.
# The engine additionally needs language data files - <code>.traineddata holding the trained
# LSTM networks - which are not part of MuPDF or of this repository. Since build 56 they come
# from the tesseract-ocr organisation's tessdata_best project (build 56, was tessdata_fast):
# the full-size, best-accuracy LSTM traineddata from
# https://github.com/tesseract-ocr/tessdata_best (eng.traineddata is ~15 MB there vs ~4 MB
# for tessdata_fast's quantized/int8 model - the download is bigger, the recognition is
# noticeably better, and every shipped install now carries it). tessdata_best files are
# LSTM-only and need a Tesseract 4+ LSTM engine, which the vendored 5.5.2 is.
#
# Output: <OutDir>\<language>.traineddata (default build\tessdata\eng.traineddata).
# installer\PDFbin.iss ships the folder as {app}\tessdata, the portable artifact carries it
# as tessdata\ beside PDFbin.exe, and the shell points OCR at it (src\shell_cmds.cpp,
# findOcrDataDir). Copying the file next to PDFbin.exe (or into a tessdata folder beside it)
# works too, as does browsing to any tessdata folder in the OCR dialog. This script FAILS
# HARD (non-zero exit) if no usable file was produced, so an installer build can never
# silently ship believing OCR data was bundled. The installer treats the folder as optional,
# though: without it OCR explains where the data goes.
#
# Usage:  pwsh -NoProfile -File tools/fetch_tessdata.ps1 [-Language eng] [-OutDir build\tessdata]
# Windows PowerShell 5.1 works as well.

param([string]$OutDir = "build\tessdata", [string]$Language = "eng")
$ErrorActionPreference = 'Stop'

if ($Language -notmatch '^[A-Za-z0-9_-]+$') { throw "Invalid language code '$Language' (letters, digits, '_' and '-' only)" }

$url = "https://github.com/tesseract-ocr/tessdata_best/raw/main/$Language.traineddata"
$dest = Join-Path $OutDir "$Language.traineddata"

# tessdata_best files are 10-16 MB. A smaller existing file is likely a stale tessdata_fast
# copy (pre-build-56), so only the >10 MB shortcut counts as "already fetched".
if ((Test-Path $dest) -and (Get-Item $dest).Length -gt 10MB) {
    Write-Host "Already fetched: $dest ($([math]::Round((Get-Item $dest).Length / 1MB, 1)) MB)"
    exit 0
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Write-Host "Downloading $url -> $dest"
Invoke-WebRequest -Uri $url -OutFile $dest -Headers @{ 'User-Agent' = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) PDFbin fetch_tessdata' }

$item = Get-Item $dest -ErrorAction SilentlyContinue
if (-not $item -or $item.Length -le 1MB) {
    throw "Downloaded tessdata looks wrong ($dest missing or suspiciously small); not bundling it. Check the language code - tessdata_best publishes eng, deu, fra, hin, spa, ... (see https://github.com/tesseract-ocr/tessdata_best)."
}
Write-Host "Bundled OCR language data ready: $dest ($([math]::Round($item.Length / 1MB, 1)) MB)"
