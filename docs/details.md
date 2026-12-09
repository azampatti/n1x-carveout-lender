# Details: results, how it works, limits

**Use the display memory an NVIDIA N1X laptop reserves, as KV-cache memory for a local model.**

N1X laptops (the RTX Spark laptops built on the same chip family as the DGX Spark's GB10) set aside a block of
RAM for the display. On Linux the firmware can be told to shrink it, but on the machine this was developed on it
will not go below 4 GiB, and a laptop panel uses about 0.2 GiB of that. The rest is outside the kernel's system
RAM: `MemTotal` and `MemAvailable` never count it.

The idea and most of the mechanism come from [spark-attic](https://github.com/bertholomus/spark-attic) by
bertholomus, which lends the same reservation on headless GB10 boxes. This project carries that approach over
to N1X laptops, where a display is always on.

`n1x-lender` is a small user-level daemon that lends the unused part to CUDA programs. An inference engine that
speaks the lending protocol (TensorFold's `daemon` carveout source) puts its KV cache there, and the same amount
of ordinary RAM stays free. It works **with the display on**, needs **no root**, no kernel module and no
firmware change, and the memory goes back when the engine exits.

> **Status: one machine, a few days.** Everything here was measured on a single MSI Prestige N16 (64 GB) in
> December 2026. Treat it as a working experiment with its receipts, not a supported product. See
> [Limits](#limits) before you rely on it.

## What you get

Measured on the test machine (64 GB, panel at 2880x1800, NVIDIA open driver 620.73.04, 4 KiB-page kernel):

| | |
|---|---|
| Reservation reported by the driver | 4,096 MiB display + 48 MiB UEFI |
| In use by the display, panel only | under 512 MiB |
| In use by the display, panel + HDMI 1080p at 120 Hz | 228 MiB |
| Lent to the engine | 3,072 MiB (the default cap) |
| Time for the driver to hand over 3 GiB | about 0.13 s |
| Ordinary RAM left free after a model load | about 2.75 GiB more than without it |

With Qwen4-35B-A3B on a patched TensorFold (FP8 KV cache, 14.82 KiB per token), 3,072 MiB holds the keys and
values of all 10 attention layers for one stream at a 262K-token window. At a 192K window the whole attention
cache of the first stream fits (2,588 MiB).

Speed of the lent memory against ordinary GPU memory, 3 GiB slice (`../tools/lend_bench.c`):

| Test | Lent | Ordinary |
|---|---|---|
| Kernel read, one pass over 1.5 GiB | 270 GB/s | 267 GB/s |
| Kernel reread, 8 MiB x 200 | 2,077 GB/s | 2,073 GB/s |
| GPU fill | 142-164 GB/s | 147-163 GB/s |
| `cuMemcpyDtoD` into or out of the slice | 32 GB/s | 127 GB/s |

Model-level checks with the carveout on against off: a 111K-token prompt gave the same correct reply in the same
time (33.0 s against 32.5 s), and warmed decode speed was level (105 / 160 / 80 tok/s on against 108 / 178 / 83
off, three prompts, four repeats each).

## Requirements

- An NVIDIA N1X laptop running Linux with the NVIDIA **open** kernel modules loaded. Developed on driver
  620.73.04; the shim is rebuilt for whatever driver is running.
- `gcc` and `git` (the build fetches NVIDIA's open-gpu-kernel-modules headers at your driver's exact tag).
- systemd user services.
- An engine that can borrow: TensorFold with its `daemon` carveout source **and** carveout support for the
  model family you run. See [docs/tensorfold.md](tensorfold.md).

It may also work on a GB10 box (DGX Spark and its relatives), where
[spark-attic](https://github.com/bertholomus/spark-attic) is the tested choice for headless use. That was not
tried here.

## Install

```sh
git clone https://github.com/azampatti/n1x-carveout-lender
cd n1x-carveout-lender
./install.sh
```

The installer copies the sources to `~/.local/lib/n1x-lender`, builds the lender and its driver shim there,
installs and starts `n1x-lender.service` for your user, and prints how much of the reservation is free:

```
display carveout 4096 MiB: free 3868 MiB (largest single block 3074 MiB), in use 228 MiB
```

Then point your engine at it: [docs/tensorfold.md](tensorfold.md).

**After every NVIDIA driver update**, run `~/.local/lib/n1x-lender/build.sh` and restart the service. The shim
is tied to one exact driver version and the driver refuses any other. Until you do, the lender does not start,
and a model set up as described in the docs loads without the carveout.

To remove it: `systemctl --user disable --now n1x-lender.service`, then delete
`~/.config/systemd/user/n1x-lender.service` and `~/.local/lib/n1x-lender`.

## How it works

1. **The reservation.** The firmware variable `EXPOSED_DISP_FRM` sizes a block of RAM for the display
   (first four data bytes, in MiB). The kernel sees it as a reserved, unmapped region; the NVIDIA driver's
   resource manager (RM) runs a heap over it for scanout surfaces.
2. **Borrowing.** The lender asks RM for display-type ("ISO") system memory, which RM takes from that heap,
   and exports the allocation as a file descriptor. That is spark-attic's "heap mode", and the shim that does
   it is spark-attic's, with one change (below).
3. **Handing it over.** A client connects to a Unix `SOCK_SEQPACKET` socket, sends
   `{"key": ..., "op": "alloc", "size": N}`, and gets `{"ok": true, "size": N}` with the descriptor beside it.
   This is the protocol of KindlingAI's dispramd and of spark-attic's atticd, so clients written for either
   work unchanged.
4. **Mapping.** The client imports the descriptor with `cuMemImportFromShareableHandle` and maps it with
   `cuMemMap`. From then on it is ordinary device memory to CUDA kernels.
5. **Giving it back.** RM counts every holder. The lender frees its own handle when the client's connection
   closes, and counts the bytes as lent until the client's process is gone.

### What is different from spark-attic

- **It lends beside an active display.** atticd refuses whenever a display is in use, because that case was
  untested on its hardware. This lender instead caps what it lends (`--max-mib`, default 3072) so the display
  keeps the rest.
- **It asks for a write-combined CPU mapping.** RM zeroes a block before handing it out, through a CPU mapping
  with the cache mode the caller asked for, while holding the GPU lock. With spark-attic's `UNCACHED` that took
  5.5 ms per MiB here (16.8 s for 3 GiB) and the screen froze for the duration. With `WRITE_COMBINE` the same
  3 GiB takes about 0.13 s. The memory still arrives zeroed (checked from the GPU after filling a slice with
  ones and borrowing it again). The change is `patches/spark-attic-rmshim-write-combine.patch`.
- **No root, no GB10 check, no installer checks.** It runs as your user; the driver allows these calls to any
  process that can open the GPU's device nodes.
- **Much smaller, and much less careful.** No validation suite, no per-driver sign-off, no status file. If you
  are on a headless GB10, use spark-attic.

## Settings

| Where | Setting | Meaning |
|---|---|---|
| `n1x-lender.service` | `N1X_LENDER_MAX_MIB` (default 3072) | The most the lender will have lent at once |
| environment of `model-env.sh` | `N1X_LENDER_MIN_MIB` (default 512) | Below this much free in one block, a model start leaves the carveout off |
| `n1x-lender` | `--socket`, `--key-file`, `--shim`, `--max-mib` | As named |

`heap-free` prints what is free right now. It takes every free block for an instant and gives it straight
back, so do not run it in a loop.

## Limits

- **One contiguous block per borrower.** The protocol hands out one block, and the display's own allocations
  sit inside the heap. With a panel and an HDMI monitor attached, 3,868 MiB was free but the largest single
  block was 3,074 MiB. `model-env.sh` measures this before each model start and asks for what fits.
- **The display can run short.** Whatever is lent is unavailable to the display until the borrower exits.
  A laptop panel plus a 1080p monitor used 228 MiB; Omarchy's notes on this firmware report 230 MiB with a
  5120x2160 monitor at 120 Hz. Plugging in more or larger monitors while 3 GiB is lent is untested beyond one
  1080p HDMI monitor.
- **Driver updates break it until rebuilt** (see Install).
- **NVIDIA's RM interface is not a stable ABI.** The shim is compiled against the exact driver source, so a
  changed structure fails the build instead of misbehaving, but a change in RM's behaviour would not be caught.
- **`cuMemcpyDtoD` to or from lent memory runs at a quarter of the usual speed.** Kernels are unaffected.
- **Lent memory is not cleared by the lender between borrowers**; RM zeroes it on allocation.
- **Tested on one laptop model, one driver, one kernel (4 KiB pages), a few days.** No soak test.

## What did not work

Recorded so nobody has to repeat it; details in [docs/findings.md](findings.md).

- **Shrinking the reservation in firmware below 4 GiB.** The variable keeps a smaller value; the firmware
  ignores it.
- **TensorFold's default (`drm`) carveout source.** A DRM dumb buffer of up to 3.5 GiB can be created and
  mapped, but CUDA will not register it on current drivers.
- **spark-ram-reclaim and spark-attic as shipped.** Both refuse anything but a GB10, and the first disables
  the scanout allocations a laptop panel needs.
- **A 64 KiB-page kernel.** Not attempted: about 1 GiB at stake on 64 GB, and the driver in use still had a
  known large-mapping bug on 64 KiB pages.

## Credits

Written by [azampatti](https://github.com/azampatti).

This stands on other people's work, and on one project above all:

- **[spark-attic](https://github.com/bertholomus/spark-attic) by bertholomus is where the idea comes from.**
  Lending the display reservation through RM's own heap, exporting it as a descriptor and importing it with
  CUDA's virtual-memory calls is spark-attic's design. The RM shim and the protocol code in `attic-src/` are
  spark-attic v0.1.9's own files (MIT OR Apache-2.0), with one attribute changed in one of them as described
  above. If this is useful to you, spark-attic is the project to thank.
- **Emi Huang** ([coolbho3k](https://github.com/coolbho3k)) first showed that CUDA can use a GB10's display
  memory.
- **Matt Mastracci** ([mmastrac](https://github.com/mmastrac)) of KindlingAI wrote dispram, whose socket
  protocol this speaks.
- **Paweł Pierścionek** ([urtho](https://github.com/urtho)) wrote TensorFold's display carveout, and the
  TensorFold contributors wrote the `daemon` source (PR 2762) and Flash Next's use of it (PR 2763).
- **Marcin Junczys-Dowmunt** and **Jon Taylor** documented the GB10 reclaim route that set this investigation
  off ([spark-ram-reclaim](https://github.com/emjotde/spark-ram-reclaim)).
- **Omarchy** found and documented the `EXPOSED_DISP_FRM` variable for N1X laptops.
- **NVIDIA** publishes the open GPU kernel modules the shim is built from.

## Licence

`MIT OR Apache-2.0`, like spark-attic, whose code `attic-src/` carries with its own copyright and licence
files. The TensorFold patch under `patches/` is a change to Apache-2.0 code and stays under that licence.
This is an independent project, not affiliated with NVIDIA, MSI, TensorFold or spark-attic.
