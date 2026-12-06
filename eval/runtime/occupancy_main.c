// Runtime check for tests/occupancy.c (scripts/check_parallel.sh
// tests/occupancy.c eval/runtime/occupancy_main.c; in CI also POLICY=gated
// P05_FLAGS=-machine=tests/Inputs/occupancy.json, whose saturation term adds
// `P >= S || ...` tests to the guards): every function at sizes on both
// sides of them (P = n * m and n * 512 reach S = 4096 at n = m = 512, R at
// any m, o_flat from n = 2048). Output must match the sequential build bit
// for bit.
#include <stdio.h>
#include SRC
static FILE *out;
static void fill(void) {
  for (int i = 0; i < N; i++) {
    x[i] = i % 7 * 0.125;
    for (int j = 0; j < N; j++)
      A[i][j] = (i + j) % 13 * 0.5, B[i][j] = (i * j) % 11 * 0.25;
  }
  for (int i = 0; i < R; i++)
    for (int j = 0; j < 64; j++) W[i][j] = (i + 3 * j) % 9 * 0.125;
  for (int i = 0; i < (1 << 20); i++) bigo[i] = i % 17, big[i] = 0;
}
static void dump(void) {
  fwrite(A, sizeof A, 1, out); fwrite(B, sizeof B, 1, out);
  fwrite(W, sizeof W, 1, out); fwrite(big, sizeof big, 1, out);
}
int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int sizes[] = {N, 200, 33, 1, 0};
  for (int s = 0; s < 5; s++) {
    const int n = sizes[s];
    fill(); o_tri(n); dump();
    fill(); o_collapse(n, n); dump();
    fill(); o_collapse(n, 7); dump();
    fill(); o_collapse_const(n); dump();
    fill(); o_rows(); dump();
    fill(); o_const_small(n); dump();
    fill(); o_const_large(n < 64 ? n : 64); dump();
    fill(); o_flat(n); dump();
    fill(); o_flat(n << 11); dump();
    fill(); o_steps(3, n); dump();
    fill(); o_stride(n); dump();
    fill(); o_down(n); dump();
  }
  fclose(out);
  return 0;
}
