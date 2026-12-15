#!/bin/sh
# Build the studio and zip it for an itch.io HTML upload.
# index.html sits at the root of the zip. The embed needs SharedArrayBuffer
# support turned on, which itch sets from the project's embed options.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"

if [ ! -f public/studio.wasm ] || [ ! -f public/studio.js ] || [ ! -f public/studio.worker.js ]; then
  echo "The in-browser tools are missing. Build them with ../wasm/build.sh, then run this again." >&2
  exit 1
fi

npm run build
rm -f dist/_sample.mp4
mkdir -p release
rm -f release/stv-studio.zip
(
  cd dist
  zip -r -X ../release/stv-studio.zip .
)

echo "Wrote $ROOT/release/stv-studio.zip"
echo "Upload that zip to itch as an HTML project. In the embed options, turn on SharedArrayBuffer support."
