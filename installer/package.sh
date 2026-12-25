#!/bin/bash
# 用法:installer/package.sh <版本> <建置資料夾> <輸出資料夾>
# 產生安裝檔與免安裝 zip(需要 makensis 與 python3)。
set -euo pipefail
version=$1 build=$(realpath "$2")
root=$(realpath "$(dirname "$0")/..")
mkdir -p "$3"
out=$(realpath "$3")
[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "版本格式需為 1.2.3" >&2; exit 1; }

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/PDFReader/licenses"
cp "$build/PDFReader.exe" "$build/pdfium.dll" "$root/README.md" "$stage/PDFReader/"
cp "$build/_deps/pdfium-src/LICENSE" "$stage/PDFReader/licenses/pdfium.txt"
cp "$build/_deps/pdfium-src/licenses/"* "$stage/PDFReader/licenses/"

python3 -c 'import shutil, sys; shutil.make_archive(sys.argv[1], "zip", sys.argv[2], "PDFReader")' \
  "$out/PDFReader-$version-win-x64" "$stage"
makensis -V2 -INPUTCHARSET UTF8 "-DVERSION=$version" "-DDIST=$stage/PDFReader" \
  "-DOUT=$out/PDFReader-Setup-$version.exe" "$root/installer/installer.nsi"
