#!/bin/bash
# Once the lender's socket answers: tell the model container to borrow from it.
set -euo pipefail
dir=$XDG_RUNTIME_DIR/n1x-lender
for _ in $(seq 1 50); do [ -S "$dir/lender.sock" ] && break; sleep 0.1; done
[ -S "$dir/lender.sock" ] || exit 1
umask 077
cat > "$dir/carveout.env.new" <<ENV
TF_CUDA_CARVEOUT=1
TF_CUDA_CARVEOUT_SOURCE=daemon
TF_CUDA_CARVEOUT_SOCKET=/run/n1x-lender/lender.sock
TF_CUDA_CARVEOUT_KEY_FILE=/run/n1x-lender/key
TF_CUDA_CARVEOUT_MIB=${N1X_LENDER_MAX_MIB:-3072}
ENV
mv "$dir/carveout.env.new" "$dir/carveout.env"
