#!/bin/sh
# Render the voice clips for navclient with espeak-ng (apt install espeak-ng).
#
#   mkvoice.sh OUTDIR [espeak voice, default en-gb]
#
# The clip names and texts are the voice_clips table in guide.c; translate
# that table (or pass VOICE_TABLE=file with "name<TAB>text" lines) and give
# another espeak voice for another language. Output: OUTDIR/<name>.wav,
# 11025 Hz, 16 bit, mono, silence trimmed, about 1 MB in total.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: mkvoice.sh OUTDIR [voice]}
VOICE=${2:-en-gb}
mkdir -p "$OUT"
python3 - "$HERE/guide.c" "$OUT" "$VOICE" "${VOICE_TABLE:-}" <<'PY'
import re, subprocess, sys, wave, struct, os, tempfile
src, out, voice, table = sys.argv[1:5]
if table:
    clips = [l.rstrip("\n").split("\t", 1) for l in open(table, encoding="utf-8") if "\t" in l]
else:
    text = open(src, encoding="utf-8").read()
    body = text[text.index("voice_clips[][2]"):]
    body = body[:body.index("{ NULL")]
    clips = re.findall(r'\{\s*"([^"]+)",\s*"([^"]+)"\s*\}', body)
total = 0
for name, phrase in clips:
    tmp = tempfile.mktemp(suffix=".wav")
    subprocess.run(["espeak-ng", "-v", voice, "-s", "155", "-w", tmp, phrase], check=True)
    w = wave.open(tmp); rate = w.getframerate(); n = w.getnframes()
    s = list(struct.unpack("<%dh" % n, w.readframes(n))); w.close(); os.unlink(tmp)
    # trim silence, keep 15 ms at both ends
    lo = next((i for i, v in enumerate(s) if abs(v) > 300), 0)
    hi = len(s) - next((i for i, v in enumerate(reversed(s)) if abs(v) > 300), 0)
    pad = rate * 15 // 1000
    s = s[max(0, lo - pad):min(len(s), hi + pad)]
    if rate == 22050:                      # halve the sample rate
        s = [(s[i] + s[i + 1]) // 2 for i in range(0, len(s) - 1, 2)]; rate = 11025
    o = wave.open(os.path.join(out, name + ".wav"), "wb")
    o.setnchannels(1); o.setsampwidth(2); o.setframerate(rate)
    o.writeframes(struct.pack("<%dh" % len(s), *s)); o.close()
    total += len(s) * 2
print(f"voice: {len(clips)} clips, {total // 1024} KB, {rate} Hz, voice {voice} -> {out}")
PY
