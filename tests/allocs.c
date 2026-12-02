// RUN: %p05 -whole-program %s -- %cflags | FileCheck %s
// CHECK: Analyzed 18 loop(s).
// Phase 3.2: field-sensitive allocation classes (-field-allocs, only with
// -whole-program). A struct pointer field whose every value is a fresh
// allocation (or null, or another such field's value) points only into the
// allocations of its class, so two field paths whose last fields are in
// different classes never overlap. The shape is CoMD's: a simulation struct
// whose atoms arrays are each malloc'ed once (here through a wrapper that
// only returns fresh memory), read through an indirect subscript (species)
// that no run-time check can bound.
//
// Kernels take a single struct pointer: with -whole-program a function's
// pointer parameters are proven disjoint from its visible calls, and the
// runtime driver's calls are not visible. The driver only calls the create
// functions below and stores numbers.
// Every SAFE case has a twin that must not be. Also RUN by
// scripts/check_parallel.sh with eval/runtime/allocs_main.c
// (P05_FLAGS=-whole-program).

#include <stdlib.h>
#include <string.h>

typedef double real3[3];

struct species { double mass; int z; };
struct atoms { real3 *r, *p, *f; double *U; int *sp; };
struct sim { struct atoms *at; struct species *spc; int n; };

// Only ever returns fresh memory.
static void *xmalloc(size_t n) { return n ? malloc(n) : NULL; }

struct sim *sim_create(int n) {
  struct sim *s = malloc(sizeof *s);
  s->n = n;
  s->at = xmalloc(sizeof *s->at);
  s->at->r = xmalloc(n * sizeof(real3));
  s->at->p = xmalloc(n * sizeof(real3));
  s->at->f = xmalloc(n * sizeof(real3));
  s->at->U = calloc(n, sizeof(double));
  s->at->sp = xmalloc(n * sizeof(int));
  s->spc = xmalloc(2 * sizeof(struct species));
  return s;
}

void sim_grow(struct sim *s, int n) {
  s->at->U = realloc(s->at->U, n * sizeof(double));
}

// --- SAFE -------------------------------------------------------------------

// Positions advance by momenta over each atom's species mass: the species
// read has an indirect subscript, so only the classes keep it apart from r.
void a_advance(struct sim *s, double dt) {
  // CHECK: allocs.c:[[#LOOP0:@LINE+24]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 12 (11 affine){{$}}
  // CHECK-NEXT: R s->n : [0]{{$}}
  // CHECK-NEXT: R s->spc[s->at->sp[i]] : non-affine: subscript reads memory ('s->at->sp[i]'){{$}}
  // CHECK-NEXT: R s->spc : [0]{{$}}
  // CHECK-NEXT: R s->at->sp[i] : [i]{{$}}
  // CHECK-NEXT: R s->at->sp : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: RW s->at->r[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R s->at->r : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: R s->at->p[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R s->at->p : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 9 pair(s), 9 independent (1 SIV, 8 type){{$}}
  // CHECK: alias      : 's->spc' and 's->at->r' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
  // CHECK: alias      : 's->at->sp' and 's->at->r' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 's->at->r' and 's->at->p' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
  // CHECK: profitability : CPU_PARALLEL if (s->n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < s->n; i++) {
    double inv = 1.0 / s->spc[s->at->sp[i]].mass;
    // CHECK: allocs.c:[[#LOOP1:@LINE+16]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 3{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP0]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, k{{$}}
    // CHECK: accesses   : 6 (6 affine){{$}}
    // CHECK-NEXT: RW s->at->r[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R s->at->r : [0]{{$}}
    // CHECK-NEXT: R s->at : [0]{{$}}
    // CHECK-NEXT: R s->at->p[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R s->at->p : [0]{{$}}
    // CHECK-NEXT: R s->at : [0]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
    // CHECK: alias      : 's->at->r' and 's->at->p' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < 3; k++)
      s->at->r[i][k] += dt * s->at->p[i][k] * inv;
  }
}

