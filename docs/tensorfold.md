# Using the lender from TensorFold

Two things have to be true of the engine:

1. It has the **`daemon` carveout source** (TensorFold PR 2762): `TF_CUDA_CARVEOUT_SOURCE=daemon`.
2. The **model family you run places its cache in the carveout**. Nemotron did from the start. Flash Next
   (the engine that runs Qwen3.8 Flash Next and Qwen4-35B-A3B) gained it in PR 2763, merged into TensorFold
   `main` on 2026-12-07. Check your build's changelog; a build without it accepts the settings and ignores them
   for that family.

## Settings

The lender writes these into `$XDG_RUNTIME_DIR/n1x-lender/carveout.env` (paths as seen inside a container
that mounts the lender's folder at `/run/n1x-lender`):

```
TF_CUDA_CARVEOUT=1
TF_CUDA_CARVEOUT_SOURCE=daemon
TF_CUDA_CARVEOUT_SOCKET=/run/n1x-lender/lender.sock
TF_CUDA_CARVEOUT_KEY_FILE=/run/n1x-lender/key
TF_CUDA_CARVEOUT_MIB=3072
```

Outside a container, use the real paths under `$XDG_RUNTIME_DIR/n1x-lender/`.

On a successful load the engine logs one line like:

```
flashnext: the carveout holds a cache's keys and values of 10 attention layers, indexer keys of 5 and
pooled keys of 3 (3067.4 of its 3072.0 MiB at a 262176-token window); the memory budget counts 3067.4 MiB
of the first stream's window there
```

and the lender logs `pid N borrows 3072 MiB (2MB pages, driver took 125 ms)`.

## The load fails if the lender refuses

With the carveout on, TensorFold stops the load when the daemon does not answer or cannot grant the whole size.
That is deliberate upstream, and it means a model would fail to start whenever the lender is down or the free
block is smaller than the size asked for. Two scripts avoid that:

- `start-pre.sh` / `start-post.sh` (run by `n1x-lender.service`) keep `carveout.env` at `TF_CUDA_CARVEOUT=0`
  whenever the lender is not up.
- `model-env.sh`, run just before each model start, measures the largest free block and writes the size that
  fits, or turns the carveout off when less than `N1X_LENDER_MIN_MIB` is free.

So the model always loads; it just loads without the carveout when the carveout is not available.

## A Podman Quadlet unit (Omarchy's local models)

Omarchy's `omarchy models` generates one `.container` unit per model and overwrites it on every `use`. A
drop-in beside it survives. For a unit named `omarchy-agent-local-model-<recipe>.container`, put
[`systemd/10-carveout.conf`](../systemd/10-carveout.conf) in
`~/.config/containers/systemd/omarchy-agent-local-model-<recipe>.container.d/`:

```ini
[Unit]
Wants=n1x-lender.service
After=n1x-lender.service

[Service]
ExecStartPre=%h/.local/lib/n1x-lender/model-env.sh

[Container]
Volume=%t/n1x-lender:/run/n1x-lender:ro
EnvironmentFile=%t/n1x-lender/carveout.env
```

then `systemctl --user daemon-reload` and restart the model. A read-only mount is enough: connecting to a
socket is not a write to the filesystem.

Only one model can hold the block at a time. A second carveout-enabled model started beside the first gets a
smaller block or none, and `model-env.sh` sizes its request accordingly.

## Plain `podman run` or `docker run`

```sh
~/.local/lib/n1x-lender/model-env.sh
podman run ... \
  -v "$XDG_RUNTIME_DIR/n1x-lender:/run/n1x-lender:ro" \
  --env-file "$XDG_RUNTIME_DIR/n1x-lender/carveout.env" \
  <image> tensorfold-native serve <model> ...
```

Rootless Podman works as is: the container's root is your own user, which owns the socket and the key.

## What the memory buys

The engine's memory plan counts the carved bytes out of ordinary memory. What happens to them depends on the
other limits:

- If the prompt cache is uncapped, the engine grows it into the new room. Qwen4 FP8 at 262K went from a 2.0 GiB
  to a 7.2 GiB prompt cache. Cap it with `--prompt-cache-gib` if you want the RAM for the desktop instead.
- If the prompt cache and the stream count are already capped, the plan does not change and the gain shows up
  as free RAM (about 2.75 GiB measured after a load).

Flash Next places only the **first stream's contiguous cache** in the carveout. Streams beside the first take
pages from the ordinary pool. With FP8 KV the planes of one layer at a 262K window are 136 MiB each for keys and
values, 64 MiB for indexer keys and 9 MiB for pooled keys, so 3,072 MiB holds all ten key/value pairs, five
indexer planes and three pooled ones. At 192K everything fits in 2,588 MiB.

## Qwen4-35B-A3B on Mia's TensorFold fork

Qwen4 was developed against
[MiaAI-Lab/Qwen4-35B-FP8-DGX-Spark](https://github.com/MiaAI-Lab/Qwen4-35B-FP8-DGX-Spark), which vendors a
modified TensorFold 1.3.8 that predates PR 2763.
[`patches/tensorfold-qwen4-fork-flashnext-carveout.patch`](../patches/tensorfold-qwen4-fork-flashnext-carveout.patch)
is PR 2763 ported onto that tree at commit `cc1e58a0`:

```sh
git clone https://github.com/MiaAI-Lab/Qwen4-35B-FP8-DGX-Spark
cd Qwen4-35B-FP8-DGX-Spark && git checkout cc1e58a0
git apply /path/to/patches/tensorfold-qwen4-fork-flashnext-carveout.patch
# then build as that repository's Dockerfile.source does
```

Most of the PR applied as is. Three files were merged by hand where the fork had diverged (looped-layer slot
counts and the FP8 KV code): `cuda_lanes_load.zig`, `cuda_prompt.zig` and `cuda_seq_parts.zig`. The PR's
documentation, changelog and test-fixture hunks were left out.

**What was and was not checked for this port.** It compiles, and the three recipes built on it (FP8, NVFP4 and
NVFP4 with the looped adapter) load with the carveout line above. NVFP4 answered a 111K-token prompt correctly
and identically with the carveout on and off; the looped recipe answered a short prompt; FP8 served two streams
at once. The PR's own host tests were **not** run against the port, and replies are not bit-stable between runs
on this engine with or without the carveout, so "identical" covers first runs after a load only. When the
fork, or a TensorFold release that runs Qwen4, carries PR 2763 itself, use that and drop this patch.
