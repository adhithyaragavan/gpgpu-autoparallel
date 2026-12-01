// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 11 loop(s).
// Phase 3.2: objects created inside each iteration (-iter-locals). An object
// declared in the loop body (automatic, not a pointer) is a new object in
// every iteration, so
//   1. a field path (loaded from memory the loop doesn't change) can't point
//      into it: the pointer was formed before the object existed;
//   2. when every write in the loop is to such objects (plus the loop's own
//      non-address-taken scalars), a read of memory the analysis can't name
//      can't meet another iteration's write.
// The shape is XSBench's lookup loop: per-lookup locals filled by a callee
// that reads a table through a pointer it computes (a binary search).
// Every SAFE case has a twin that must not be. Also RUN by
// scripts/check_parallel.sh with eval/runtime/iterlocals_main.c.

typedef struct { double e, x, y; } Pt;
typedef struct { Pt *grid; long len; } Table;

static unsigned long calls;

// The point below q (a pointer the caller can't name).
static const Pt *il_find(const Pt *g, long n, double q) {
  long lo = 0, hi = n - 1;
  while (hi - lo > 1) {
    long m = lo + (hi - lo) / 2;
    if (g[m].e > q)
      hi = m;
    else
      lo = m;
  }
  return &g[lo];
}

static void il_lookup(const Pt *g, long n, double q, double *v) {
  const Pt *lo = il_find(g, n, q);
  const Pt *hi = lo + 1;
  double f = (hi->e - q) / (hi->e - lo->e + 1.0);
  v[0] = hi->x - f * (hi->x - lo->x);
  v[1] = hi->y - f * (hi->y - lo->y);
}

static double il_rand(unsigned long *s) {
  *s = *s * 6364136223846793005UL + 1442695040888963407UL;
  return (double)(*s >> 11) / 9007199254740992.0;
}

static void il_counted(const Pt *g, long n, double q, double *v) {
  calls++;
  il_lookup(g, n, q, v);
}

static void il_remember(const Pt *g, long n, double q, double *v) {
  static double last;
  il_lookup(g, n, q + last, v);
  last = v[0];
}

static const int *il_same(const int *p) { return p; }

// --- SAFE -------------------------------------------------------------------

// XSBench's event loop: a struct passed by value, a seed and a result
// vector per iteration, a reduction.
unsigned long s_event(Table t, int n) {
  unsigned long ver = 0;
  // CHECK: iterlocals.c:[[#LOOP0:@LINE+32]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_rand reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 18 (7 affine){{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: W il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent; 10 on loop-private arrays skipped; 9 read(s) of unnamed memory: the loop writes only objects created inside each iteration{{$}}
  // CHECK: scalars    : reduction(+: ver){{$}}
  // CHECK: alias      : 'seed' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: alias      : 'v' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < n; i++) {
    unsigned long seed = 977UL * (unsigned long)i + 1;
    double q = il_rand(&seed);
    double v[2] = {0};
    il_lookup(t.grid, t.len, q, v);
    ver += v[0] > v[1] ? 1 : 2;
  }
  return ver;
}

// History-based: a sequential inner chain per particle, the table through a
// pointer to the struct, the counter declared at the top.
unsigned long s_history(const Table *t, int n, int steps) {
  unsigned long ver = 0;
  int p;
  // CHECK: iterlocals.c:[[#LOOP1:@LINE+39]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : p{{$}}
  // CHECK: il_rand reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 24 (13 affine){{$}}
  // CHECK-NEXT: R t->grid : [0]{{$}}
  // CHECK-NEXT: R t->len : [0]{{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: W il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: W il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 6 pair(s), 6 independent (6 type); 20 on loop-private arrays skipped; 9 read(s) of unnamed memory: the loop writes only objects created inside each iteration{{$}}
  // CHECK: scalars    : reduction(+: ver){{$}}
  // CHECK: alias      : 'seed' and 't->grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: alias      : 'v' and 't->grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (5 + 23 * (double)(steps)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: 'seed' is a variable declared inside the loop -> CPU_PARALLEL, which needs no map{{$}}
  for (p = 0; p < n; p++) {
    unsigned long seed = 31UL * (unsigned long)p + 7;
    double q = il_rand(&seed);
    // CHECK: iterlocals.c:[[#LOOP2:@LINE+35]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP1]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : p, k{{$}}
    // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
    // CHECK: il_rand reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
    // CHECK: accesses   : 21 (10 affine){{$}}
    // CHECK-NEXT: R t->grid : [0]{{$}}
    // CHECK-NEXT: R t->len : [0]{{$}}
    // CHECK-NEXT: R v[0] : [0]{{$}}
    // CHECK-NEXT: R v[1] : [1]{{$}}
    // CHECK-NEXT: R v[0] : [0]{{$}}
    // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
    // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
    // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
    // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
    // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
    // CHECK-NEXT: W il_rand(): *s : [0] of 'seed'{{$}}
    // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
    // CHECK-NEXT: R il_rand(): *s : [0] of 'seed'{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - R il_lookup(): hi->e reads memory this analysis cannot name (base pointer 'lo' is set inside the function), which a write in the loop could alias{{$}}
    // CHECK: rejected   : unknown-base, array-dependence, pointer-overlap, scalar-dependence{{$}}
    // CHECK: deps       : 8 pair(s), 5 independent (5 type); 9 on loop-private arrays skipped{{$}}
    // CHECK: alias      : 'v' and 't->grid' can't overlap (one is created inside each iteration){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < steps; k++) {
      double v[2];
      il_lookup(t->grid, t->len, q, v);
      ver += v[0] > v[1] ? 1 : 2;
      q = il_rand(&seed) * 0.5 + (v[0] > 0.5 ? 0.25 : 0.0);
    }
  }
  return ver;
}

