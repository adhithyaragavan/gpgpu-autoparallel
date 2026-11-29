// Phase 3.2 diagnostic: why calibrate.c's column walk (9.2 ns per iteration
// on Kaggle's host) is 6x slower than PolyBench's 2mm on the same host
// (1.5 ns). Prints one line per case: ns per iteration, best of 3 after a
// warm-up.
//
//   walk  NJ NK   calibrate.c's colwalk (C may alias A and B, so C[i][j] is
//                 reloaded and stored every k) with rows of NJ doubles and
//                 columns of NK: NK pages touched per column walk, the TLB
//                 question; NJ 1000 vs 1024, the cache-set question
//   acc   NJ NK   the same with C[i][j] kept in a local: no store-load chain
//   par   NJ NK   walk on all threads, total time / total iterations
//   2mm           PolyBench 2mm's first loop at LARGE (fixed-size 2-D array
//                 parameters, tmp[i][j] = 0 then += alpha * A[i][k] * B[k][j]),
//                 on a slice of i
//
//   cc -O2 -mp colwalk_sweep.c -o sweep && ./sweep
#include <omp.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_us(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static double *alloc(long n, double v) {
  double *p = malloc(n * sizeof(double));
  for (long i = 0; i < n; i++)
    p[i] = v + (i % 7) * 1e-3;
  return p;
}

volatile double sink;

#define WALK(NJ, NK)                                                           \
  void walk_##NJ##_##NK(double *C, const double *A, const double *B,           \
                        long ni) {                                             \
    for (long i = 0; i < ni; i++)                                              \
      for (long j = 0; j < NJ; j++)                                            \
        for (long k = 0; k < NK; k++)                                          \
          C[i * NJ + j] += A[i * NK + k] * B[k * NJ + j];                      \
  }                                                                            \
  void acc_##NJ##_##NK(double *C, const double *A, const double *B,            \
                       long ni) {                                              \
    for (long i = 0; i < ni; i++)                                              \
      for (long j = 0; j < NJ; j++) {                                          \
        double s = C[i * NJ + j];                                              \
        for (long k = 0; k < NK; k++)                                          \
          s += A[i * NK + k] * B[k * NJ + j];                                  \
        C[i * NJ + j] = s;                                                     \
      }                                                                        \
  }                                                                            \
  void par_##NJ##_##NK(double *C, const double *A, const double *B,            \
                       long ni) {                                              \
    _Pragma("omp parallel for") for (long i = 0; i < ni; i++)                  \
      for (long j = 0; j < NJ; j++)                                            \
        for (long k = 0; k < NK; k++)                                          \
          C[i * NJ + j] += A[i * NK + k] * B[k * NJ + j];                      \
  }

#define SIZES(X)                                                               \
  X(1000, 256) X(1000, 512) X(1000, 1024) X(1000, 1536) X(1000, 2048)          \
  X(1000, 3072) X(1024, 256) X(1024, 512) X(1024, 1024) X(1024, 1536)          \
  X(1024, 2048) X(1024, 3072)

SIZES(WALK)

typedef void (*kern)(double *, const double *, const double *, long);

static double time_kern(kern f, long nj, long nk, long ni) {
  double *A = alloc(ni * nk, 0.5), *B = alloc(nk * nj, 0.25);
  double *C = alloc(ni * nj, 0.0);
  double b = 1e300;
  for (int r = 0; r < 4; r++) {
    double t0 = now_us();
    f(C, A, B, ni);
    double t = now_us() - t0;
    if (r > 0 && t < b)
      b = t;
  }
  sink = C[ni / 2];
  free(A), free(B), free(C);
  return b * 1e3 / ((double)ni * nj * nk);
}

// PolyBench 2mm, LARGE: NI 800, NJ 900, NK 1100 (the first loop nest).
#define NI 800
#define NJ2 900
#define NK2 1100
void k2mm(int ni, int nj, int nk, double alpha, double tmp[NI][NJ2],
          double A[NI][NK2], double B[NK2][NJ2]) {
  for (int i = 0; i < ni; i++)
    for (int j = 0; j < nj; j++) {
      tmp[i][j] = 0.0;
      for (int k = 0; k < nk; k++)
        tmp[i][j] += alpha * A[i][k] * B[k][j];
    }
}

int main(void) {
  printf("threads %d\n", omp_get_max_threads());
  struct { const char *name; kern f; long nj, nk; } walks[] = {
#define ROW(NJ, NK) {"walk", walk_##NJ##_##NK, NJ, NK},
      SIZES(ROW)
#undef ROW
#define ROW(NJ, NK) {"acc", acc_##NJ##_##NK, NJ, NK},
      SIZES(ROW)
#undef ROW
  };
  for (unsigned w = 0; w < sizeof walks / sizeof *walks; w++) {
    long ni = 2e7 / (walks[w].nj * walks[w].nk) + 1;
    printf("%-4s %5ld %5ld  %.3f ns\n", walks[w].name, walks[w].nj, walks[w].nk,
           time_kern(walks[w].f, walks[w].nj, walks[w].nk, ni));
    fflush(stdout);
  }
  struct { kern f; long nj, nk; } pars[] = {
#define ROW(NJ, NK) {par_##NJ##_##NK, NJ, NK},
      SIZES(ROW)
#undef ROW
  };
  for (unsigned w = 0; w < sizeof pars / sizeof *pars; w++) {
    long ni = 4L * omp_get_max_threads();
    if (ni * pars[w].nj * pars[w].nk < 2e7)
      ni = 2e7 / (pars[w].nj * pars[w].nk) + 1;
    printf("par  %5ld %5ld  %.3f ns\n", pars[w].nj, pars[w].nk,
           time_kern(pars[w].f, pars[w].nj, pars[w].nk, ni));
    fflush(stdout);
  }
  double(*tmp)[NJ2] = (double(*)[NJ2])alloc((long)NI * NJ2, 0.0);
  double(*A)[NK2] = (double(*)[NK2])alloc((long)NI * NK2, 0.5);
  double(*B)[NJ2] = (double(*)[NJ2])alloc((long)NK2 * NJ2, 0.25);
  const int ni = 40; // a slice of i: per iteration it costs the same
  double b = 1e300;
  for (int r = 0; r < 4; r++) {
    double t0 = now_us();
    k2mm(ni, NJ2, NK2, 1.5, tmp, A, B);
    double t = now_us() - t0;
    if (r > 0 && t < b)
      b = t;
  }
  sink = tmp[ni / 2][7];
  printf("2mm  %5d %5d  %.3f ns\n", NJ2, NK2, b * 1e3 / ((double)ni * NJ2 * NK2));
  return 0;
}
