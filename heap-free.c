// SPDX-License-Identifier: MIT OR Apache-2.0
// Copyright 2026 azampatti
// heap-free: how much of the display carveout is free right now. Takes blocks from RM's scanout heap, largest
// first, until nothing fits, prints the total and the largest single block, and gives everything back at once.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include "attic-src/shim.h"
int main(int argc, char **argv) {
  const char *so = argc > 1 ? argv[1] : "./rmshim-n1x.so"; char err[256];
  void *h = dlopen(so, RTLD_NOW); if (!h) { fprintf(stderr, "%s\n", dlerror()); return 2; }
  const struct attic_shim *s = ((attic_shim_fn)dlsym(h, "attic_shim"))(); struct attic_rm *rm;
  if (s->open(&rm, -1, err, sizeof err)) { fprintf(stderr, "RM: %s\n", err); return 3; }
  struct attic_region r[16]; int n = 0; uint64_t total = 0, got = 0, largest = 0;
  s->carveout(rm, r, 16, &n, err, sizeof err);
  for (int i = 0; i < n; i++) if (r[i].kind == ATTIC_REGION_DISPLAY) total += r[i].size;
  uint32_t hs[256]; int nh = 0;
  for (uint64_t sz = 4096ull << 20; sz >= (2ull << 20); sz >>= 1)
    while (nh < 256 && s->heap(rm, sz, &hs[nh], err, sizeof err) == 0) { nh++; got += sz; }
  for (int i = 0; i < nh; i++) s->release(rm, hs[i], err, sizeof err);
  // largest single block: binary search in 2 MiB steps
  uint64_t lo = 0, hi = got >> 21;
  while (lo < hi) { uint64_t mid = (lo + hi + 1) / 2; uint32_t x; if (s->heap(rm, mid << 21, &x, err, sizeof err) == 0) { s->release(rm, x, err, sizeof err); lo = mid; } else hi = mid - 1; }
  largest = lo << 21;
  printf("display carveout %llu MiB: free %llu MiB (largest single block %llu MiB), in use %llu MiB\n",
         (unsigned long long)(total >> 20), (unsigned long long)(got >> 20), (unsigned long long)(largest >> 20), (unsigned long long)((total - got) >> 20));
  printf("largest_mib=%llu\n", (unsigned long long)(largest >> 20));
  s->close(rm); return 0;
}
