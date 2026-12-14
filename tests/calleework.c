// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 24 loop(s).
// Phase 4 (-callee-trips): a loop inside a callee is priced by its range
// with the call's arguments substituted, so `dot(.., m)` costs m times its
// body per call, not once. Only the price changes, never a verdict.
// Counted once as before: an argument that is not a usable affine
// expression (len[i]), a counter shared by two loops of the callee, a bound
// on a global. A bound on the analyzed loop's own counter is widened over
// its range (triangular, as for inner loops). Where one callee gets two
// different lengths, or one it can't bound, no overlap guard can be built,
// so y is restrict there. tests/calleework.test pins -callee-trips=off.
// Runtime: eval/runtime/calleework_main.c (also OFFLOAD=1, naive and gated).
int gm;

static double dot(const double *p, const double *q, int m) {
  double s = 0.0;
  // CHECK: calleework.c:[[#LOOP0:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: R q[k] : [k]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int k = 0; k < m; k++)
    s += p[k] * q[k];
  return s;
}

// Every other element of the interior: (m - 2) / 2 trips.
static double odd_sum(const double *p, int m) {
  double s = 0.0;
  // CHECK: calleework.c:[[#LOOP1:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int k = 1; k < m - 1; k += 2)
    s += p[k];
  return s;
}

// Calls dot: its loop is priced through both calls.
static double row_norm(const double *p, int m) { return dot(p, p, m); }

// One counter, two loops: no range belongs to either loop alone.
static double two_loops(const double *p, int m) {
  double s = 0.0;
  int k;
  // CHECK: calleework.c:[[#LOOP2:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (k = 0; k < m; k++)
    s += p[k];
  // CHECK: calleework.c:[[#LOOP3:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (k = 0; k < m; k++)
    s -= p[k] * 0.5;
  return s;
}

// The bound is a global: not one of the callee's parameters.
static double global_len(const double *p) {
  double s = 0.0;
  // CHECK: calleework.c:[[#LOOP4:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int k = 0; k < gm; k++)
    s += p[k];
  return s;
}

// 1. symbolic: m trips per call.
void r_dot(int n, int m, const double *a, const double *x, double *y) {
  // CHECK: calleework.c:[[#LOOP5:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' may overlap: checked at run time{{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)a + 8 * ((0) * (__INTPTR_TYPE__)m + 0) || (__INTPTR_TYPE__)a + 8 * ((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)y + 0) && ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 + 3 * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 24 B across 3 region(s): y (map(from: y[0:n]), 8 B/elem), a (map(to: a[0:((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) + 1]), 8 B/elem), x (map(to: x[0:m]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && m >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(&a[i * m], x, m);
}

// 2. constant: 64 trips per call.
void r_const(int n, const double *a, const double *x, double *y) {
  // CHECK: calleework.c:[[#LOOP6:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [k + 64*i] of 'a'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' may overlap: checked at run time{{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)a + 0 || (__INTPTR_TYPE__)a + 8 * ((64 * (__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0) && ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 512 <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : GPU_OFFLOAD if (n >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 24 B across 3 region(s): y (map(from: y[0:n]), 8 B/elem), a (map(to: a[0:(64 * (__INTPTR_TYPE__)n)]), 8 B/elem), x (map(to: x[0:64]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(&a[i * 64], x, 64);
}

// 3. one callee, two calls with different lengths.
void r_two(int n, int m, const double *a, const double *x, double *restrict y) {
  // CHECK: calleework.c:[[#LOOP7:@LINE+18]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: R dot(): p[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' can't overlap (restrict){{$}}
  // CHECK: alias      : 'y' and 'x' can't overlap (restrict){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (26 + 3 * (double)(m)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: the range of dot(): p[k] can't be bounded -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(&a[i * m], x, m) + dot(x, x, 8);
}

// 4. through a second call level.
void r_nested(int n, int m, const double *a, double *y) {
  // CHECK: calleework.c:[[#LOOP8:@LINE+18]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: row_norm reaches 1 function(s), max depth 1: dot@1{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R row_norm(): dot(): p[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: R row_norm(): dot(): q[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)a + 8 * ((0) * (__INTPTR_TYPE__)m + 0) || (__INTPTR_TYPE__)a + 8 * ((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 + 3 * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16 B across 2 region(s): y (map(from: y[0:n]), 8 B/elem), a (map(to: a[0:((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) + 1]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && m >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    y[i] = row_norm(&a[i * m], m);
}

