// Probe: can a DRM dumb buffer of N MiB be created on the NVIDIA card, mapped, and registered with CUDA?
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static long meminfo(const char *key) {
  FILE *f = fopen("/proc/meminfo", "r"); char k[64]; long v;
  while (fscanf(f, "%63s %ld kB\n", k, &v) == 2) if (!strcmp(k, key)) { fclose(f); return v; }
  fclose(f); return -1;
}
typedef int (*fn)();
int main(int argc, char **argv) {
  size_t mib = argc > 1 ? strtoul(argv[1], 0, 10) : 64;
  int cuda = argc > 2 ? atoi(argv[2]) : 1;
  const char *card = argc > 3 ? argv[3] : "/dev/dri/card0";
  size_t row = 4096 * 4, size = (mib << 20) / row * row;
  long free0 = meminfo("MemFree:"), av0 = meminfo("MemAvailable:");
  int fd = open(card, O_RDWR | O_CLOEXEC);
  if (fd < 0) { perror("open card"); return 2; }
  struct drm_mode_create_dumb c = { .height = size / row, .width = 4096, .bpp = 32 };
  if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) { printf("CREATE_DUMB %zu MiB: REFUSED (%s)\n", mib, strerror(errno)); return 3; }
  printf("CREATE_DUMB %zu MiB: ok, pitch=%u size=%llu\n", mib, c.pitch, (unsigned long long)c.size);
  int rc = 0;
  struct drm_mode_map_dumb m = { .handle = c.handle };
  if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &m)) { printf("MAP_DUMB refused (%s)\n", strerror(errno)); rc = 4; goto out; }
  uint8_t *p = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, m.offset);
  if (p == MAP_FAILED) { printf("mmap refused (%s)\n", strerror(errno)); rc = 4; goto out; }
  for (size_t o = 0; o < size; o += 4096) *(uint64_t *)(p + o) = 0xC0FFEE0000000000ull ^ o;
  size_t bad = 0;
  for (size_t o = 0; o < size; o += 4096) if (*(uint64_t *)(p + o) != (0xC0FFEE0000000000ull ^ o)) bad++;
  long free1 = meminfo("MemFree:"), av1 = meminfo("MemAvailable:");
  printf("CPU touch of every 4K page: %s (%zu bad). MemFree delta %+ld MiB, MemAvailable delta %+ld MiB\n",
         bad ? "FAIL" : "PASS", bad, (free1 - free0) / 1024, (av1 - av0) / 1024);
  if (cuda) {
    void *h = dlopen("libcuda.so.1", RTLD_NOW);
    if (!h) { printf("no libcuda: %s\n", dlerror()); rc = 5; goto unmap; }
    fn cuInit = dlsym(h, "cuInit"), cuDeviceGet = dlsym(h, "cuDeviceGet"), cuRetain = dlsym(h, "cuDevicePrimaryCtxRetain"), cuSetCur = dlsym(h, "cuCtxSetCurrent"),
       reg = dlsym(h, "cuMemHostRegister_v2"), unreg = dlsym(h, "cuMemHostUnregister"),
       devptr = dlsym(h, "cuMemHostGetDevicePointer_v2"), set8 = dlsym(h, "cuMemsetD8_v2"),
       d2h = dlsym(h, "cuMemcpyDtoH_v2"), alloc = dlsym(h, "cuMemAlloc_v2"), d2d = dlsym(h, "cuMemcpyDtoD_v2"),
       sync = dlsym(h, "cuCtxSynchronize"), destroy = dlsym(h, "cuDevicePrimaryCtxRelease_v2");
    int dev; void *ctx; int e;
    if ((e = cuInit(0)) || (e = cuDeviceGet(&dev, 0)) || (e = cuRetain(&ctx, dev)) || (e = cuSetCur(ctx))) { printf("CUDA init failed: %d\n", e); rc = 5; goto unmap; }
    unsigned flags = 0x2; // DEVICEMAP
    e = reg(p, size, flags);
    if (e) { int e1 = e; flags = 0x2 | 0x4; e = reg(p, size, flags); printf("register DEVICEMAP: error %d; DEVICEMAP|IOMEMORY: %s (%d)\n", e1, e ? "REFUSED" : "ok", e); }
    else printf("cuMemHostRegister DEVICEMAP: ok\n");
    if (e) { unsigned tries[] = {0, 1, 4, 3, 7}; for (int i = 0; i < 5; i++) { int x = reg(p, size, tries[i]); printf("  flags 0x%x -> %d\n", tries[i], x); if (!x) unreg(p); } rc = 6; goto ctx; }
    unsigned long long dp = 0;
    if ((e = devptr(&dp, p, 0))) { printf("GetDevicePointer failed %d\n", e); rc = 6; goto unr; }
    // GPU writes, CPU reads through the mapping
    size_t probe = size < (64u << 20) ? size : (64u << 20);
    e = set8(dp, (unsigned char)0x5A, size); if (!e) e = sync();
    size_t badg = 0; for (size_t o = 0; o < size; o += 4096) if (p[o] != 0x5A || p[o + 4095] != 0x5A) badg++;
    printf("GPU memset whole buffer -> CPU readback: %s (err %d, %zu bad pages)\n", (e || badg) ? "FAIL" : "PASS", e, badg);
    // CPU writes, GPU copies to ordinary device memory, read back to host
    for (size_t o = 0; o < probe; o += 8) *(uint64_t *)(p + size - probe + o) = 0xDEAD00000000ull + o;
    unsigned long long tmp = 0; uint64_t *back = malloc(probe);
    e = alloc(&tmp, probe); if (!e) e = d2d(tmp, dp + size - probe, probe); if (!e) e = d2h(back, tmp, probe);
    size_t badc = 0; if (!e) for (size_t o = 0; o < probe; o += 8) if (back[o / 8] != 0xDEAD00000000ull + o) badc++;
    printf("CPU write -> GPU copy -> host readback (last %zu MiB): %s (err %d, %zu bad words)\n", probe >> 20, (e || badc) ? "FAIL" : "PASS", e, badc);
    if (e || badg || badc) rc = 7;
  unr: unreg(p);
  ctx: destroy(dev);
  }
unmap: munmap(p, size);
out:;
  struct drm_mode_destroy_dumb d = { .handle = c.handle }; ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d); close(fd);
  return rc;
}