// Two double arrays: apart statically (no run-time check).
void a_zero(struct sim *s) {
  // CHECK: allocs.c:[[#LOOP2:@LINE+22]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 10 (10 affine){{$}}
  // CHECK-NEXT: R s->n : [0]{{$}}
  // CHECK-NEXT: W s->at->U[i] : [i]{{$}}
  // CHECK-NEXT: R s->at->U : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: W s->at->f[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R s->at->f : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: R s->at->r[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R s->at->r : [0]{{$}}
  // CHECK-NEXT: R s->at : [0]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 16 pair(s), 16 independent (2 SIV, 14 type){{$}}
  // CHECK: alias      : 's->at->U' and 's->at->f' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
  // CHECK: alias      : 's->at->U' and 's->at->r' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
  // CHECK: alias      : 's->at->f' and 's->at->r' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
  // CHECK: profitability : CPU_PARALLEL if (s->n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < s->n; i++) {
    s->at->U[i] = 0.0;
    // CHECK: allocs.c:[[#LOOP3:@LINE+16]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 3{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP2]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, k{{$}}
    // CHECK: accesses   : 6 (6 affine){{$}}
    // CHECK-NEXT: W s->at->f[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R s->at->f : [0]{{$}}
    // CHECK-NEXT: R s->at : [0]{{$}}
    // CHECK-NEXT: R s->at->r[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R s->at->r : [0]{{$}}
    // CHECK-NEXT: R s->at : [0]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
    // CHECK: alias      : 's->at->f' and 's->at->r' can't overlap (pointer fields that only ever hold allocations of their own){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < 3; k++)
      s->at->f[i][k] = s->at->r[i][k] * 0.0;
  }
}

// --- NOT SAFE ---------------------------------------------------------------

// A field that gets a parameter's value: anything the caller has.
struct ext { double *a, *b; int *idx; int n; };

struct ext *ext_create(int n, double *shared) {
  struct ext *e = malloc(sizeof *e);
  e->n = n;
  e->a = shared;
  e->b = shared;
  e->idx = malloc(n * sizeof(int));
  return e;
}

void a_ext(struct ext *e) {
  // CHECK: allocs.c:[[#LOOP4:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R e->n : [0]{{$}}
  // CHECK-NEXT: W e->a[i] : [i]{{$}}
  // CHECK-NEXT: R e->a : [0]{{$}}
  // CHECK-NEXT: R e->b[e->idx[i]] : non-affine: subscript reads memory ('e->idx[i]'){{$}}
  // CHECK-NEXT: R e->b : [0]{{$}}
  // CHECK-NEXT: R e->idx[i] : [i]{{$}}
  // CHECK-NEXT: R e->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 'e->a' and 'e->b' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 'e->b' it touches is unknown: e->b[e->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 'e->a' and 'e->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < e->n; i++)
    e->a[i] = e->b[e->idx[i]] + 1.0;
}

// Two fields joined by a copy: one class.
struct pair { double *x, *y; int *idx; int n; };

struct pair *pair_create(int n) {
  struct pair *q = malloc(sizeof *q);
  q->n = n;
  q->x = malloc(n * sizeof(double));
  q->y = q->x;
  q->idx = malloc(n * sizeof(int));
  return q;
}

void a_pair(struct pair *q) {
  // CHECK: allocs.c:[[#LOOP5:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R q->n : [0]{{$}}
  // CHECK-NEXT: W q->y[i] : [i]{{$}}
  // CHECK-NEXT: R q->y : [0]{{$}}
  // CHECK-NEXT: R q->x[q->idx[i]] : non-affine: subscript reads memory ('q->idx[i]'){{$}}
  // CHECK-NEXT: R q->x : [0]{{$}}
  // CHECK-NEXT: R q->idx[i] : [i]{{$}}
  // CHECK-NEXT: R q->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 'q->y' and 'q->x' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 'q->x' it touches is unknown: q->x[q->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 'q->y' and 'q->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < q->n; i++)
    q->y[i] = q->x[q->idx[i]] + 1.0;
}

// Raw memory: a byte copy inside the struct makes v hold u's value.
struct raw { double *u, *v; int *idx; int n; };

struct raw *raw_create(int n) {
  struct raw *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  void *bytes = t;
  memcpy((char *)bytes + sizeof(double *), bytes, sizeof(double *));
  return t;
}

