#!/bin/bash
# Rebuilds n1x-lender and its driver shim for the NVIDIA driver that is running now.
# The shim is tied to one exact driver version; run this after a driver update.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
v=$(grep -o -E '[0-9]+\.[0-9]+(\.[0-9]+)+' /proc/driver/nvidia/version | head -n1)
nv="$here/cache/$v"
if [ ! -d "$nv/.git" ]; then
  mkdir -p "$here/cache"; rm -rf "$nv.part"
  git clone -q --depth 1 --branch "$v" https://github.com/NVIDIA/open-gpu-kernel-modules.git "$nv.part"
  mv "$nv.part" "$nv"
fi
inc=(-isystem "$nv/src/common/sdk/nvidia/inc" -isystem "$nv/kernel-open/common/inc" -isystem "$nv/src/nvidia/arch/nvalloc/unix/include")
printf '#include "ctrl/ctrl2080/ctrl2080fb.h"\nenum { p = NV2080_CTRL_FB_GET_CARVEOUT_REGION_CARVEOUT_TYPE_DISPLAY_FRM_RESERVED };\n' > "$here/.probe.c"
if gcc -std=gnu11 "${inc[@]}" -c -o /dev/null "$here/.probe.c" 2>/dev/null; then has=1; else has=0; fi; rm -f "$here/.probe.c"
# WRITE_COMBINE: the driver clears a lent block through this CPU mapping; UNCACHED takes 17 s for 3 GiB and stalls the display.
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -shared -fvisibility=hidden -DATTIC_DRIVER="\"$v\"" \
  -DATTIC_HAS_DISPLAY_FRM_RESERVED=$has -DATTIC_COHERENCY=NVOS32_ATTR_COHERENCY_WRITE_COMBINE \
  -I"$here/attic-src" "${inc[@]}" -o "$here/rmshim-n1x.so.new" "$here/attic-src/rmshim.c"
mv "$here/rmshim-n1x.so.new" "$here/rmshim-n1x.so"
gcc -std=gnu11 -O2 -Wall -Wextra -o "$here/n1x-lender" "$here/n1x-lender.c" "$here/attic-src/proto.c" -ldl
gcc -std=gnu11 -O2 -Wall -o "$here/heap-free" "$here/heap-free.c" -ldl
echo "built n1x-lender and its shim for driver $v"
