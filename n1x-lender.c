// SPDX-License-Identifier: MIT OR Apache-2.0
// Copyright 2026 azampatti
// n1x-lender: lends the N1x display carveout to CUDA programs over the dispram/atticd socket protocol.
// One SOCK_SEQPACKET request {"key","op":"alloc","size"} -> reply {"ok":true,"size"} with a descriptor (SCM_RIGHTS)
// that CUDA imports (cuMemImportFromShareableHandle). The memory is the client's until its connection closes and
// its process is gone. Uses spark-attic's RM shim and protocol code (MIT OR Apache-2.0, Copyright 2026 bertholomus).
// Unlike atticd it lends beside an active display, capped by --max-mib so the display keeps the rest.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <stdarg.h>
#include <unistd.h>
#include "attic-src/proto.h"
#include "attic-src/shim.h"

#define SLICE (2ull << 20)
#define MAXC 16
struct lend { int sock; pid_t pid; uint32_t handle; uint64_t size; int draining; };
static struct lend L[MAXC]; static int nl;
static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }
static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); fputs("n1x-lender: ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr); va_end(ap);
}
static uint64_t lent(void) { uint64_t t = 0; for (int i = 0; i < nl; i++) t += L[i].size; return t; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv) {
  const char *sock_path = NULL, *key_file = NULL, *shim_path = "./rmshim.so"; uint64_t max = 3072ull << 20;
  for (int i = 1; i + 1 < argc; i += 2) {
    if (!strcmp(argv[i], "--socket")) sock_path = argv[i + 1];
    else if (!strcmp(argv[i], "--key-file")) key_file = argv[i + 1];
    else if (!strcmp(argv[i], "--shim")) shim_path = argv[i + 1];
    else if (!strcmp(argv[i], "--max-mib")) max = strtoull(argv[i + 1], 0, 10) << 20;
    else { fprintf(stderr, "usage: n1x-lender --socket PATH --key-file PATH [--shim rmshim.so] [--max-mib 3072]\n"); return 2; }
  }
  if (!sock_path || !key_file) { fprintf(stderr, "n1x-lender: --socket and --key-file are required\n"); return 2; }
  char key[ATTIC_KEY_MAX + 2] = ""; FILE *kf = fopen(key_file, "r");
  if (!kf || !fgets(key, sizeof key, kf)) { logf_("cannot read a key from %s", key_file); return 2; }
  fclose(kf); key[strcspn(key, "\r\n")] = 0;
  if (!key[0]) { logf_("the key file is empty"); return 2; }

  void *so = dlopen(shim_path, RTLD_NOW);
  if (!so) { logf_("shim: %s", dlerror()); return 2; }
  const struct attic_shim *s = ((attic_shim_fn)dlsym(so, "attic_shim"))();
  struct attic_rm *rm; char err[256] = "";
  if (s->open(&rm, -1, err, sizeof err)) { logf_("RM refused: %s", err); return 3; }
  struct attic_region r[16]; int n = 0; uint64_t display = 0;
  if (s->carveout(rm, r, 16, &n, err, sizeof err)) { logf_("no carveout regions: %s", err); return 3; }
  for (int i = 0; i < n; i++) if (r[i].kind == ATTIC_REGION_DISPLAY) display += r[i].size;
  if (display == 0) { logf_("RM reports no display carveout"); return 3; }
  if (max > display) max = display;
  logf_("driver %s, display carveout %llu MiB, lending at most %llu MiB", s->driver, (unsigned long long)(display >> 20), (unsigned long long)(max >> 20));

  int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path);
  unlink(sock_path); umask(0077);
  if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 8)) { logf_("socket %s: %s", sock_path, strerror(errno)); return 2; }
  signal(SIGINT, on_sig); signal(SIGTERM, on_sig); signal(SIGPIPE, SIG_IGN);

  while (!stop) {
    struct pollfd p[1 + MAXC]; p[0] = (struct pollfd){ ls, POLLIN, 0 }; int np = 1, idx[MAXC];
    for (int i = 0; i < nl; i++) if (!L[i].draining) { idx[np - 1] = i; p[np++] = (struct pollfd){ L[i].sock, POLLIN, 0 }; }
    int rc = poll(p, np, 1000);
    if (rc < 0 && errno != EINTR) break;
    // a client that closed its connection: our handle goes; the bytes count as lent until its process is gone
    for (int k = 1; k < np && rc > 0; k++) if (p[k].revents) {
      struct lend *e = &L[idx[k - 1]]; char b[64];
      if (recv(e->sock, b, sizeof b, MSG_DONTWAIT) > 0) continue; // a second request on a claim is ignored
      close(e->sock); e->sock = -1; s->release(rm, e->handle, err, sizeof err); e->draining = 1;
    }
    for (int i = 0; i < nl;) {
      if (L[i].draining && kill(L[i].pid, 0) != 0 && errno == ESRCH) {
        logf_("pid %d gave back %llu MiB", (int)L[i].pid, (unsigned long long)(L[i].size >> 20)); L[i] = L[--nl];
      } else i++;
    }
    if (rc > 0 && (p[0].revents & POLLIN)) {
      int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC); if (c < 0) continue;
      struct timeval tv = { 5, 0 }; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      char buf[4096], why[128] = "", body[256]; struct attic_req q; struct ucred uc; socklen_t ul = sizeof uc;
      ssize_t got = recv(c, buf, sizeof buf, 0); int fd = -1; uint32_t h = 0; const char *no = NULL;
      getsockopt(c, SOL_SOCKET, SO_PEERCRED, &uc, &ul);
      uint64_t ask = 0;
      if (got <= 0 || attic_parse_request(buf, (size_t)got, &q, why, sizeof why)) no = "malformed request";
      else if (!attic_key_equal(q.key, key)) no = "missing or unknown key";
      else if (strcmp(q.op, "alloc") != 0 || !q.has_size || q.size == 0) no = "only op alloc with a size is served";
      else if (nl == MAXC) no = "too many clients";
      else {
        ask = (q.size + SLICE - 1) / SLICE * SLICE;
        if (ask > max - lent()) no = "not enough free carveout";
        else {
          double t0 = now();
          if (s->heap(rm, ask, &h, err, sizeof err)) no = "not enough free carveout";
          else if (s->export_fd(rm, h, &fd, err, sizeof err)) { s->release(rm, h, why, sizeof why); no = "the driver refused the export"; }
          else logf_("pid %d borrows %llu MiB (%s, driver took %.0f ms)", (int)uc.pid, (unsigned long long)(ask >> 20), s->detail(rm), (now() - t0) * 1e3);
        }
      }
      if (no) {
        snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}", no); attic_send_reply(c, body, -1); close(c);
        logf_("refused pid %d: %s%s%s", (int)uc.pid, no, err[0] ? ": " : "", err); err[0] = 0; continue;
      }
      snprintf(body, sizeof body, "{\"ok\":true,\"size\":%llu}", (unsigned long long)ask);
      int sent = attic_send_reply(c, body, fd); close(fd);
      if (sent) { s->release(rm, h, err, sizeof err); close(c); continue; }
      L[nl++] = (struct lend){ c, uc.pid, h, ask, 0 };
    }
  }
  for (int i = 0; i < nl; i++) if (!L[i].draining) s->release(rm, L[i].handle, err, sizeof err);
  s->close(rm); unlink(sock_path); logf_("stopped");
  return 0;
}