void a_raw(struct raw *t) {
  // CHECK: allocs.c:[[#LOOP6:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// Raw memory through a callback: a char store reaches the struct through
// a function pointer's void * parameter.
struct cb { double *u, *v; int *idx; int n; };

static void cb_copy(void *d) {
  char *c = d;
  // CHECK: allocs.c:[[#LOOP7:@LINE+11]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 8{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W c[sizeof(double *) + k] : [k + 8]{{$}}
  // CHECK-NEXT: R c[k] : [k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (size_t k = 0; k < sizeof(double *); k++)
    c[sizeof(double *) + k] = c[k];
}

struct cb *cb_create(int n) {
  struct cb *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  void (*fn)(void *) = cb_copy;
  fn(t);
  return t;
}

void a_cb(struct cb *t) {
  // CHECK: allocs.c:[[#LOOP8:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// A field whose address is taken: written through a double **.
struct addr { double *u, *v; int *idx; int n; };

static void set_to(double **dst, double *src) { *dst = src; }

struct addr *addr_create(int n) {
  struct addr *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  set_to(&t->v, t->u);
  t->idx = malloc(n * sizeof(int));
  return t;
}

void a_addr(struct addr *t) {
  // CHECK: allocs.c:[[#LOOP9:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// A function that returns memory it keeps: not fresh.
struct pool { double *u, *v; int *idx; int n; };

static double *pool_store;
static double *pool_get(int n) {
  if (!pool_store)
    pool_store = malloc(n * sizeof(double));
  return pool_store;
}

struct pool *pool_create(int n) {
  struct pool *t = malloc(sizeof *t);
  t->n = n;
  t->u = pool_get(n);
  t->v = pool_get(n);
  t->idx = malloc(n * sizeof(int));
  return t;
}

void a_pool(struct pool *t) {
  // CHECK: allocs.c:[[#LOOP10:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// --- Review regressions (2026-12-02): each must not be SAFE -----------------
// (fields made the same object by an assignment's value, a store through
// the struct converted to its first member's type, a callee storing through
// a void * parameter, memcpy through a function pointer, a `double **` view
// of the struct, a block-scope record of the same name).

// 1. Chained assignment: both fields get one allocation.
struct ch { double *u, *v; int *idx; int n; };
struct ch *ch_create(int n) {
  struct ch *t = malloc(sizeof *t);
  t->n = n;
  t->u = t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  return t;
}
void a_ch(struct ch *t) {
  // CHECK: allocs.c:[[#LOOP11:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// 2. Store through the struct pointer converted to its first member's type.
struct fm { double *u, *v; int *idx; int n; };
struct fm *fm_create(int n) {
  struct fm *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  *(double **)t = t->v;
  return t;
}
void a_fm(struct fm *t) {
  // CHECK: allocs.c:[[#LOOP12:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// 3. Through a function with a body storing via a void * parameter.
struct pv { double *u, *v; int *idx; int n; };
static void put(void *d, double *s) { *(double **)d = s; }
struct pv *pv_create(int n) {
  struct pv *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  put(t, t->v);
  return t;
}
void a_pv(struct pv *t) {
  // CHECK: allocs.c:[[#LOOP13:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// 4. memcpy called through a function pointer.
struct ip { double *u, *v; int *idx; int n; };
struct ip *ip_create(int n) {
  struct ip *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  void *(*cp)(void *, const void *, size_t) = memcpy;
  cp((char *)t + sizeof(double *), t, sizeof(double *));
  return t;
}
void a_ip(struct ip *t) {
  // CHECK: allocs.c:[[#LOOP14:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// 5. Store through a double ** obtained by pointer arithmetic on the first
// member's address-free conversion.
struct pa { double *u, *v; int *idx; int n; };
struct pa *pa_create(int n) {
  struct pa *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  t->v = malloc(n * sizeof(double));
  double **slots = (double **)t;
  slots[1] = slots[0];
  return t;
}
void a_pa(struct pa *t) {
  // CHECK: allocs.c:[[#LOOP15:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

// 6. Field from a fresh wrapper assigned to two fields via a ?: of assignments.
struct cc { double *u, *v; int *idx; int n; };
struct cc *cc_create(int n) {
  struct cc *t = malloc(sizeof *t);
  t->n = n;
  t->idx = malloc(n * sizeof(int));
  t->v = (t->u = malloc(n * sizeof(double))) + 0;
  return t;
}
void a_cc(struct cc *t) {
  // CHECK: allocs.c:[[#LOOP16:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}

struct rw { double *u, *v; int *idx; int n; };
struct rw *rw_create(int n) {
  struct rw *t = malloc(sizeof *t);
  t->n = n;
  t->u = malloc(n * sizeof(double));
  t->v = malloc(n * sizeof(double));
  t->idx = malloc(n * sizeof(int));
  memcpy((char *)t + sizeof(double *), t, sizeof(double *));
  return t;
}
void other(void) {
  struct rw { int *k; } q;
  int z;
  q.k = &z;
  memset(&q, 0, sizeof q);
  void *p = &q;
  (void)p;
  char *c = (char *)&q;
  c[0] = 0;
}
void a_rw(struct rw *t) {
  // CHECK: allocs.c:[[#LOOP17:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 7 (6 affine){{$}}
  // CHECK-NEXT: R t->n : [0]{{$}}
  // CHECK-NEXT: W t->v[i] : [i]{{$}}
  // CHECK-NEXT: R t->v : [0]{{$}}
  // CHECK-NEXT: R t->u[t->idx[i]] : non-affine: subscript reads memory ('t->idx[i]'){{$}}
  // CHECK-NEXT: R t->u : [0]{{$}}
  // CHECK-NEXT: R t->idx[i] : [i]{{$}}
  // CHECK-NEXT: R t->idx : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 't->v' and 't->u' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 't->u' it touches is unknown: t->u[t->idx[i]] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (1 SIV, 4 type){{$}}
  // CHECK: alias      : 't->v' and 't->idx' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < t->n; i++)
    t->v[i] = t->u[t->idx[i]] + 1.0;
}
