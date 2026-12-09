# Probes and the speed test

These are the programs the findings were measured with. None is needed to run the lender. Build the shim first
(`../build.sh`); the include path below assumes this layout.

| File | What it does | Build |
|---|---|---|
| `heap_probe.c` | The lending route with no daemon: RM allocation, export, CUDA import, full write/readback. `./heap_probe <MiB> ../rmshim-n1x.so` | `gcc -std=gnu17 -O1 -w -I../attic-src -o heap_probe heap_probe.c -ldl` |
| `lend_bench.c` | Borrows from a running lender as TensorFold does, then compares the slice with ordinary device memory. `./lend_bench <socket> <keyfile> <MiB> sumk.ptx`; set `ZEROCHECK=1` to verify a fresh slice reads as zero | `gcc -std=gnu17 -O2 -w -o lend_bench lend_bench.c -ldl` |
| `sumk.cu` | The read kernel `lend_bench` launches | `nvcc -O3 --ptx -o sumk.ptx sumk.cu` (any CUDA toolkit; a GPU is not needed to compile) |
| `carve_probe.c` | The DRM dumb-buffer route that current drivers refuse at registration. `./carve_probe <MiB> <0 or 1 for the CUDA step>` | `gcc -std=gnu17 -O1 -w -o carve_probe carve_probe.c -ldl` |

They load `libcuda.so.1` at run time, so no CUDA headers are needed for the C files. Allocating gigabytes with
the stock spark-attic shim freezes the display for seconds; use the shim this repository builds.