// A pointer parameter rather than a path: the unnamed reads are the only
// thing the rule changes.
long s_param(const Pt *g, long len, int n) {
  long hits = 0;
  // CHECK: iterlocals.c:[[#LOOP3:@LINE+27]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 15 (4 affine){{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent; 7 on loop-private arrays skipped; 9 read(s) of unnamed memory: the loop writes only objects created inside each iteration{{$}}
  // CHECK: scalars    : reduction(+: hits){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: il_lookup(): hi->e has no named base -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++) {
    double v[2];
    il_lookup(g, len, (double)i / n, v);
    hits += v[0] > v[1];
  }
  return hits;
}

// --- not SAFE ---------------------------------------------------------------

// The loop also writes an array that outlives the iteration: an unnamed
// read could be reading it.
void n_outwrite(Table t, double *out, int n) {
  // CHECK: iterlocals.c:[[#LOOP4:@LINE+28]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 15 (4 affine){{$}}
  // CHECK-NEXT: W out[i] : [i]{{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R il_lookup(): hi->e reads memory this analysis cannot name (base pointer 'lo' is set inside the function), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base, pointer-overlap{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV); 5 on loop-private arrays skipped{{$}}
  // CHECK: alias      : 'v' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    double v[2];
    il_lookup(t.grid, t.len, (double)i / n, v);
    out[i] = v[0];
  }
}

// A callee writes a global.
long n_global(Table t, int n) {
  long hits = 0;
  // CHECK: iterlocals.c:[[#LOOP5:@LINE+28]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_counted reaches 2 function(s), max depth 2: il_lookup@1, il_find@2{{$}}
  // CHECK: accesses   : 15 (4 affine){{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_counted(): il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_counted(): il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_counted(): il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_counted(): il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - 'il_counted' writes global 'calls'{{$}}
  // CHECK: rejected   : callee-side-effect, unknown-base{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent; 7 on loop-private arrays skipped{{$}}
  // CHECK: alias      : 'v' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    double v[2];
    il_counted(t.grid, t.len, (double)i / n, v);
    hits += v[0] > v[1];
  }
  return hits;
}

// A callee keeps a static between calls: carried.
long n_static(Table t, int n) {
  long hits = 0;
  // CHECK: iterlocals.c:[[#LOOP6:@LINE+29]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_remember reaches 2 function(s), max depth 2: il_lookup@1, il_find@2{{$}}
  // CHECK: accesses   : 16 (5 affine){{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: R il_remember(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_remember(): il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_remember(): il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_remember(): il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_remember(): il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - 'il_remember' writes global 'last'{{$}}
  // CHECK: rejected   : callee-side-effect, unknown-base{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent; 9 on loop-private arrays skipped{{$}}
  // CHECK: alias      : 'v' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    double v[2];
    il_remember(t.grid, t.len, (double)i / n, v);
    hits += v[0] > v[1];
  }
  return hits;
}

