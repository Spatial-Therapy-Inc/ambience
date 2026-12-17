#!/usr/bin/env bash
# Host tests for the app's logic (no device, no ESP-IDF needed, except the JSON test, which uses ESP-IDF's cJSON).
set -euo pipefail
cd "$(dirname "$0")"
OUT=$(mktemp -d)
CFLAGS=(-std=c11 -Wall -Wextra -Werror -O1 -I ../main)
# Match ESP-IDF EMBED_FILES symbols so the host tests play the actual firmware clips.
prefix=""
if [ "$(uname)" = Darwin ]; then prefix="_"; fi
for file in ../main/assets/*; do
  name="${prefix}_binary_$(basename "$file" | tr '.-' '__')"
  printf '.globl %s_start, %s_end\n%s_start:\n.incbin "%s"\n%s_end:\n' "$name" "$name" "$name" "$file" "$name"
done > "$OUT/assets.S"
cc "${CFLAGS[@]}" -D_POSIX_C_SOURCE=200809L -o "$OUT/test_builtin" test_builtin.c ../main/builtin.c \
  ../main/library.c ../main/ogg_opus.c "$OUT/assets.S"
"$OUT/test_builtin"
cc "${CFLAGS[@]}" -o "$OUT/test_http_range" test_http_range.c ../main/http_range.c
"$OUT/test_http_range"
cc "${CFLAGS[@]}" -o "$OUT/test_ogg" test_ogg.c ../main/ogg_opus.c
cc "${CFLAGS[@]}" -o "$OUT/test_library" test_library.c ../main/library.c
cc "${CFLAGS[@]}" -o "$OUT/test_session" test_session.c ../main/session.c
"$OUT/test_ogg"
"$OUT/test_library"
"$OUT/test_session"
# The manifest JSON, against ESP-IDF's cJSON (the same one the device uses).
IDF=${IDF_PATH:-$HOME/esp/esp-idf-v5.5.5}
if [ -f "$IDF/components/json/cJSON/cJSON.c" ]; then
  cc "${CFLAGS[@]}" -I "$IDF/components/json/cJSON" -o "$OUT/test_manifest" test_manifest.c ../main/manifest.c \
    ../main/library.c "$IDF/components/json/cJSON/cJSON.c"
  "$OUT/test_manifest"
else
  echo "manifest test skipped: no ESP-IDF cJSON (set IDF_PATH)"
fi
rm -rf "$OUT"
