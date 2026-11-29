#!/bin/sh
# Fetch stb_image.h (public domain / MIT single-file PNG and JPEG decoder by
# Sean Barrett) at a pinned revision into Devkit/lib/stb. Not committed; the
# navclient target calls this when it is missing.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REV=${STB_REV:-6b5799bae8a1fe3792691ef4b72ae26434c3e799}
mkdir -p "$HERE/stb"
if [ ! -s "$HERE/stb/stb_image.h" ]; then
  curl -sSfL -o "$HERE/stb/stb_image.h" "https://raw.githubusercontent.com/nothings/stb/$REV/stb_image.h"
  echo "fetched stb_image.h ($REV)"
fi
