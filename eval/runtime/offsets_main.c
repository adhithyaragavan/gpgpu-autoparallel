// Runtime check for tests/offsets.c (scripts/check_parallel.sh
// tests/offsets.c eval/runtime/offsets_main.c). Every box loop runs with
// counts within capacity (the inspector passes, the loop runs in parallel)
// and with some boxes over capacity (box b's slots then reach box b + 1's:
// in parallel they would race, so the inspector must fail). Full and
// over-full boxes sit on every 16th boundary, so some land on the edge of a
// thread's chunk.
#include <stdio.h>
#include <stdlib.h>

#include SRC

static unsigned long long seed = 0x9E3779B97F4A7C15ULL;
static long rnd(void) {
  seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
  return (long)(seed % 1000);
}
static FILE *out;
static void dump(const void *p, size_t bytes) { fwrite(p, 1, bytes, out); }

int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int nb = 512;
  // Room for o_stride's reach (2*M*b + na[b]) and every spill.
  const size_t slots = 2 * (size_t)M * nb + 4 * M;
  double *U = malloc(sizeof(double) * slots);
  double *V = malloc(sizeof(double) * slots);
  double (*f)[3] = malloc(sizeof(double[3]) * slots);
  double (*r)[3] = malloc(sizeof(double[3]) * slots);
  int *na = malloc(sizeof(int) * nb);
  int **nbr = malloc(sizeof(int *) * nb);
  int **tab = malloc(sizeof(int *) * nb);
  int **outp = malloc(sizeof(int *) * nb);
  int *cnt = malloc(sizeof(int) * nb);
  unsigned *ucnt = malloc(sizeof(unsigned) * nb);
  char *c = malloc(nb);
  for (int b = 0; b < nb; b++) {
    nbr[b] = malloc(sizeof(int) * 27);
    for (int t = 0; t < 27; t++)
      nbr[b][t] = (int)((b + rnd()) % nb);
    tab[b] = malloc(sizeof(int) * 4);
    for (int k = 0; k < 4; k++) tab[b][k] = (int)(rnd() % 3);
  }
  for (int over = 0; over < 3; over++) {
    for (size_t i = 0; i < slots; i++) {
      U[i] = (double)rnd(); V[i] = (double)rnd();
      for (int m = 0; m < 3; m++) {
        f[i][m] = (double)rnd(); r[i][m] = (double)rnd() / 100.0;
      }
    }
    for (int b = 0; b < nb; b++) na[b] = (int)(rnd() % (M + 1));
    // over: 0 = within capacity, 1 = exactly M (o_le's limit is M - 1),
    // 2 = over capacity.
    for (int b = 15; b + 1 < nb; b += 16)
      na[b] = over == 2 ? M + 5 : over == 1 ? M : M - 1;
    o_force(nb, na, nbr, f, U, (const double (*)[3])r);
    dump(U, sizeof(double) * slots); dump(f, sizeof(double[3]) * slots);
    o_direct(nb, na, U); dump(U, sizeof(double) * slots);
    o_le(nb, na, U); dump(U, sizeof(double) * slots);
    // Boxes of 32: counts up to 32 pass.
    {
      int *n32 = malloc(sizeof(int) * nb);
      for (int b = 0; b < nb; b++) n32[b] = na[b] / 2 + (over == 2 ? 2 : 0);
      o_small(nb, n32, U); dump(U, sizeof(double) * slots);
      free(n32);
    }
    o_table(nb, tab, U); dump(U, sizeof(double) * slots);
    o_changed(nb, na, U); dump(U, sizeof(double) * slots);
    o_next(nb, na, U, V); dump(U, sizeof(double) * slots);
    o_past(nb, na, U); dump(U, sizeof(double) * slots);
    o_stride(nb, na, U); dump(U, sizeof(double) * slots);
    {
      int *nc = malloc(sizeof(int) * nb);
      for (int b = 0; b < nb; b++) nc[b] = na[b];
      o_writes_counts(nb, nc, U); dump(U, sizeof(double) * slots);
      dump(nc, sizeof(int) * nb);
      free(nc);
    }
    for (int b = 0; b < nb; b++) { cnt[b] = (int)rnd(); ucnt[b] = (unsigned)rnd(); }
    o_table_int(nb, tab, cnt); dump(cnt, sizeof(int) * nb);
    o_table_unsigned(nb, tab, ucnt); dump(ucnt, sizeof(unsigned) * nb);
    o_table_char(nb, tab, c); dump(c, nb);
    o_table_ptrs(nb, tab, outp);
    for (int b = 0; b < nb; b++) {
      long d = (long)(outp[b] - tab[b]);
      dump(&d, sizeof d);
    }
  }
  // Tables whose rows are the written arrays: an int row that is cnt itself
  // (o_table_int must stay sequential).
  for (int b = 0; b < nb; b++) { cnt[b] = b % 3; tab[b] = cnt + (b + 1) % nb; }
  o_table_int(nb, tab, cnt); dump(cnt, sizeof(int) * nb);
  for (int b = 0; b < nb; b++) { ucnt[b] = b % 3; tab[b] = (int *)(ucnt + (b + 1) % nb); }
  o_table_unsigned(nb, tab, ucnt); dump(ucnt, sizeof(unsigned) * nb);
  // Review regressions.
  for (size_t i = 0; i < slots; i++) U[i] = (double)(i % 13);
  o_half(nb, U); dump(U, sizeof(double) * slots);
  for (int b = 0; b < nb; b++) { cnt[b] = b % 3; tab[b] = cnt + (b + 1) % nb; }
  o_callee_write(nb, tab, cnt, U); dump(cnt, sizeof(int) * nb);
  dump(U, sizeof(double) * nb);
  for (int b = 0; b < nb; b++) { cnt[b] = b % 3; tab[b] = cnt + (b + 1) % nb; }
  o_callee_read(nb, tab, cnt); dump(cnt, sizeof(int) * nb);
  {
    // Rows that are the written floats / vectors themselves.
    float *wf = calloc(2 * (size_t)nb + 8, sizeof(float));
    for (int b = 0; b < nb; b++) tab[b] = (int *)(wf + b + 1);
    o_may_alias(nb, (o_mfloat *)wf, tab); dump(wf, sizeof(float) * nb);
    o_v4 *wv = calloc((size_t)nb + 1, sizeof(o_v4));
    for (int b = 0; b < nb; b++) tab[b] = (int *)(wv + b + 1);
    o_vector(nb, wv, tab); dump(wv, sizeof(o_v4) * nb);
    for (int k = 0; k < 2 * nb + 8; k++) wf[k] = (float)(k % 5);
    float _Complex **ct = malloc(sizeof(float _Complex *) * nb);
    for (int b = 0; b < nb; b++) ct[b] = (float _Complex *)(wf + 2 * b + 2);
    o_complex(nb, wf, ct); dump(wf, sizeof(float) * 2 * nb);
    free(ct); free(wv); free(wf);
  }
  // Time steps over 100000 boxes: big enough for the gated policy to pick
  // the GPU for o_steps' first loop.
  {
    const int nbig = 100000;
    int *nn = malloc(sizeof(int) * nbig);
    double *UU = calloc(nbig, sizeof(double));
    for (int b = 0; b < nbig; b++) nn[b] = M;
    o_steps(4, nbig, nn, UU);
    dump(UU, sizeof(double) * nbig); dump(nn, sizeof(int) * nbig);
    free(UU); free(nn);
  }
  fclose(out);
  return 0;
}
