#!/bin/bash
# Before the lender starts: a key for this boot, and an environment file that keeps the carveout OFF for the
# model until the lender is up (start-post.sh turns it on). A model started without a working lender then
# simply runs without the carveout instead of failing to load.
set -euo pipefail
dir=$XDG_RUNTIME_DIR/n1x-lender
umask 077
[ -s "$dir/key" ] || head -c 24 /dev/urandom | base64 | tr -d '/+=' > "$dir/key"
echo "TF_CUDA_CARVEOUT=0" > "$dir/carveout.env"