// 5. a step of 2 and an offset range.
void r_step(int n, int m, const double *a, double *y) {
  // CHECK: calleework.c:[[#LOOP9:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: odd_sum reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R odd_sum(): p[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)a + 8 * ((0) * (__INTPTR_TYPE__)m + 1) || (__INTPTR_TYPE__)a + 8 * ((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 2) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (1 + 1.5 * (double)(((__INTPTR_TYPE__)m - 2))) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: can't map odd_sum(): p[k]: it may not run on every iteration (or a loop around it may stop early), so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    y[i] = odd_sum(&a[i * m], m);
}

// 6. triangular: the length is the loop's own i, widened to n.
void r_tri(int n, const double *x, double *y) {
  // CHECK: calleework.c:[[#LOOP10:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)n - 2) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (3 * (double)(((__INTPTR_TYPE__)n - 1))) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: can't map 'x': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(x, x, i);
}

// 7. the call inside an inner loop: m * m per iteration.
void r_inner(int n, int m, const double *x, double *y) {
  // CHECK: calleework.c:[[#LOOP11:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i * m + j] : [i][j] delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * ((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)y + 8 * ((0) * (__INTPTR_TYPE__)m + 0)){{$}}
  // CHECK: collapse   : no, the inner loop needs its own run-time alias check{{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((4 * (double)(m) + 3 * (double)(m) * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16 B across 2 region(s): y (map(tofrom: y[0:((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) + 1]), 8 B/elem), x (map(to: x[0:m]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && m >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    // CHECK: calleework.c:[[#LOOP12:@LINE+18]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP11]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: W y[i * m + j] : [i][j] delinearized, dims [?][m]{{$}}
    // CHECK-NEXT: R dot(): p[k] : [k] of 'x'{{$}}
    // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
    // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m + 0)){{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(m) * ((3 + 3 * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 16 B across 2 region(s): y (map(tofrom: y[((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m:(((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) - (((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m) + 1]), 8 B/elem), x (map(to: x[0:m]), 8 B/elem){{$}}
    // CHECK: - map guard: ((__INTPTR_TYPE__)i) * (__INTPTR_TYPE__)m >= 0 && m >= 1{{$}}
    // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
    for (int j = 0; j < m; j++)
      y[i * m + j] = dot(x, x, m) + j;
}

// 8. counted once: a length read from memory.
void r_len(int n, const int *len, const double *x, double *restrict y) {
  // CHECK: calleework.c:[[#LOOP13:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 4 (4 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R len[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'len' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'y' and 'x' can't overlap (restrict){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(x, x, len[i]);
}

// 9. counted once: a counter shared by two loops.
void r_shared(int n, int m, const double *a, double *restrict y) {
  // CHECK: calleework.c:[[#LOOP14:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: two_loops reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (1 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R two_loops(): p[k] : non-affine: the argument '&a[i * m]' starts a row of length 'm', and the callee's subscript can't be shown to stay inside it{{$}}
  // CHECK-NEXT: R two_loops(): p[k] : non-affine: the argument '&a[i * m]' starts a row of length 'm', and the callee's subscript can't be shown to stay inside it{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'a' can't overlap (restrict){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: two_loops(): p[k] is non-affine -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    y[i] = two_loops(&a[i * m], m);
}

// 10. counted once: a global bound.
void r_global(int n, const double *x, double *restrict y) {
  // CHECK: calleework.c:[[#LOOP15:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: global_len reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R global_len(): p[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'x' can't overlap (restrict){{$}}
  // CHECK: alias      : 'y' and 'gm' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < n; i++)
    y[i] = global_len(x);
}

// --- from the review ---------------------------------------------------------

static double half_sum(const double *p, int L) {
  double s = 0.0;
  // CHECK: calleework.c:[[#LOOP16:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : l{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[l] : [l]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
  // CHECK: rejected   : fp-reduction{{$}}
  // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int l = 0; l < L; l++)
    s += p[l] * 0.5;
  return s;
}

// This loop alone would go to the GPU (m * m work per call)...
static void fill_row(double *row, const double *p, int m) {
  // CHECK: calleework.c:[[#LOOP17:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: half_sum reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W row[k] : [k]{{$}}
  // CHECK-NEXT: R half_sum(): p[l] : [l] of 'p'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'row' and 'p' can't overlap (every call passes disjoint objects){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(m) * (1 + 3 * (double)(m)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: 'fill_row' is called from the loop at line {{[0-9]+}}, which gets a pragma of its own, and a target region can't run inside another construct -> CPU_PARALLEL{{$}}
  for (int k = 0; k < m; k++)
    row[k] = half_sum(p, m) + k;
}

