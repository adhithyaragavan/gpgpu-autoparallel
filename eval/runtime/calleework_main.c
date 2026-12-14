// Runtime check for tests/calleework.c (scripts/check_parallel.sh
// tests/calleework.c eval/runtime/calleework_main.c; also OFFLOAD=1, naive
// and gated): loops that call functions with loops of their own, now priced
// by those loops' lengths, at sizes on both sides of the guards. Every
// array must match the sequential build bit for bit.
#include <stdio.h>
#include <stdlib.h>
#include SRC
#define NMAX 600
#define MMAX 600
static double A[NMAX * MMAX], X[NMAX * MMAX], Y[NMAX * MMAX];
static int LEN[NMAX];
static unsigned long long rng = 0x2545F4914F6CDD1DULL;
static double rnd(void) {
  rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
  return (double)((long)(rng % 100) - 30) / 7.0;
}
static void fill(void) {
  for (int i = 0; i < NMAX * MMAX; i++) A[i] = rnd(), X[i] = rnd(), Y[i] = rnd();
  for (int i = 0; i < NMAX; i++) LEN[i] = (int)(rng % 64);
}
static FILE *out;
static void dump(void) { fwrite(Y, sizeof Y, 1, out); }
int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int ns[] = {600, 300, 37, 1, 0};
  const int ms[] = {600, 64, 9, 2, 1, 0};
  for (int s = 0; s < 5; s++) {
    const int n = ns[s];
    for (int t = 0; t < 6; t++) {
      const int m = ms[t];
      fill(); r_dot(n, m, A, X, Y); dump();
      fill(); r_two(n, m, A, X, Y); dump();
      fill(); r_nested(n, m, A, Y); dump();
      fill(); r_step(n, m, A, Y); dump();
      fill(); r_inner(n, m, X, Y); dump();
      fill(); r_shared(n, m, A, Y); dump();
      fill(); r_outer(n, m, Y, X); dump();
      fill(); r_time(3, n, m, Y, A); dump();
    }
    fill(); r_const(n, A, X, Y); dump();
    fill(); r_tri(n, X, Y); dump();
    fill(); r_len(n, LEN, X, Y); dump();
    fill(); gm = n / 2; r_global(n, X, Y); dump();
  }
  fclose(out);
  return 0;
}
