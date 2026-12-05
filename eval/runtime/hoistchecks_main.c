// Runtime check for tests/hoistchecks.c (scripts/check_parallel.sh
// tests/hoistchecks.c eval/runtime/hoistchecks_main.c; OFFLOAD=1 in Docker,
// naive and gated). Every function runs with its arrays apart (the region
// holds them on the device), identical, overlapping by one element and by
// half (the region's condition is false: nothing is mapped, and each loop
// runs its host version, guarded or plain), at sizes on both sides of the
// map guards. Output must match the sequential build bit for bit.
#include <stdio.h>
#include <string.h>
#include SRC

#define M 40000
static double x[3 * M + 8];
static double ob[M + 8];  // the review cases' restrict o, apart from x
static double r[2 * M + 8][64];
static FILE *out;

static void fill(void) {
  for (int i = 0; i < 3 * M + 8; i++) x[i] = (i % 97) * 0.5 - 7.0;
  for (int i = 0; i < M + 8; i++) ob[i] = (i % 89) * 0.25;
  for (int i = 0; i < 2 * M + 8; i++)
    for (int j = 0; j < 64; j++) r[i][j] = (i + 3 * j) % 13;
}
static void dump(void) { fwrite(x, sizeof x, 1, out); fwrite(ob, sizeof ob, 1, out); }
static void dumpr(void) { fwrite(r, sizeof r, 1, out); }

typedef void (*pair_fn)(double *, double *, int, int);

static void pairs(pair_fn f, int n, int steps) {
  fill(); f(x, x + M + 3, n, steps); dump();  // apart
  fill(); f(x, x, n, steps); dump();          // identical
  fill(); f(x, x + 1, n, steps); dump();      // one element over
  fill(); f(x + 1, x, n, steps); dump();
  fill(); f(x, x + n / 2, n, steps); dump();  // half
  fill(); f(x, x + n, n, steps); dump();      // adjacent: apart
}

int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int sizes[] = {M, 5000, 37, 3, 2, 1, 0};
  for (int s = 0; s < 7; s++) {
    const int n = sizes[s];
    pairs(hc_time, n, 3);
    pairs(hc_time, n, 0);
    pairs(hc_host, n, 2);
    pairs(hc_macro, n, 2);
    pairs(hc_label, n, 2);
    fill(); hc_run(x, x + M + 3, n); dump();
    fill(); hc_run(x, x, n); dump();
    fill(); hc_run(x + 1, x, n); dump();
    fill(); hc_run(x, x + n, n); dump();
    fill(); hc_reads(x, x + M, x + 2 * M + 4, n, 2); dump();  // apart
    fill(); hc_reads(x, x + 1, x + 2 * M + 4, n, 2); dump();  // p, q overlap
    fill(); hc_reads(x, x, x + 2 * M + 4, n, 2); dump();
    // Review cases: restrict pairs that are legal to alias (q only reads
    // what p never writes).
    double *o = ob;
    fill(); hc_ownpair(x, x + 2 * n + 1, o, n, 2); dump();      // apart
    fill(); hc_ownpair(x, x, o, n, 2); dump();                  // q == p (reads only)
    double *u = x + M, *w = x + M + 1;                          // u, w overlap
    fill(); hc_hullpair(x, x + 2 * n + 1, o, u, w, n < M / 4 ? n : M / 4, 2); dump();
    fill(); hc_hullpair(x, x + n + n / 2, o, x + M + 3 * (M / 8), x + M + 3 * (M / 8) + (M / 4) + 1,
                        n < M / 8 ? n : M / 8, 2); dump();      // q in what p only reads
    fill(); hc_redef(x, x + M + 5, n, 3, 0); dump();
    fill(); hc_redef(x, x + M + 5, n, 3, 2); dump();
    fill(); hc_hostmacro(x, x + 2 * n + 1, n, 3); dump();
    fill(); hc_hostmacro(x, x + n, n, 3); dump();
    int rows = n < M ? n : M;
    fill(); hc_rows(rows, r, r + M + 2, 2); dumpr();            // apart
    fill(); hc_rows(rows, r, r, 2); dumpr();                    // identical
    fill(); hc_rows(rows, r, r + 1, 2); dumpr();                // one row over
    fill(); hc_rows(rows, r + 1, r, 2); dumpr();
    fill(); hc_rows(rows, r, (double (*)[64])&r[0][32], 2); dumpr();  // half a row
  }
  fclose(out);
  return 0;
}
