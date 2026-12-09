#!/bin/bash
# Run just before a model starts (ExecStartPre in its 10-carveout.conf drop-in): writes carveout.env for it.
# The engine stops its load when the lender cannot grant the whole size asked for, and the largest block the
# display leaves free changes with the monitors attached, so the size asked for is measured here, at start:
# the largest free block, capped at the lender's limit. Too little free, or no lender: the carveout is off
# and the model loads as it would without it.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
dir=$XDG_RUNTIME_DIR/n1x-lender
max=${N1X_LENDER_MAX_MIB:-3072}
min=${N1X_LENDER_MIN_MIB:-512}
off() { echo "TF_CUDA_CARVEOUT=0" > "$dir/carveout.env"; echo "n1x-lender: carveout off for this start: $1" >&2; exit 0; }
mkdir -p -m 700 "$dir"; umask 077
[ -S "$dir/lender.sock" ] || off "the lender is not running"
largest=$("$here/heap-free" "$here/rmshim-n1x.so" 2>/dev/null | sed -n 's/^largest_mib=//p')
[ -n "$largest" ] || off "the free display memory could not be measured"
mib=$(( largest < max ? largest : max )); mib=$(( mib / 2 * 2 ))
[ "$mib" -ge "$min" ] || off "only $largest MiB free in one block"
cat > "$dir/carveout.env.new" <<ENV
TF_CUDA_CARVEOUT=1
TF_CUDA_CARVEOUT_SOURCE=daemon
TF_CUDA_CARVEOUT_SOCKET=/run/n1x-lender/lender.sock
TF_CUDA_CARVEOUT_KEY_FILE=/run/n1x-lender/key
TF_CUDA_CARVEOUT_MIB=$mib
ENV
mv "$dir/carveout.env.new" "$dir/carveout.env"
echo "n1x-lender: this start asks for $mib MiB (largest free block $largest MiB)" >&2
