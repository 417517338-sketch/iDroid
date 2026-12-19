#!/usr/bin/env bash
# Publishes what b103 is: the package, the patch against upstream v0.9, and the documents.
#
# The patch is the source patch (dist/ holds the binary artifacts, which are not in it);
# the package and the documents are copied to the output directory and to the server.
# The server's index.html names every file, so a file that is renamed has to have its link
# changed with it (docs/index.html).
set -euo pipefail
W=${WORK:-/workspace/work}
R=${REPO:-$W/idroid}
OUT=${OUT:-/workspace/output}
SRV=${SRV:-root@123.56.70.91}
DEST=${DEST:-/var/www/manzhouli-20261019/frontend/dist/iDroid-Duo}
KEY=${KEY:-$W/id_ed25519}
SCP="scp -i $KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes"
BASE=aece28c

mkdir -p "$OUT"
cd "$R"

echo "== the patch (the source, without dist/)"
git format-patch --stdout "$BASE"..HEAD -- . ':(exclude)dist' > "$OUT/idroid-duo-v0.9-min-b103.patch"

echo "== the package and the documents"
cp build/apk/IDuo-v0.8-b103.apk "$OUT/IDuo-v0.8-b103.apk"
cp build/apk/IDuo-v0.8-b103.apk "$OUT/IDuo-latest.apk"
cp docs/交接_b103.md "$OUT/交接_b103.md"
cp docs/评估_上游v0.11.0.md "$OUT/评估_上游v0.11.0.md"
cp docs/iDroid-Duo适配说明.md "$OUT/iDroid-Duo适配说明.md"
cp docs/index.html "$OUT/index.html"
cp tools/check_modes.py "$OUT/check_modes.py"
cp tools/whoimage.py "$OUT/whoimage.py"
cp tools/logdis.py "$OUT/logdis.py"
cp tools/dis.py "$OUT/dis.py"
cp tools/fatalstr.py "$OUT/fatalstr.py"
cp scripts/duo/build103.sh "$OUT/build103.sh"
cp scripts/duo/check103.sh "$OUT/check103.sh"
cp scripts/duo/gpu-base-11.sh "$OUT/gpu-base-11.sh"

echo "== to the server"
$SCP "$OUT/IDuo-latest.apk" "$OUT/IDuo-v0.8-b103.apk" "$OUT/idroid-duo-v0.9-min-b103.patch" \
     "$OUT/交接_b103.md" "$OUT/评估_上游v0.11.0.md" "$OUT/iDroid-Duo适配说明.md" "$OUT/index.html" \
     "$OUT/check_modes.py" "$OUT/whoimage.py" "$OUT/logdis.py" "$OUT/dis.py" "$OUT/fatalstr.py" \
     "$OUT/build103.sh" "$OUT/check103.sh" "$OUT/gpu-base-11.sh" "$SRV:$DEST/"

echo "== every file's state"
for f in IDuo-latest.apk IDuo-v0.8-b103.apk idroid-duo-v0.9-min-b103.patch 交接_b103.md \
         评估_上游v0.11.0.md iDroid-Duo适配说明.md index.html check_modes.py whoimage.py \
         logdis.py dis.py fatalstr.py build103.sh check103.sh gpu-base-11.sh; do
  printf '%-34s ' "$f"
  curl -sI --max-time 60 "https://www.chsrus.com/iDroid-Duo/$f" | awk 'NR==1{printf "%s ", $2} tolower($1)=="content-length:"{gsub("\r",""); printf "%s\n", $2}'
done
md5sum "$OUT/IDuo-v0.8-b103.apk" "$OUT/idroid-duo-v0.9-min-b103.patch"