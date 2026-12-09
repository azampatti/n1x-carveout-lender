// lend_bench: borrows from a lender exactly as TensorFold's daemon source does (SEQPACKET JSON claim, fd by
// SCM_RIGHTS, CUDA VMM import), then compares the lent slice with ordinary device memory.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
typedef unsigned long long u64;
struct acc { struct { int type, id; } loc; int flags; };
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void *cu;
#define F(ret, name, sym, ...) ret (*name)(__VA_ARGS__) = dlsym(cu, sym)
int main(int argc, char **argv) {
  if (argc < 4) { fprintf(stderr, "usage: lend_bench SOCKET KEYFILE MIB [sumk.ptx]\n"); return 2; }
  u64 size = strtoull(argv[3], 0, 10) << 20; const char *ptx_path = argc > 4 ? argv[4] : "sumk.ptx";
  char key[160] = ""; FILE *kf = fopen(argv[2], "r"); if (!kf || !fgets(key, sizeof key, kf)) { perror("key"); return 2; } key[strcspn(key, "\r\n")] = 0;
  // --- claim
  double t0 = now();
  int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0); struct sockaddr_un a = { .sun_family = AF_UNIX };
  snprintf(a.sun_path, sizeof a.sun_path, "%s", argv[1]);
  if (connect(s, (struct sockaddr *)&a, sizeof a)) { perror("connect"); return 3; }
  char req[512], rep[4096], ctl[64]; int n = snprintf(req, sizeof req, "{\"key\":\"%s\",\"op\":\"alloc\",\"size\":%llu}", key, size);
  send(s, req, n, MSG_NOSIGNAL);
  struct iovec iov = { rep, sizeof rep - 1 }; struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = ctl, .msg_controllen = sizeof ctl };
  ssize_t got = recvmsg(s, &m, 0); if (got <= 0) { perror("reply"); return 3; } rep[got] = 0;
  int fd = -1; for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) if (c->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(c), sizeof fd);
  printf("claim %llu MiB: %s  (%.0f ms)\n", size >> 20, rep, (now() - t0) * 1e3);
  if (fd < 0) return 4;
  // --- CUDA
  cu = dlopen("libcuda.so.1", RTLD_NOW);
  F(int, cuInit, "cuInit", unsigned); F(int, devget, "cuDeviceGet", int *, int); F(int, retain, "cuDevicePrimaryCtxRetain", void **, int);
  F(int, setcur, "cuCtxSetCurrent", void *); F(int, sync, "cuCtxSynchronize", void);
  F(int, import, "cuMemImportFromShareableHandle", u64 *, void *, int); F(int, reserve, "cuMemAddressReserve", u64 *, size_t, size_t, u64, u64);
  F(int, map, "cuMemMap", u64, size_t, size_t, u64, u64); F(int, access, "cuMemSetAccess", u64, size_t, const struct acc *, size_t);
  F(int, unmap, "cuMemUnmap", u64, size_t); F(int, afree, "cuMemAddressFree", u64, size_t); F(int, mrel, "cuMemRelease", u64);
  F(int, alloc, "cuMemAlloc_v2", u64 *, size_t); F(int, mfree, "cuMemFree_v2", u64); F(int, set32, "cuMemsetD32_v2", u64, unsigned, size_t);
  F(int, d2d, "cuMemcpyDtoD_v2", u64, u64, size_t); F(int, d2h, "cuMemcpyDtoH_v2", void *, u64, size_t);
  F(int, modload, "cuModuleLoadData", void **, const void *); F(int, getfn, "cuModuleGetFunction", void **, void *, const char *);
  F(int, launch, "cuLaunchKernel", void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void *, void **, void **);
  int dev, e; void *ctx; u64 mh = 0, lentp = 0;
  if ((e = cuInit(0)) || (e = devget(&dev, 0)) || (e = retain(&ctx, dev)) || (e = setcur(ctx))) { printf("CUDA init %d\n", e); return 5; }
  t0 = now(); struct acc ac = { { 1, dev }, 3 };
  if ((e = import(&mh, (void *)(uintptr_t)fd, 1)) || (e = reserve(&lentp, size, 2u << 20, 0, 0)) || (e = map(lentp, size, 0, mh, 0)) || (e = access(lentp, size, &ac, 1))) { printf("import/map failed: CUDA error %d\n", e); return 6; }
  close(fd); printf("import + map: ok (%.0f ms)\n", (now() - t0) * 1e3);
  if (getenv("ZEROCHECK")) { size_t ch = 64u << 20, nz = 0; unsigned char *zb = malloc(ch); t0 = now();
    for (u64 off = 0; off < size; off += ch) { d2h(zb, lentp + off, ch); for (size_t i = 0; i < ch; i += 8) if (*(u64 *)(zb + i)) nz++; }
    printf("fresh slice reads as zero from the GPU: %s (%zu nonzero words, %.1f s)\n", nz ? "NO" : "yes", nz, now() - t0); free(zb); }
  u64 work = size < (1536ull << 20) ? size : (1536ull << 20), ord = 0, ord2 = 0, out = 0;
  if ((e = alloc(&ord, work)) || (e = alloc(&ord2, work)) || (e = alloc(&out, 8))) { printf("ordinary alloc failed %d\n", e); return 7; }
  t0 = now(); set32(lentp, 1, size / 4); sync(); double tl = now() - t0;
  t0 = now(); set32(ord, 1, work / 4); sync(); double to = now() - t0; set32(ord2, 1, work / 4); sync();
  printf("\nGPU fill (GB/s):            lent %.1f   ordinary %.1f\n", size / tl / 1e9, work / to / 1e9);
  // --- device-to-device copies, best of 3
  struct { const char *name; u64 dst, src; } cp[] = { { "ordinary -> ordinary", ord2, ord }, { "ordinary -> lent    ", lentp, ord }, { "lent     -> ordinary", ord, lentp }, { "lent     -> lent    ", lentp + (size - work / 2), lentp } };
  printf("\ncuMemcpyDtoD (GB/s, best of 3):\n");
  for (int i = 0; i < 4; i++) { u64 len = i == 3 ? work / 2 : work; double best = 1e9; for (int k = 0; k < 3; k++) { t0 = now(); d2d(cp[i].dst, cp[i].src, len); sync(); double t = now() - t0; if (t < best) best = t; } printf("  %s  %.1f\n", cp[i].name, len / best / 1e9); }
  // --- kernel reads
  FILE *pf = fopen(ptx_path, "r"); static char ptx[65536]; size_t pn = pf ? fread(ptx, 1, sizeof ptx - 1, pf) : 0; ptx[pn] = 0; void *mod, *fn;
  if (!pn || (e = modload(&mod, ptx)) || (e = getfn(&fn, mod, "sumk"))) { printf("kernel load failed (%d); skipping kernel reads\n", e); goto done; }
  set32(lentp, 1, size / 4); set32(ord, 1, work / 4); sync();
  struct { const char *name; u64 words; int reps; } ks[] = { { "stream, one pass over the buffer", work / 4, 1 }, { "reread, 8 MiB x 200            ", (8u << 20) / 4, 200 } };
  printf("\nkernel read (GB/s, best of 3):     lent   ordinary   ratio\n");
  for (int i = 0; i < 2; i++) {
    double bw[2]; int okc = 1;
    for (int which = 0; which < 2; which++) {
      u64 p = which ? ord : lentp, nw = ks[i].words; int reps = ks[i].reps; double best = 1e9;
      for (int k = 0; k < 4; k++) { // first run warms up
        set32(out, 0, 2); void *args[] = { &p, &nw, &out, &reps };
        t0 = now(); e = launch(fn, 1024, 1, 1, 256, 1, 1, 0, NULL, args, NULL); sync(); double t = now() - t0;
        u64 sum = 0; d2h(&sum, out, 8); if (e || sum != nw * (u64)reps) okc = 0; if (k && t < best) best = t;
      }
      bw[which] = (double)ks[i].words * 4 * ks[i].reps / best / 1e9;
    }
    printf("  %s  %6.1f   %6.1f    %.2f  %s\n", ks[i].name, bw[0], bw[1], bw[0] / bw[1], okc ? "sums correct" : "SUM MISMATCH");
  }
done:
  t0 = now(); mfree(ord); mfree(ord2); mfree(out); unmap(lentp, size); afree(lentp, size); mrel(mh); close(s);
  printf("\nrelease: %.0f ms\n", (now() - t0) * 1e3);
  return 0;
}
