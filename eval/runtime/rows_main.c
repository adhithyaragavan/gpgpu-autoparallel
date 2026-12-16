// Runtime check for tests/rows.c (scripts/check_parallel.sh tests/rows.c
// eval/runtime/rows_main.c; also OFFLOAD=1, naive and gated): rows of
// multi-dimensional arrays passed to helpers, at sizes from empty to full.
// Every array must match the sequential build bit for bit.
#include <stdio.h>
#include <stdlib.h>
#include SRC
static double A[N][N], B[N][L][N], X[N], Y[N], F3[N][3], U[N], W[N][N];
static double *P[N];
static unsigned long long rng = 0x2545F4914F6CDD1DULL;
static double rnd(void) {
  rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
  return (double)((long)(rng % 100) - 30) / 7.0;
}
static void fill(void) {
  for (int i = 0; i < N; i++) {
    X[i] = rnd(), Y[i] = rnd(), U[i] = rnd();
    for (int j = 0; j < N; j++) A[i][j] = rnd(), W[i][j] = rnd();
    for (int j = 0; j < L; j++)
      for (int k = 0; k < N; k++) B[i][j][k] = rnd();
    for (int j = 0; j < 3; j++) F3[i][j] = rnd();
    P[i] = W[N - 1 - i];
  }
}
static FILE *out;
static void dump(void) {
  fwrite(A, sizeof A, 1, out);
  fwrite(B, sizeof B, 1, out);
  fwrite(Y, sizeof Y, 1, out);
  fwrite(F3, sizeof F3, 1, out);
  fwrite(U, sizeof U, 1, out);
  fwrite(W, sizeof W, 1, out);
}
int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int ns[] = {N, 37, 3, 2, 1, 0};
  for (int s = 0; s < 6; s++) {
    const int n = ns[s];
    struct atoms at = {F3, U};
    fill(); r_mv(n, A, X, Y); dump();
    fill(); r_mv_addr(n, A, X, Y); dump();
    fill(); r_scale_tail(n, A, 1.5); dump();
    if (n >= 2) { fill(); r_scale_addr(n, A, 0.5); dump(); }
    fill(); r_carried(n, A); dump();
    fill(); r_same_row(n, A, 1.25); dump();
    if (s == 0) { fill(); r_overrun(A, 0.75); dump(); }
    fill(); r_planes(n, B, 2.0); dump();
    fill(); r_cube_rows(n, B, 0.25); dump();
    fill(); r_fields(n, &at); dump();
    fill(); r_nested(n, A, 3.0); dump();
    fill(); r_pointers(n, P, 1.75); dump();
    fill(); r_vla(n, n, (double (*)[n])&W[0][0], 0.5); dump();
    fill(); r_moving(n, A, 1.5); dump();
    fill(); r_before(n, n, A); dump();
    fill(); r_flat(n, A, Y); dump();
    fill(); r_flat_read(n, A, Y); dump();
    if (n >= 1) { fill(); r_next_row(n, n, A, Y); dump(); }
  }
  fclose(out);
  return 0;
}
