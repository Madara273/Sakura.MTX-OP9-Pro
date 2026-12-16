#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

pack_script=$1
image_dir=$(dirname "$2")
shift 2
workspace=${BUILD_WORKSPACE_DIRECTORY:?Run with bazel run}
destdir=$workspace/out/lemonadep/dist

case "$#:${1:-}" in
    0:) ;;
    1:--destdir=*) destdir=${1#--destdir=} ;;
    2:--destdir) destdir=$2 ;;
    *) echo 'Usage: tools/bazel run //common:kernel_lemonadep_dist [-- --destdir DIRECTORY]' >&2; exit 2 ;;
esac
[[ -n "$destdir" ]] || { echo 'The destination directory must not be empty.' >&2; exit 2; }
if [[ "$destdir" != /* ]]; then
    destdir=${BUILD_WORKING_DIRECTORY:-$workspace}/$destdir
fi

mkdir -p "$destdir"
install -m644 "$image_dir/Image" "$image_dir/dtb.img" "$image_dir/dtbo.img" "$destdir/"
archive=$destdir/Sakura-$(date '+%Y%m%d-%H%M').zip
ANYKERNEL_WORK=${ANYKERNEL_WORK:-$workspace/out/lemonadep/anykernel} \
    "$pack_script" "$destdir" "$archive" --original-template
printf 'AnyKernel3 ZIP: %s\n' "$archive"
