// Probe of the lending route without a daemon: RM ISO allocation from the scanout carveout -> fd -> CUDA VMM import.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <dlfcn.h>
#include "shim.h"
static long meminfo(const char *key) {
  FILE *f = fopen("/proc/meminfo", "r"); char k[64]; long v;
  while (fscanf(f, "%63s %ld kB\n", k, &v) == 2) if (!strcmp(k, key)) { fclose(f); return v; }
  fclose(f); return -1;
}
struct acc { struct { int type, id; } loc; int flags; };
int main(int argc, char **argv) {
  uint64_t mib = argc > 1 ? strtoull(argv[1], 0, 10) : 64, size = mib << 20;
  const char *so = argc > 2 ? argv[2] : "./rmshim.so";
  char err[256] = "";
  void *sh = dlopen(so, RTLD_NOW); if (!sh) { printf("shim: %s\n", dlerror()); return 2; }
  const struct attic_shim *s = ((attic_shim_fn)dlsym(sh, "attic_shim"))();
  struct attic_rm *rm;
  if (s->open(&rm, -1, err, sizeof err)) { printf("RM open: REFUSED: %s\n", err); return 3; }
  printf("RM open: ok (shim for driver %s)\n", s->driver);
  struct attic_region r[16]; int n = 0;
  if (s->carveout(rm, r, 16, &n, err, sizeof err)) printf("carveout regions: REFUSED: %s\n", err);
  else for (int i = 0; i < n; i++) printf("carveout region %d: kind=%s base=0x%llx size=%llu MiB\n", i,
      r[i].kind == 0 ? "display" : r[i].kind == 1 ? "display-reserved" : r[i].kind == 2 ? "uefi" : "other",
      (unsigned long long)r[i].base, (unsigned long long)(r[i].size >> 20));
  long free0 = meminfo("MemFree:");
  uint32_t h; int fd = -1, rc = 0;
  if (s->heap(rm, size, &h, err, sizeof err)) { printf("heap alloc %llu MiB: REFUSED: %s\n", (unsigned long long)mib, err); s->close(rm); return 4; }
  printf("heap alloc %llu MiB: ok (%s)\n", (unsigned long long)mib, s->detail(rm));
  if (s->export_fd(rm, h, &fd, err, sizeof err)) { printf("export to fd: REFUSED: %s\n", err); rc = 5; goto rel; }
  printf("export to fd: ok\n");
  void *cu = dlopen("libcuda.so.1", RTLD_NOW);
  int (*cuInit)(unsigned) = dlsym(cu, "cuInit"); int (*cuDeviceGet)(int *, int) = dlsym(cu, "cuDeviceGet");
  int (*retain)(void **, int) = dlsym(cu, "cuDevicePrimaryCtxRetain"); int (*setcur)(void *) = dlsym(cu, "cuCtxSetCurrent");
  int (*import)(unsigned long long *, void *, int) = dlsym(cu, "cuMemImportFromShareableHandle");
  int (*reserve)(unsigned long long *, size_t, size_t, unsigned long long, unsigned long long) = dlsym(cu, "cuMemAddressReserve");
  int (*map)(unsigned long long, size_t, size_t, unsigned long long, unsigned long long) = dlsym(cu, "cuMemMap");
  int (*access)(unsigned long long, size_t, const struct acc *, size_t) = dlsym(cu, "cuMemSetAccess");
  int (*htod)(unsigned long long, const void *, size_t) = dlsym(cu, "cuMemcpyHtoD_v2");
  int (*dtoh)(void *, unsigned long long, size_t) = dlsym(cu, "cuMemcpyDtoH_v2");
  int (*set32)(unsigned long long, unsigned, size_t) = dlsym(cu, "cuMemsetD32_v2");
  int (*unmap)(unsigned long long, size_t) = dlsym(cu, "cuMemUnmap"); int (*afree)(unsigned long long, size_t) = dlsym(cu, "cuMemAddressFree");
  int (*mrel)(unsigned long long) = dlsym(cu, "cuMemRelease");
  int dev, e; void *ctx; unsigned long long mh = 0, va = 0;
  if ((e = cuInit(0)) || (e = cuDeviceGet(&dev, 0)) || (e = retain(&ctx, dev)) || (e = setcur(ctx))) { printf("CUDA init: error %d\n", e); rc = 6; goto rel; }
  if ((e = import(&mh, (void *)(uintptr_t)fd, 1))) { printf("cuMemImportFromShareableHandle: REFUSED (CUDA error %d)\n", e); rc = 7; goto rel; }
  printf("cuMemImportFromShareableHandle: ok\n");
  if ((e = reserve(&va, size, 2u << 20, 0, 0))) { printf("cuMemAddressReserve: error %d\n", e); rc = 7; goto mr; }
  if ((e = map(va, size, 0, mh, 0))) { printf("cuMemMap: REFUSED (CUDA error %d)\n", e); rc = 7; goto af; }
  struct acc a = { { 1, dev }, 3 };
  if ((e = access(va, size, &a, 1))) { printf("cuMemSetAccess: REFUSED (CUDA error %d)\n", e); rc = 7; goto um; }
  printf("cuMemMap + cuMemSetAccess: ok, device address 0x%llx\n", va);
  size_t chunk = 16u << 20, bad = 0; uint32_t *buf = malloc(chunk), *back = malloc(chunk);
  for (int pass = 0; pass < 2 && !e; pass++) {
    for (uint64_t off = 0; off < size && !e; off += chunk) {
      for (size_t i = 0; i < chunk / 4; i++) { uint32_t v = (uint32_t)((off + i * 4) * 2654435761u); buf[i] = pass ? ~v : v; }
      e = htod(va + off, buf, chunk);
    }
    for (uint64_t off = 0; off < size && !e; off += chunk) {
      e = dtoh(back, va + off, chunk);
      for (size_t i = 0; i < chunk / 4; i++) { uint32_t v = (uint32_t)((off + i * 4) * 2654435761u); if (back[i] != (pass ? ~v : v)) bad++; }
    }
  }
  printf("host->device->host, every 32-bit word, two patterns: %s (CUDA error %d, %zu bad words)\n", (e || bad) ? "FAIL" : "PASS", e, bad);
  e = set32(va, 0xA5A5A5A5u, size / 4); if (!e) e = dtoh(back, va + size - chunk, chunk);
  bad = 0; for (size_t i = 0; i < chunk / 4; i++) if (back[i] != 0xA5A5A5A5u) bad++;
  printf("GPU memset -> host readback (last 16 MiB): %s (CUDA error %d, %zu bad words)\n", (e || bad) ? "FAIL" : "PASS", e, bad);
  printf("MemFree delta while held: %+ld MiB\n", (meminfo("MemFree:") - free0) / 1024);
  if (e || bad) rc = 8;
um: unmap(va, size);
af: afree(va, size);
mr: mrel(mh);
rel: if (fd >= 0) close(fd);
  s->release(rm, h, err, sizeof err); s->close(rm);
  return rc;
}
