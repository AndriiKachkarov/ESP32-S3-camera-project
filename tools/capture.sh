#!/bin/zsh

set -euo pipefail

project_dir="${0:A:h:h}"
camera_host="${CAMERA_HOST:-esp32cam.local}"
output_dir="${project_dir}/captures"
timestamp="$(date '+%Y-%m-%d_%H-%M-%S')"
output_file="${output_dir}/capture-${timestamp}.jpg"

mkdir -p "$output_dir"

curl --fail --silent --show-error \
    --connect-timeout 3 \
    --max-time 60 \
    "http://${camera_host}/capture?t=${timestamp}" \
    --output "$output_file"

if ! file "$output_file" | grep -q 'JPEG image data'; then
    rm -f "$output_file"
    print -u2 "ERROR: camera returned a non-JPEG response"
    exit 1
fi

print "Saved: ${output_file}"
file "$output_file"