// The counter's address is taken: the unnamed read *il_same(pi) is the
// loop's own counter, which each thread has a copy of.
long n_ivaddr(Table t, int n) {
  long sum = 0;
  int i;
  const int *pi = &i;
  // CHECK: iterlocals.c:[[#LOOP7:@LINE+30]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: il_same reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 16 (0 affine){{$}}
  // CHECK-NEXT: R *il_same(pi) : non-affine: dereferences something other than a named pointer plus an offset ('*il_same(pi)'){{$}}
  // CHECK-NEXT: R v[0] : non-affine: induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown; in [0, 1]{{$}}
  // CHECK-NEXT: R v[1] : non-affine: induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown; in [0, 1]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : non-affine: parameter 'v' receives 'v' (induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown); in [0, 1]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : non-affine: parameter 'v' receives 'v' (induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown); in [0, 1]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: parameter 'g' receives 't.grid' (induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown){{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: parameter 'g' receives 't.grid' (induction variable 'i' could be modified by a call inside the loop (global or address-taken), so the loop's iteration space is unknown){{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R *il_same(pi) reads memory this analysis cannot name (dereferences something other than a named pointer plus an offset ('*il_same(pi)')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base, shared-scalar{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent; 7 on loop-private arrays skipped{{$}}
  // CHECK: alias      : 'v' and 't.grid' can't overlap (one is created inside each iteration){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (i = 0; i < n; i++) {
    double v[2];
    il_lookup(t.grid, t.len, (double)i / n, v);
    sum += *il_same(pi) + (v[0] > v[1]);
  }
  return sum;
}

// A pointer declared in the loop into an outer buffer: its writes are to
// the buffer, not to a new object.
long n_outptr(Table t, double *buf, int n) {
  long hits = 0;
  // CHECK: iterlocals.c:[[#LOOP8:@LINE+27]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 15 (4 affine){{$}}
  // CHECK-NEXT: R v[0] : [2*i] of 'buf'{{$}}
  // CHECK-NEXT: R v[1] : [2*i + 1] of 'buf'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [2*i] of 'buf'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [2*i + 1] of 'buf'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R il_lookup(): hi->e reads memory this analysis cannot name (base pointer 'lo' is set inside the function), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base, pointer-overlap{{$}}
  // CHECK: deps       : 7 pair(s), 7 independent (3 GCD, 4 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    double *v = buf + 2 * i;
    il_lookup(t.grid, t.len, (double)i / n, v);
    hits += v[0] > v[1];
  }
  return hits;
}

// A static declared in the loop is one object for every iteration.
long n_static_local(Table t, int n) {
  long hits = 0;
  // CHECK: iterlocals.c:[[#LOOP9:@LINE+27]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: il_lookup reaches 1 function(s), max depth 1: il_find@1{{$}}
  // CHECK: accesses   : 15 (4 affine){{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: R v[1] : [1]{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->e : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[0] : [0] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->x : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: W il_lookup(): v[1] : [1] of 'v'{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): hi->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): lo->y : non-affine: base pointer 'lo' is set inside the function{{$}}
  // CHECK-NEXT: R il_lookup(): il_find(): g[m] : non-affine: uses 'm' (= lo + (hi - lo) / 2): uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: & il_lookup(): il_find(): g[lo] : non-affine: uses 'lo', which is assigned inside the function{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - R il_lookup(): hi->e reads memory this analysis cannot name (base pointer 'lo' is set inside the function), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base, array-dependence, pointer-overlap{{$}}
  // CHECK: deps       : 7 pair(s), 3 independent (3 ZIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    static double v[2];
    il_lookup(t.grid, t.len, (double)i / n, v);
    hits += v[0] > v[1];
  }
  return hits;
}

// The unnamed read is the only thing in the way (slots and out can't overlap
// by type), and it reads the array the loop writes, in reverse: carried.
void n_slots(double *out, double *const *slots, int n) {
  // CHECK: iterlocals.c:[[#LOOP10:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 5 (4 affine){{$}}
  // CHECK-NEXT: W v[0] : [0]{{$}}
  // CHECK-NEXT: R *slots[i] : non-affine: dereferences something other than a named pointer plus an offset ('*slots[i]'){{$}}
  // CHECK-NEXT: R slots[i] : [i]{{$}}
  // CHECK-NEXT: W out[i] : [i]{{$}}
  // CHECK-NEXT: R v[0] : [0]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R *slots[i] reads memory this analysis cannot name (dereferences something other than a named pointer plus an offset ('*slots[i]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV); 2 on loop-private arrays skipped{{$}}
  // CHECK: alias      : 'slots' and 'out' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    double v[1];
    v[0] = *slots[i];
    out[i] = v[0] + 1.0;
  }
}
