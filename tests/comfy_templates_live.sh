#!/usr/bin/env bash
# Converts every current ComfyUI template (Comfy-Org/workflow_templates) with a live ComfyUI server's /object_info, so that changes in the
# front end or the templates that break conversion are found early. Templates whose node types the server does not have are listed as
# skipped; every other template must parse and convert. Not part of run_host_tests.sh because it needs a running server and the network.
# Needs curl and g++. Usage: tests/comfy_templates_live.sh [--server URL] [--templates URL]
#   --server URL    the ComfyUI server (default: $COMFYUI_SERVER, or http://127.0.0.1:8188)
#   --templates URL base of the template repository (default: $COMFYUI_TEMPLATES_URL, or Comfy-Org/workflow_templates main)
set -euo pipefail
cd "$(dirname "$0")/.."

server=${COMFYUI_SERVER:-http://127.0.0.1:8188}
templates=${COMFYUI_TEMPLATES_URL:-https://raw.githubusercontent.com/Comfy-Org/workflow_templates/main}
while [ $# -gt 0 ]; do
  case "$1" in
    --server) [ $# -ge 2 ] || { echo "usage: $0 [--server URL] [--templates URL]" >&2; exit 2; }; server=$2; shift 2 ;;
    --templates) [ $# -ge 2 ] || { echo "usage: $0 [--server URL] [--templates URL]" >&2; exit 2; }; templates=$2; shift 2 ;;
    -h|--help) sed -n '2,9p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1 (usage: $0 [--server URL] [--templates URL])" >&2; exit 2 ;;
  esac
done
server=${server%/}
templates=${templates%/}
if ! command -v curl >/dev/null; then echo "This test needs curl." >&2; exit 2; fi
if ! command -v g++ >/dev/null; then echo "This test needs g++." >&2; exit 2; fi

work=${TMPDIR:-/tmp}/tcos-comfy-templates-live
mkdir -p "$work/tpl"
tool=$work/ComfyTemplatesLive
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I src -Wall -Wextra -Wno-unused-parameter \
  tests/ComfyTemplatesLive.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp src/Ai/ComfyUI.cpp src/Ai/Value.cpp src/Script/Number.cpp src/Math/FloatMath.cpp \
  -o "$tool" || exit 1

echo "Fetching /object_info from $server"
curl -fsSL --connect-timeout 15 --max-time 120 "$server/object_info" -o "$work/object_info.json" || {
  echo "Could not fetch $server/object_info. Is ComfyUI running?" >&2; exit 2; }
echo "Fetching the template index from $templates"
curl -fsSL --connect-timeout 15 --max-time 120 "$templates/templates/index.json" -o "$work/index.json" || {
  echo "Could not fetch $templates/templates/index.json." >&2; exit 2; }
"$tool" list "$work/index.json" > "$work/names.txt"
count=$(wc -l < "$work/names.txt" | tr -d ' ')
if [ "$count" -eq 0 ]; then echo "The template index has no templates." >&2; exit 2; fi
echo "Downloading $count templates into $work/tpl"

export TEMPLATES_URL=$templates TPL_DIR=$work/tpl
fetch_one() {
  local name=$1
  if ! curl -fsSL --retry 2 --connect-timeout 15 --max-time 120 "$TEMPLATES_URL/templates/$name.json" -o "$TPL_DIR/$name.json.part"; then
    rm -f "$TPL_DIR/$name.json.part"
    echo "Could not download template $name" >&2
    return 1
  fi
  mv "$TPL_DIR/$name.json.part" "$TPL_DIR/$name.json"
}
export -f fetch_one
if ! xargs -P 8 -n 1 bash -c 'fetch_one "$1"' _ < "$work/names.txt"; then
  echo "Some templates could not be downloaded." >&2; exit 2
fi

"$tool" check "$work/index.json" "$work/object_info.json" "$work/tpl"
