#!/bin/bash
# Installs n1x-lender for the current user: files into ~/.local/lib/n1x-lender, built for the NVIDIA driver
# that is running now, and a systemd user service. No root needed. Run again after pulling a new version.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
dest=$HOME/.local/lib/n1x-lender
command -v gcc >/dev/null && command -v git >/dev/null || { echo "install: gcc and git are needed" >&2; exit 1; }
[ -r /proc/driver/nvidia/version ] || { echo "install: the NVIDIA driver is not loaded" >&2; exit 1; }
mkdir -p "$dest/attic-src" "$HOME/.config/systemd/user"
cp "$here"/n1x-lender.c "$here"/heap-free.c "$here"/build.sh "$here"/start-pre.sh "$here"/start-post.sh "$here"/model-env.sh "$dest/"
cp "$here"/attic-src/* "$dest/attic-src/"
"$dest/build.sh"
cp "$here/systemd/n1x-lender.service" "$HOME/.config/systemd/user/"
systemctl --user daemon-reload
systemctl --user enable n1x-lender.service
systemctl --user restart n1x-lender.service
sleep 1
systemctl --user --no-pager --lines=3 status n1x-lender.service || true
"$dest/heap-free" "$dest/rmshim-n1x.so" || true
echo
echo "Installed. Next: give your engine the settings in \$XDG_RUNTIME_DIR/n1x-lender/carveout.env (docs/tensorfold.md)."
