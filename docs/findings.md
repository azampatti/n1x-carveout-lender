# Findings

What was tried on the way to the lender, with the evidence for each. One machine: MSI Prestige N16 Flip AI+
(NVIDIA N1X, 64 GB), BIOS G2621NMS.111, Omarchy with `linux-omarchy` 7.3.6 (4 KiB pages), NVIDIA open driver
620.73.04, 8-9 December 2026.

## Where the memory goes

| | Size |
|---|---|
| Installed RAM | 64 GiB |
| `MemTotal` | 57.5 GiB |
| Left out of the firmware memory map | 0.36 GiB |
| Page metadata (`struct page`, 4 KiB pages) | about 1.0 GiB |
| Reserved block `0x1fd000000`-`0x2ffffffff` | 4 GiB + 48 MiB |
| Other firmware and kernel reservations | about 1.2 GiB |

The reserved block is `NOMAP` in the kernel's memblock table and has no sub-entries in `/proc/iomem`. The
driver names it: `NV2080_CTRL_CMD_FB_GET_CARVEOUT_REGION_INFO` reports a display region at `0x200000000` of
4,096 MiB and a UEFI region at `0x1fd000000` of 48 MiB.

## The firmware will not go below 4 GiB

`EXPOSED_DISP_FRM-4b086294-0740-4f71-a7b5-85a329c7ec5f` holds the reservation in MiB in its first four data
bytes. N1X laptops ship with tens of GiB there; Omarchy's `omarchy-apply-n1x-gpu-memory` sets 4,096.

Writing 2,048 (other bytes unchanged) was accepted and kept across a reboot. The memory map and `MemTotal` were
identical afterwards. One field of `DISP_FRM_STATUS` (offset 0x14 of the efivarfs file) changed from 1 to 2;
its meaning is not known. The variable was put back to 4,096.

Reading: this firmware has a 4 GiB floor. That is an inference from one BIOS version. Another vendor's firmware
ignoring the variable in a different way is reported in omarchy issue 18633.

## A 64 KiB-page kernel

Not attempted. Omarchy ships no 64 KiB aarch64 kernel; its build notes cite NVIDIA
open-gpu-kernel-modules issue 1269 (GPU mappings of 4 GiB or more fault on 64 KiB kernels with drivers from
590.44.01), which was closed as fixed in 620.85.02. The gain would be about 1 GiB of page metadata on 64 GB,
against larger GPU page-table storage on a 64 KiB kernel (see
[dgx-spark-memory-saver](https://github.com/christopherowen/dgx-spark-memory-saver)) and coarser memory use on
a desktop.

## The DRM dumb-buffer route is closed on current drivers

TensorFold's default carveout source maps a DRM dumb buffer and registers it with CUDA.

- `DRM_IOCTL_MODE_CREATE_DUMB` on the NVIDIA card succeeds up to 3,584 MiB with the panel on; 3,840 MiB is
  refused, and the kernel log names `memmgrAllocScanoutCarveoutRegionResources_GB10B`. Every page reads and
  writes from the CPU, and free system memory does not drop. (`tools/carve_probe.c`)
- `cuMemHostRegister` on that mapping returns `CUDA_ERROR_INVALID_VALUE` for every flag combination, the two
  TensorFold tries included. Ordinary memory registers fine in the same program.
- Tracing `follow_pfnmap_start` shows why: the driver's `os_lookup_user_io_memory` is reached, finds the first
  page, and stops. Each attempt made exactly one lookup inside `get_io_ptes` where a success makes one per page.
  The only exit at that point in the source is the check "page-backed PFNs cannot be retained safely by the I/O
  memory path". That check is absent in 580.178.04 (where TensorFold's documentation measured this route
  working) and present in 595.112.07 and 620.x.

The probes on the NVIDIA module itself failed to attach, so the conclusion rests on the lookup counts and the
source, not on a captured return code.

## The heap route works, display on

RM hands out display-type system memory from the same heap, and an exported allocation imports into CUDA
(`tools/heap_probe.c`, using spark-attic's shim built unmodified for 620.73.04):

| Size | Allocation | Import and map | Every 32-bit word written and read, two patterns |
|---|---|---|---|
| 64 MiB to 3,584 MiB | ok | ok | pass |
| 3,840 MiB | refused, out of memory | | |

RM granted 2 MiB GPU pages. No root was needed.

## Why the screen froze, and the fix

Allocating took 0.36 s for 64 MiB, 5.6 s for 1 GiB and 16.8 s for 3 GiB, and the display stalled for as long.
In the driver source, `_sysmemScrubScanoutCarveout` zeroes the block with a CPU `memset` through a kernel
mapping whose cache mode is the one the caller asked for, while the GPU lock is held. spark-attic's shim asks
for `NVOS32_ATTR_COHERENCY_UNCACHED`.

Asking for `WRITE_COMBINE` (or `CACHED`) instead: 512 MiB in 0.03 s, 3 GiB in 0.13 s. To check the memory
still arrives zeroed, a slice was filled with ones from the GPU, released, borrowed again and read back from the
GPU: zero nonzero words in 3 GiB. `WRITE_COMBINE` was kept as the more conservative of the two.

## Fragmentation

`heap-free` with the panel (2880x1800) and an HDMI monitor (1080p at 120 Hz) attached, nothing lent:

```
display carveout 4096 MiB: free 3868 MiB (largest single block 3074 MiB), in use 228 MiB
```

Earlier, panel only, a single 3,584 MiB block could be had. The display's allocations sit inside the heap, so
the largest single block depends on what is attached, and 3,072 MiB was only just available here. Lending
several blocks would reach the remaining 800 MiB, but the dispram protocol and TensorFold's client take one.

## Speed and model results

In the README. Two things worth knowing when reproducing them:

- The first requests after a model load run at half speed or less with or without the carveout. Compare warmed
  repeats only.
- A single short prompt gave different replies between two runs of the same configuration at temperature 0,
  so reply equality between on and off is evidence only for the first run after a load.

## A start-up freeze that is not the lender

Starting a large model still freezes the screen for 2-3 seconds on this machine. The lender's allocation in
those starts took 0.11-0.16 s. The model tool asks the kernel to drop tens of GiB of file cache from the user's
cgroup just before a start (`memory.reclaim`), and that is the suspected cause. It was not timed in isolation.
