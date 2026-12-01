// Runtime check for tests/iterlocals.c (scripts/check_parallel.sh
// tests/iterlocals.c eval/runtime/iterlocals_main.c). The SAFE loops run in
// parallel under -policy all-cpu and must give the sequential results bit
// for bit; the twins run sequentially. n_outwrite and n_outptr are also
// called with the output buffer INSIDE the table, the overlap that keeps
// them sequential.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include SRC

static FILE *out;
static void dump(const void *p, size_t bytes) { fwrite(p, 1, bytes, out); }

static int by_e(const void *a, const void *b) {
  double x = ((const Pt *)a)->e, y = ((const Pt *)b)->e;
  return (x > y) - (x < y);
}

int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const long len = 5000;
  const int n = 20000;
  Pt *grid = malloc(sizeof(Pt) * (size_t)(len + 2 * n + 2));
  unsigned long s = 12345;
  for (long k = 0; k < len; k++) {
    grid[k].e = il_rand(&s);
    grid[k].x = il_rand(&s);
    grid[k].y = il_rand(&s);
  }
  qsort(grid, (size_t)len, sizeof(Pt), by_e);
  Table t = {grid, len};

  unsigned long ev = s_event(t, n);
  dump(&ev, sizeof ev);
  unsigned long hi = s_history(&t, n / 10, 10);
  dump(&hi, sizeof hi);
  long pa = s_param(grid, len, n);
  dump(&pa, sizeof pa);

  double *o = malloc(sizeof(double) * (size_t)n);
  n_outwrite(t, o, n);
  dump(o, sizeof(double) * (size_t)n);
  long g = n_global(t, n);
  dump(&g, sizeof g);
  dump(&calls, sizeof calls);
  long st = n_static(t, n);
  dump(&st, sizeof st);
  long ia = n_ivaddr(t, n);
  dump(&ia, sizeof ia);
  double *buf = malloc(sizeof(double) * (size_t)(2 * n));
  long op = n_outptr(t, buf, n);
  dump(&op, sizeof op);
  dump(buf, sizeof(double) * (size_t)(2 * n));
  long sl = n_static_local(t, n);
  dump(&sl, sizeof sl);
  for (int k = 0; k < n; k++)
    o[k] = (double)(k % 97);
  double **slots = malloc(sizeof(double *) * (size_t)n);
  for (int k = 0; k < n; k++)
    slots[k] = &o[n - 1 - k];
  n_slots(o, slots, n);
  dump(o, sizeof(double) * (size_t)n);

  // The overlaps: outputs written into the table the loop searches.
  Table big = {grid, len + 2 * n};
  for (long k = len; k < len + 2 * n + 2; k++)
    grid[k] = (Pt){1.0 + (double)k, 0.5, 0.25};
  n_outwrite(big, (double *)(grid + len), n / 8);
  dump(grid, sizeof(Pt) * (size_t)(len + 2 * n + 2));
  long op2 = n_outptr(big, (double *)(grid + len), n / 8);
  dump(&op2, sizeof op2);
  dump(grid, sizeof(Pt) * (size_t)(len + 2 * n + 2));
  fclose(out);
  return 0;
}
