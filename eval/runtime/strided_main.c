// Runtime check for tests/strided.c (scripts/check_parallel.sh tests/strided.c
// eval/runtime/strided_main.c; in CI also POLICY=gated
// P05_FLAGS=-machine=tests/Inputs/strided.json, whose column-walk costs move
// the guards): every function at sizes on both sides of them. Output must
// match the sequential build bit for bit.
#include <stdio.h>
#include SRC
static double V[N][N], w[N];
static FILE *out;
static void fill(void) {
  for (int i = 0; i < N; i++) {
    x[i] = i % 7, y[i] = i % 5, w[i] = i % 3;
    for (int j = 0; j < N; j++)
      A[i][j] = (i + j) % 13 * 0.5, B[i][j] = (i * j) % 11 * 0.25,
      C[i][j] = (i - j) % 3, V[i][j] = (i + 2 * j) % 9;
  }
  for (int i = 0; i < N; i++) {
    for (int j = 0; j < 256; j++) H2[i][j] = (i + j) % 5;
    for (int j = 0; j < 1024; j++) H4[i][j] = (i * j) % 7;
    P[i] = 0;
  }
  for (int c = 0; c < 3; c++)
    for (int i = 0; i < 4096; i++) S3[c][i] = (c + i) % 9;
}
// s_param's arrays, filled and dumped only around it (C is the one written).
static void fillq(void) {
  for (int i = 0; i < 4096; i++)
    for (int j = 0; j < 520; j++) Tq[i][j] = (i + 3 * j) % 11 * 0.5;
  for (int i = 0; i < 1100; i++)
    for (int j = 0; j < 600; j++)
      Bq[i][j] = (i + j) % 7 * 0.5, Aq[j][i] = (i * j) % 5 * 0.25,
      Cq[j][i % 600] = (i - j) % 3;
}
static void dump(void) {
  fwrite(A, sizeof A, 1, out); fwrite(B, sizeof B, 1, out);
  fwrite(C, sizeof C, 1, out); fwrite(x, sizeof x, 1, out);
  fwrite(y, sizeof y, 1, out); fwrite(w, sizeof w, 1, out);
  fwrite(H2, sizeof H2, 1, out); fwrite(H4, sizeof H4, 1, out);
  fwrite(S3, sizeof S3, 1, out);
  for (int i = 0; i < N; i++) {  // where P points, not the pointers themselves
    long off = P[i] ? (long)(P[i] - &A[0][0]) : -1;
    fwrite(&off, sizeof off, 1, out);
  }
}
int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int sizes[] = {N, 200, 33, 1, 0};
  for (int s = 0; s < 5; s++) {
    const int n = sizes[s];
    fill(); s_gemm(n); dump();
    fill(); s_rows(n); dump();
    fill(); s_col1(n); dump();
    fill(); s_const(); dump();
    fill(); s_once(n, n); dump();
    fill(); s_narrow(); dump();
    {
      fill();
      // A VLA view of V's first n rows, n columns each.
      double (*a)[n > 0 ? n : 1] = (void *)V;
      s_vla(n, a, w);
      dump();
    }
    fill(); s_call(n); dump();
    fill(); s_short(n); dump();
    fill(); s_neg(n); dump();
    fill(); s_addr(n); dump();
    fill(); s_dup(n); dump();
    fill(); s_lower(n, n); dump();
    fill(); s_lower(n, 7); dump();
    fillq(); s_param(n, Cq, Aq, Bq); fwrite(Cq, sizeof Cq, 1, out);
    fillq(); s_two(n, n); fwrite(Cq, sizeof Cq, 1, out);
    fillq(); s_two(n > 0 ? n - 1 : 0, 1100 - n); fwrite(Cq, sizeof Cq, 1, out);
    fillq(); s_step(); fwrite(Cq, sizeof Cq, 1, out);
    fill(); s_owncol(); s_window(); dump();
    fill(); s_mixed(); dump();
  }
  fclose(out);
  return 0;
}
