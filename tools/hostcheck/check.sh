#!/usr/bin/env bash
# Host (Linux) syntax/type check of the PDFbin sources against the Win32/D2D/DWrite/D3D11 stub
# in tools/hostcheck/win.  NOT part of the Windows build; src/PDFbin.vcxproj never sees this.
# Usage: bash tools/hostcheck/check.sh [path-to-PDFbin-root]
# Exit status: number of failed TUs + strong duplicate symbols + unresolved non-engine pdfbin:: refs.
set -u
ROOT="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
STUB="$ROOT/tools/hostcheck/win"
OUT="${TMPDIR:-/tmp}/pdfbin-hostcheck"; mkdir -p "$OUT"
TUS="util ui/graphics ui/ui ui/icon ui/svg_shapes ui/svg_geometry ui/theme ui/catalog ui/menus page_cache shell shell_draw shell_page shell_views shell_cmds shell_select main core/geom/geom core/geom/place core/text/text_page core/text/field_edit core/model/page_attributes core/settings core/app_settings core/layout/page_layout core/find/find_matches core/app_log"
ok=0; fail=0
for f in $TUS; do
  n=$(echo "$f" | tr '/' '_')
  if g++ -std=c++20 -Wall -Wextra -c -I "$STUB" -I "$ROOT/src" -o "$OUT/$n.o" "$ROOT/src/$f.cpp" 2> "$OUT/$n.log"; then
    ok=$((ok+1))
  else
    fail=$((fail+1)); echo "FAIL $f"; grep -E "error" "$OUT/$n.log" | head -5
  fi
  w=$(grep "warning" "$OUT/$n.log" | grep -vc "missing-field-initializers\|hostcheck/win")
  [ "$w" != "0" ] && { echo "  $f warnings: $w"; grep "warning" "$OUT/$n.log" | grep -v "missing-field-initializers\|hostcheck/win" | head -3; }
done
echo "compiled ok=$ok fail=$fail"
# Engine write half: needs the real MuPDF headers. They are vendored in-tree
# (third_party/mupdf/include), which is the default (build 62); MUPDF_INCLUDE
# overrides for a standalone MuPDF checkout. Without headers the engine TUs skip.
ENG="document save edit create pages_import dedupe labels extract outline_edit xmp attachments review redact_sign edit_content export"
MUPDF="${MUPDF_INCLUDE:-$ROOT/third_party/mupdf/include}"
if [ -d "$MUPDF" ]; then
  eok=0; efail=0
  for f in $ENG; do
    if g++ -std=c++20 -fsyntax-only -Wall -Wextra -Wno-unused-parameter -I "$STUB" -I "$ROOT/src" -I "$MUPDF" "$ROOT/src/engine/$f.cpp" 2> "$OUT/engine_$f.log"; then
      eok=$((eok+1))
    else
      efail=$((efail+1)); echo "FAIL engine/$f"; grep -E "error" "$OUT/engine_$f.log" | head -5
    fi
  done
  echo "engine compiled ok=$eok fail=$efail (MuPDF: $MUPDF)"
  fail=$((fail+efail))
else
  echo "engine skipped (no MuPDF headers at $MUPDF; set MUPDF_INCLUDE)"
fi
objs=("$OUT"/*.o)
# duplicate-symbol audit on raw mangled names (strong T only; W/V are inline/template instantiations)
d=$(nm --defined-only "${objs[@]}" | awk '$2=="T"{print $3}' | sort | uniq -d | wc -l)
echo "strong duplicate symbols: $d"
[ "$d" != "0" ] && nm --defined-only "${objs[@]}" | awk '$2=="T"{print $3}' | sort | uniq -d | c++filt | head
# unresolved pdfbin:: references.  engine/document.cpp needs the real MuPDF headers and is not in
# the set, so pdfbin::Document::*, pdfbin::mupdf::* and pdfbin::applyEngineOptions are expected.
# core/crash_handler.cpp is likewise not in the host set (DbgHelp/TlHelp32 only exist on Windows),
# so pdfbin::crash::* references from main/shell are expected too.  src/webview2.cpp is not in the
# host set either (real COM only), so pdfbin::wv::* references are expected too (build 62).
nm -u "${objs[@]}" | awk '{print $2}' | grep "^_ZN6pdfbin" | sort -u > "$OUT/undef.txt"
nm --defined-only "${objs[@]}" | awk '{print $3}' | grep "^_ZN6pdfbin" | sort -u > "$OUT/def.txt"
other=$(comm -23 "$OUT/undef.txt" "$OUT/def.txt" | c++filt | grep -vc "pdfbin::Document::\|pdfbin::mupdf::\|pdfbin::applyEngineOptions\|pdfbin::crash::\|pdfbin::wv::")
echo "unresolved non-engine pdfbin:: refs: $other"
[ "$other" != "0" ] && comm -23 "$OUT/undef.txt" "$OUT/def.txt" | c++filt | grep -v "pdfbin::Document::\|pdfbin::mupdf::\|pdfbin::applyEngineOptions\|pdfbin::crash::\|pdfbin::wv::" | head -20
exit $((fail + d + other))
