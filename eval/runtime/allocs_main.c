// Runtime check for tests/allocs.c (P05_FLAGS=-whole-program
// scripts/check_parallel.sh tests/allocs.c eval/runtime/allocs_main.c).
// Every struct comes from the fixture's own create functions (the driver
// never stores a pointer into one, so the fixture's assignments are all of
// them, as -whole-program declares). In the twins the two fields are one
// array, and the indirect read idx[i] = i + 1 makes the loop carry a
// dependence: wrongly run in parallel, the result differs.
#include <stdio.h>
#include <stdlib.h>

#include SRC

static unsigned long long seed = 0xD1B54A32D192ED03ULL;
static long rnd(void) {
  seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
  return (long)(seed % 1000);
}
static FILE *out;
static void dump(const void *p, size_t bytes) { fwrite(p, 1, bytes, out); }

#define FILL(t, n)                                                          \
  do {                                                                      \
    for (int i = 0; i < (n); i++) {                                         \
      (t)->u[i] = (double)rnd();                                            \
      (t)->v[i] = (double)rnd();                                            \
      (t)->idx[i] = i + 1 < (n) ? i + 1 : i;                                \
    }                                                                       \
  } while (0)

int main(int argc, char **argv) {
  out = fopen(argv[1], "wb");
  const int n = 20000;
  struct sim *s = sim_create(n);
  s->spc[0].mass = 1.5;
  s->spc[1].mass = 2.5;
  for (int i = 0; i < n; i++) {
    s->at->sp[i] = (int)(rnd() % 2);
    for (int k = 0; k < 3; k++) {
      s->at->r[i][k] = (double)rnd();
      s->at->p[i][k] = (double)rnd();
      s->at->f[i][k] = (double)rnd();
    }
  }
  a_advance(s, 0.25);
  dump(s->at->r, sizeof(real3) * n);
  a_zero(s);
  dump(s->at->f, sizeof(real3) * n);
  dump(s->at->U, sizeof(double) * n);
  sim_grow(s, n);
  dump(s->at->U, sizeof(double) * n);

  double *shared = malloc(sizeof(double) * n);
  for (int i = 0; i < n; i++) shared[i] = (double)rnd();
  struct ext *e = ext_create(n, shared);
  for (int i = 0; i < n; i++) e->idx[i] = i + 1 < n ? i + 1 : i;
  a_ext(e);
  dump(shared, sizeof(double) * n);

  struct pair *q = pair_create(n);
  for (int i = 0; i < n; i++) {
    q->x[i] = (double)rnd();
    q->idx[i] = i + 1 < n ? i + 1 : i;
  }
  a_pair(q);
  dump(q->y, sizeof(double) * n);

  struct raw *t1 = raw_create(n);
  FILL(t1, n);
  a_raw(t1);
  dump(t1->v, sizeof(double) * n);

  struct cb *t2 = cb_create(n);
  FILL(t2, n);
  a_cb(t2);
  dump(t2->v, sizeof(double) * n);

  struct addr *t3 = addr_create(n);
  FILL(t3, n);
  a_addr(t3);
  dump(t3->v, sizeof(double) * n);

  struct pool *t4 = pool_create(n);
  FILL(t4, n);
  a_pool(t4);
  dump(t4->v, sizeof(double) * n);

  // Review regressions: in each, v and u end up one array.
#define RUN(T, create, kernel)                                              \
  do {                                                                      \
    struct T *t = create(n);                                                \
    for (int i = 0; i < n; i++) {                                           \
      t->u[i] = (double)rnd();                                              \
      t->idx[i] = i + 1 < n ? i + 1 : i;                                    \
    }                                                                       \
    kernel(t);                                                              \
    dump(t->v, sizeof(double) * n);                                         \
  } while (0)
  RUN(ch, ch_create, a_ch);
  RUN(fm, fm_create, a_fm);
  RUN(pv, pv_create, a_pv);
  RUN(ip, ip_create, a_ip);
  RUN(pa, pa_create, a_pa);
  RUN(cc, cc_create, a_cc);
  RUN(rw, rw_create, a_rw);
  other();

  fclose(out);
  return 0;
}