// 11. ...but it runs inside this loop's construct (-outer-wins): fill_row's
// loop keeps host threads, this one keeps its pragma (with -outer-wins=off
// it would get none).
void r_outer(int n, int m, double *restrict a, const double *restrict p) {
  // CHECK: calleework.c:[[#LOOP18:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: fill_row reaches 1 function(s), max depth 1: half_sum@1{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W fill_row(): row[k] : [i][k] of 'a' delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: R fill_row(): half_sum(): p[l] : [l] of 'p'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'a' and 'p' can't overlap (restrict){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 + 2 * (double)(m) + 3 * (double)(m) * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16 B across 2 region(s): a (map(tofrom: a[0:((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) + 1]), 8 B/elem), p (map(to: p[0:m]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && m >= 1{{$}}
  for (int i = 0; i < n; i++)
    fill_row(&a[i * m], p, m);
}

static double horner(double v, int L) {
  double s = 0.0;
  // CHECK: calleework.c:[[#LOOP19:@LINE+11]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 0 (0 affine){{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - loop-carried dependence: 's' carries a value from one iteration to the next{{$}}
  // CHECK: rejected   : scalar-dependence{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int k = 0; k < L; k++)
    s = s * v + 1.0;
  return s;
}

// 12. a time loop whose region can't name t: horner's length is dropped
// there, the inner j loop's m is kept.
void r_time(int steps, int n, int m, double *restrict y,
            const double *restrict a) {
  // CHECK: calleework.c:[[#LOOP20:@LINE+18]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : t{{$}}
  // CHECK: horner reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: R a[i * m + j] : [i][j] delinearized, dims [?][m]{{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R y[i] : [i]{{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R y[i] : [i]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - W y[i]: every iteration touches the same element{{$}}
  // CHECK: rejected   : array-dependence, unproven-dependence{{$}}
  // CHECK: deps       : 7 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'a' and 'y' can't overlap (restrict){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int t = 0; t < steps; t++) {
    // CHECK: calleework.c:[[#LOOP21:@LINE+17]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP20]]:3, 1 child loop(s){{$}}
    // CHECK: nest ivs   : t, i{{$}}
    // CHECK: horner reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R a[i * m + j] : [i][j] delinearized, dims [?][m]{{$}}
    // CHECK-NEXT: W y[i] : [i]{{$}}
    // CHECK-NEXT: R y[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'a' and 'y' can't overlap (restrict){{$}}
    // CHECK: profitability : GPU_OFFLOAD{{$}}
    // CHECK: - data/iteration: 24 B across 2 region(s): a (map(to: a[0:((((__INTPTR_TYPE__)n - 1)) * (__INTPTR_TYPE__)m + ((__INTPTR_TYPE__)m - 1)) + 1]), 8 B/elem), y (map(tofrom: y[0:n]), 8 B/elem){{$}}
    // CHECK: - map guard: n >= 1 && m >= 1{{$}}
    // CHECK: - data region (line {{[0-9]+}}): resident in target data if(n >= 1 && m >= 1 && (double)(n) * ((5 + 5 * (double)(m)) - 35) >= 262144 && n >= 1 && (int)(0) < (steps)); transfer 0.5x of its own maps per run (3 section copies over 2*t kernel runs per entry){{$}}
    for (int i = 0; i < n; i++) {
      double s = 0.0;
      // CHECK: calleework.c:[[#LOOP22:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP21]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : t, i, j{{$}}
      // CHECK: accesses   : 1 (1 affine){{$}}
      // CHECK-NEXT: R a[i * m + j] : [i][j] delinearized, dims [?][m]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
      // CHECK: rejected   : fp-reduction{{$}}
      // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
      // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
      // CHECK: deps       : 0 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int j = 0; j < m; j++)
        s += a[i * m + j] * 0.5;
      y[i] = s + horner(y[i] * 1e-3, t);
    }
    // CHECK: calleework.c:[[#LOOP23:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP20]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : t, i{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: W y[i] : [i]{{$}}
    // CHECK-NEXT: R y[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD{{$}}
    // CHECK: - data/iteration: 16 B across 1 region(s): y (map(tofrom: y[0:n]), 8 B/elem){{$}}
    // CHECK: - map guard: n >= 1{{$}}
    // CHECK: - data region (line {{[0-9]+}}): resident in target data if(n >= 1 && m >= 1 && (double)(n) * ((5 + 5 * (double)(m)) - 35) >= 262144 && n >= 1 && (int)(0) < (steps)); transfer 0.75x of its own maps per run (3 section copies over 2*t kernel runs per entry); GPU_OFFLOAD there: it touches data the region keeps on the device{{$}}
    for (int i = 0; i < n; i++)
      y[i] = y[i] * 0.5 + 1.0;
  }
}
