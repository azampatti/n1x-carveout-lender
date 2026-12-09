# Instructions for coding agents

You have been handed this repository to set up `n1x-lender` on a user's machine: a user-level daemon that lends
the unused part of an NVIDIA N1X machine's display memory reservation to TensorFold, so a local model keeps
part of its KV cache there and the same amount of ordinary RAM stays free.

Background, if you need it: [README.md](README.md), [docs/tensorfold.md](docs/tensorfold.md),
[docs/details.md](docs/details.md), [docs/findings.md](docs/findings.md).

## Rules

1. **Nothing here needs root.** Do not use `sudo` for any step. If a step seems to need it, stop and tell the
   user.
2. **Never write firmware (EFI) variables**, load kernel modules, or change the NVIDIA driver or kernel.
3. **Ask before you stop or restart a running model**, and before you build or replace an engine image.
4. **Do not raise the lending cap above 3072 MiB** unless the user asks. Explain the trade-off first: whatever
   is lent is unavailable to the display until the model stops.
5. **Never print, copy or paste the key** in `$XDG_RUNTIME_DIR/n1x-lender/key`. Give it to engines as a mounted
   file.
6. **Do not work around a refusal.** If a check below fails, report it with its output and stop.
7. **Report what the machine says**, with the lines you read, not what you expect. Say which steps you did not
   run.

## 1. Check the machine (read-only)

```sh
uname -m                                         # must print aarch64
head -n1 /proc/driver/nvidia/version             # the NVIDIA open driver must be loaded; note the version
nvidia-smi --query-gpu=name --format=csv,noheader   # must name an N1X GPU
pacman -Q omarchy                                # 4.6 or newer
command -v gcc git systemctl podman
od -An -tu4 -j4 -N4 /sys/firmware/efi/efivars/EXPOSED_DISP_FRM-4b086294-0740-4f71-a7b5-85a329c7ec5f
```

The last line prints the display reservation in MiB. 4096 is what Omarchy sets and what this was tested with.
A much larger value means Omarchy's own step has not run (`omarchy-apply-n1x-gpu-memory`, which needs the
user's sudo and a reboot): tell the user and stop. Any other value: report it and ask before going on.

This was developed on a laptop. On any other N1X machine, say so to the user and continue only if they agree.

## 2. Install the lender

```sh
./install.sh
```

It copies the sources to `~/.local/lib/n1x-lender`, fetches NVIDIA's open-gpu-kernel-modules headers at the
running driver's exact tag (network needed, about a minute), builds, and enables `n1x-lender.service` for the
user. Success looks like:

```
display carveout 4096 MiB: free 3868 MiB (largest single block 3074 MiB), in use 228 MiB
```

Check it:

```sh
systemctl --user is-active n1x-lender.service        # active
journalctl --user -u n1x-lender -n 5 --no-pager -o cat
```

If the service is not active, the log line says why. `RM refused version` means the shim does not match the
running driver: run `~/.local/lib/n1x-lender/build.sh` and restart the service.

Report the free and largest-block figures to the user. If the largest block is under 1024 MiB, say so: the
gain will be small.

## 3. Find the user's TensorFold models

```sh
omarchy models status
ls ~/.config/containers/systemd/*.container
```

Each model is a Podman Quadlet unit, `omarchy-agent-local-model-<recipe>.container`. Only units whose image
runs TensorFold can use the lender. Ask the user which models to set up if it is not obvious.

## 4. Check that the engine can use it

The engine must have TensorFold's `daemon` carveout source and carveout support for the model's family
(for Flash Next, the family that runs Qwen4-35B-A3B: TensorFold PR 2763, merged 2026-12-07).

You cannot tell from the unit alone. The reliable test is step 6: after a start with the settings in place, the
engine logs a line containing `the carveout holds`. An engine without support starts normally and logs no such
line.

If the engine lacks support, do not build one on your own. Tell the user, and point them to "Qwen4-35B-A3B on
Mia's TensorFold fork" in [docs/tensorfold.md](docs/tensorfold.md), which has a patch and its limits.

## 5. Connect a model

For each chosen unit, install the drop-in beside it:

```sh
unit=omarchy-agent-local-model-<recipe>
mkdir -p ~/.config/containers/systemd/$unit.container.d
cp systemd/10-carveout.conf ~/.config/containers/systemd/$unit.container.d/
systemctl --user daemon-reload
```

The drop-in runs `model-env.sh` before each start. That script measures the largest free block and writes the
engine's settings, or turns the carveout off when the lender is down or too little is free, so the model always
loads. `omarchy models use` rewrites the `.container` file but leaves the drop-in alone.

Do not edit the generated `.container` file.

## 6. Restart and verify

Ask the user first. Then:

```sh
omarchy models stop <recipe>
omarchy models start <recipe>
journalctl --user -u omarchy-agent-local-model-<recipe> --since -10min --no-pager -o cat | grep -E 'carveout|CUDA'
journalctl --user -u n1x-lender -n 3 --no-pager -o cat
```

Success is both of these:

- the engine: `flashnext: the carveout holds a cache's keys and values of ... (N of its 3072.0 MiB ...)`
- the lender: `pid N borrows 3072 MiB (2MB pages, driver took ... ms)`

Then send one short request to the model and confirm it answers. Tell the user that a screen freeze of two or
three seconds at model start is known on this platform and is not caused by the lender (its allocation takes
about 0.1 s); see docs/findings.md.

If the engine line is missing, the engine has no carveout support for this model (step 4). If the model fails
to start, remove the drop-in, run `systemctl --user daemon-reload`, start the model again, and report the
engine's error.

## 7. Tell the user

- How much was lent and to which models.
- That the gain shows up as free RAM unless the prompt cache is uncapped, in which case the engine grows the
  cache instead. If they want the RAM for the desktop, a `--prompt-cache-gib` cap in the recipe keeps it.
- That **after every NVIDIA driver update** they must run `~/.local/lib/n1x-lender/build.sh` and
  `systemctl --user restart n1x-lender.service`. Until then models load without the extra memory.
- That only one model can borrow the block at a time.
- That display changes beyond one 1080p external monitor while memory is lent are untested.

## Removing it

```sh
rm ~/.config/containers/systemd/omarchy-agent-local-model-*.container.d/10-carveout.conf
systemctl --user disable --now n1x-lender.service
rm ~/.config/systemd/user/n1x-lender.service
rm -rf ~/.local/lib/n1x-lender
systemctl --user daemon-reload
```

Restart any running model afterwards (ask first).

## Changing this repository

Keep the files in `attic-src/` identical to spark-attic's except for the change recorded in
`patches/spark-attic-rmshim-write-combine.patch`, and keep the credits in README.md and NOTICE. Every number in
the documentation was measured; do not add figures you have not measured, and say what a check did not cover.
