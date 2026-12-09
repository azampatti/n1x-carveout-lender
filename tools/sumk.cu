// Sums n 32-bit words, `reps` times over; adjacent threads read adjacent words.
extern "C" __global__ void sumk(const unsigned *p, unsigned long long n, unsigned long long *out, int reps) {
  unsigned long long total = (unsigned long long)gridDim.x * blockDim.x, tid = (unsigned long long)blockIdx.x * blockDim.x + threadIdx.x;
  unsigned long long acc = 0;
  for (int r = 0; r < reps; r++) for (unsigned long long i = tid; i < n; i += total) acc += p[i];
  atomicAdd(out, acc);
}
