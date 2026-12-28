#!/bin/sh
# Makes the files of a release from a clean checkout of a tag, submodules included:
#   sh release-build/package.sh <tag> <output folder>
# Needs docker and python3. The executable is built from the source package itself.
set -e
TAG=$1
mkdir -p "$2"
OUT=$(cd "$2" && pwd)
TOP=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
NAME=pal-$TAG
SRC=$WORK/$NAME-src
mkdir -p "$SRC" "$WORK/exe"

# Source package: this tree plus the two libraries that are linked in
git -C "$TOP" archive "$TAG" | tar -x -C "$SRC"
for m in SDL mingw-std-threads; do
  git -C "$TOP/3rd/$m" archive "$(git -C "$TOP" rev-parse "$TAG:3rd/$m")" | tar -x -C "$SRC/3rd/$m"
done
echo "$TAG" > "$SRC/VERSION"
WHEN=$(git -C "$TOP" log -1 --format=%ct "$TAG")
tar --sort=name --mtime="@$WHEN" --owner=0 --group=0 --numeric-owner -C "$WORK" -cf - "$NAME-src" | gzip -n > "$OUT/$NAME-src.tar.gz"

# Executable, from what is in that package
docker build -q -t pal-arpg-build "$SRC/release-build" > /dev/null
docker run --rm -u "$(id -u):$(id -g)" -v "$SRC:/src:ro" -v "$WORK/exe:/out" pal-arpg-build \
  sh /src/release-build/build.sh > "$WORK/build.log" 2>&1 || { tail -20 "$WORK/build.log"; exit 1; }

python3 - "$SRC" "$WORK/exe/sdlpal-arpg.exe" "$OUT/$NAME-win32.zip" "$WHEN" <<'P'
import sys, time, zipfile
src, exe, out, when = sys.argv[1:]
crlf = lambda p, bom=b'': bom + open(p, 'rb').read().replace(b'\r\n', b'\n').replace(b'\n', b'\r\n')
files = [('sdlpal-arpg.exe', open(exe, 'rb').read()),
         ('sdlpal.cfg', crlf(src + '/release-build/sdlpal.cfg.release')),
         ('讀我.txt', crlf(src + '/release-build/讀我.txt', b'\xef\xbb\xbf')),
         ('LICENSE', crlf(src + '/LICENSE')),
         ('THIRD-PARTY-LICENSES.txt', crlf(src + '/release-build/THIRD-PARTY-LICENSES.txt', b'\xef\xbb\xbf'))]
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
    for name, data in files:
        i = zipfile.ZipInfo(name, time.gmtime(int(when))[:6])
        i.compress_type = zipfile.ZIP_DEFLATED
        i.external_attr = 0o644 << 16
        z.writestr(i, data)
P
(cd "$OUT" && sha256sum "$NAME-win32.zip" "$NAME-src.tar.gz")
