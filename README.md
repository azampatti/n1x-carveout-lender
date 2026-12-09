# n1x-carveout-lender

**Hand the display memory an NVIDIA N1X machine reserves to TensorFold, as KV-cache memory for a local model.**

## What it is for

- **Hardware:** the NVIDIA N1X chipset. Tested on a laptop (MSI Prestige N16, 64 GB). Not tested on a desktop.
- **System:** [Omarchy](https://omarchy.org) Linux 4.6 or newer, running
  [TensorFold](https://github.com/ashhart/TensorFold) for local models.

The idea comes from [spark-attic](https://github.com/bertholomus/spark-attic) by bertholomus, which does the
same on headless DGX Spark boxes. This project carries it over to N1X machines, where a display is always on.

## The memory

| | Size |
|---|---|
| Installed RAM | 64 GiB |
| Usable by Linux (`MemTotal`) | 57.5 GiB |
| Reserved by the firmware for the display | 4,096 MiB |
| Actually used by the display (panel + a 1080p monitor) | 228 MiB |
| **Lent to TensorFold** | **3,072 MiB** |

Omarchy already shrinks the display reservation to 4 GiB, and the firmware will not go lower. Linux never
counts that block as RAM, and the display uses a small part of it.

Why 3,072 MiB and not more: the engine needs one unbroken block, and the display's own buffers sit inside the
reservation. With an external monitor attached, the largest unbroken block was 3,074 MiB. Lending 3 GiB also
leaves the display 1 GiB, several times what it used.

The memory is lent while a model is loaded and returns when it stops. Nothing is flashed, no root is needed,
and the display stays on.

## What you gain

Qwen4-35B-A3B with an FP8 KV cache costs 14.82 KiB per token, so 3,072 MiB is room for about **212,000
tokens** of KV cache that no longer comes out of ordinary RAM.

| Model | Context | KV cache moved to the lent memory | Roughly |
|---|---|---|---|
| Qwen4-35B-A3B FP8 | 192K | 2,588 MiB | the first stream's whole attention cache, 196,608 tokens |
| Qwen4-35B-A3B NVFP4 | 262K | 3,067 MiB | 212,000 of the first stream's 262,144 tokens |

That much ordinary RAM stays free. You can leave it for the desktop, or spend it on a larger prompt cache: with
the cap removed, the FP8 model's prompt cache grew from 2.0 GiB to 7.2 GiB.

Decode speed and replies were unchanged in testing. Numbers and method are in [docs/details.md](docs/details.md).

## Install

```sh
git clone https://github.com/azampatti/n1x-carveout-lender
cd n1x-carveout-lender
./install.sh
```

Then connect your TensorFold model to it: [docs/tensorfold.md](docs/tensorfold.md).

Or hand this repository to your coding agent: [AGENTS.md](AGENTS.md) tells it how to check your machine,
install the lender and set up your models.

**After every NVIDIA driver update**, run `~/.local/lib/n1x-lender/build.sh` and restart
`n1x-lender.service`. Until you do, models load normally, without the extra memory.

## Good to know

- Your TensorFold build must support the display carveout for your model. For Qwen4 that currently means a
  patched build; see [docs/tensorfold.md](docs/tensorfold.md).
- Tested on one laptop, one driver version (620.73.04), over a few days. See the limits in
  [docs/details.md](docs/details.md).
- What was tried and did not work, with the evidence: [docs/findings.md](docs/findings.md).

## Credits

Written by [azampatti](https://github.com/azampatti).

- **[spark-attic](https://github.com/bertholomus/spark-attic) by bertholomus is where the idea comes from.**
  The driver shim and protocol code in `attic-src/` are spark-attic's own files, with one attribute changed.
- Emi Huang ([coolbho3k](https://github.com/coolbho3k)) first showed that CUDA can use this memory.
- Matt Mastracci ([mmastrac](https://github.com/mmastrac)) wrote dispram, whose protocol the lender speaks.
- The [TensorFold](https://github.com/ashhart/TensorFold) contributors wrote the engine side.
- Omarchy documented the firmware variable that sizes the reservation.

Full credits and licences: [docs/details.md](docs/details.md#credits) and [NOTICE](NOTICE).

## Licence

MIT OR Apache-2.0. An independent project, not affiliated with NVIDIA, MSI, Omarchy, TensorFold or spark-attic.
