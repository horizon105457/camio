#!/bin/sh
# Run from a clean unixfd directory with the verified upstream archive.
set -eu
export LC_ALL=C
[ "$#" -eq 1 ] && [ -f "$1" ] || {
    echo "Usage: sh prepare.sh /path/to/gst-plugins-bad-1.24.2.tar.xz" >&2
    exit 2
}
# Re-extract the pristine files before applying patches on a BitBake retry.
tar -xJf "$1" --strip-components=1 \
    gst-plugins-bad-1.24.2/gst/unixfd gst-plugins-bad-1.24.2/COPYING
for delta in [0-9]*.patch; do
    patch --batch --forward --fuzz=0 -p1 < "$delta"
done
