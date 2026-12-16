// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 27 loop(s).
// Phase 4 (-row-args): a call argument that points into a row of a true
// multi-dimensional array, `A[i]`, `&A[i][c]` or either plus or minus an
// integer, is a named base: the callee's p[k] is A[i][c + k], the access the
// caller would get by writing `A[i][c + k]` itself, and is tested like one
// (C's rule that a subscript stays inside its row is assumed for both). A
// callee subscript the loop ranges put provably outside the row is refused.
// Only arrays whose dimensions after the first are constant; a row of a VLA
// or a pointer loaded from an array of pointers stays unnamed.
// tests/rows.test pins -row-args=off.
// Runtime: eval/runtime/rows_main.c (also OFFLOAD=1, naive and gated).
#define N 48
#define L 6

typedef double real3[3];
struct atoms {
  real3 *f;
  double *u;
};

static double dot(const double *p, const double *q, int m) {
  double s = 0.0;
  // CHECK: rows.c:[[#LOOP0:@LINE+15]]:3{{$}}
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

static void scale(double *r, double f, int m) {
  // CHECK: rows.c:[[#LOOP1:@LINE+10]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW r[k] : [k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : CPU_PARALLEL if (m >= {{[0-9]+}}){{$}}
  for (int k = 0; k < m; k++)
    r[k] *= f;
}

static void add_into(double *d, const double *s, int m) {
  // CHECK: rows.c:[[#LOOP2:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: RW d[k] : [k]{{$}}
  // CHECK-NEXT: R s[k] : [k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'd' and 's' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)d + 8 * (((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)s + 0 || (__INTPTR_TYPE__)s + 8 * (((__INTPTR_TYPE__)m - 1) + 1) <= (__INTPTR_TYPE__)d + 0){{$}}
  // CHECK: profitability : CPU_PARALLEL if (m >= {{[0-9]+}}){{$}}
  for (int k = 0; k < m; k++)
    d[k] += s[k];
}

static void zero3(real3 a) {
  a[0] = 0.0;
  a[1] = 0.0;
  a[2] = 0.0;
}

// p is a pointer to rows of N: p[j][k] of a plane.
static void plane_scale(double p[][N], double f, int m) {
  // CHECK: rows.c:[[#LOOP3:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 6{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW p[j][k] : [j][k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'k'){{$}}
  // CHECK: profitability : CPU_PARALLEL if (6 * (2 * (double)(m)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: 'plane_scale' is called from the loop at line {{[0-9]+}}, which gets a pragma of its own, and a target region can't run inside another construct -> CPU_PARALLEL{{$}}
  for (int j = 0; j < L; j++)
    // CHECK: rows.c:[[#LOOP4:@LINE+12]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP3]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW p[j][k] : [j][k]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD if (m >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 16 B across 1 region(s): p (map(tofrom: p[j:1][0:48]), 384 B/elem){{$}}
    // CHECK: - map guard: j >= 0 && m >= 1{{$}}
    for (int k = 0; k < m; k++)
      p[j][k] *= f;
}

// Passes a row of its own parameter on: composed twice.
static void scale_row(double a[][N], int i, double f, int m) {
  scale(a[i], f, m);
}

// 1. Rows read: y[i] = A[i] . x.
void r_mv(int n, double A[N][N], const double *x, double *y) {
  // CHECK: rows.c:[[#LOOP5:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [i][k] of 'A'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'A' may overlap: checked at run time{{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)A + 8 * ((0) * 48 + 0) || (__INTPTR_TYPE__)A + 8 * ((((__INTPTR_TYPE__)n - 1)) * 48 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0) && ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 400 B across 3 region(s): y (map(from: y[0:n]), 8 B/elem), A (map(to: A[0:n][0:48]), 384 B/elem), x (map(to: x[0:n]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(A[i], x, n);
}

// 2. The address of the row's first element.
void r_mv_addr(int n, double A[N][N], const double *x, double *y) {
  // CHECK: rows.c:[[#LOOP6:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: dot reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R dot(): p[k] : [i][k] of 'A'{{$}}
  // CHECK-NEXT: R dot(): q[k] : [k] of 'x'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'y' and 'A' may overlap: checked at run time{{$}}
  // CHECK: alias      : 'y' and 'x' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)A + 8 * ((0) * 48 + 0) || (__INTPTR_TYPE__)A + 8 * ((((__INTPTR_TYPE__)n - 1)) * 48 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0) && ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 400 B across 3 region(s): y (map(from: y[0:n]), 8 B/elem), A (map(to: A[0:n][0:48]), 384 B/elem), x (map(to: x[0:n]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    y[i] = dot(&A[i][0], x, n);
}

// 3. Rows written, from an offset: A[i][1 + k] for k < n - 1.
void r_scale_tail(int n, double A[N][N], double f) {
  // CHECK: rows.c:[[#LOOP7:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : [i][k + 1] of 'A'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((2 + 2 * (double)(((__INTPTR_TYPE__)n - 1))) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 768 B across 1 region(s): A (map(tofrom: A[0:n][0:48]), 384 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && n >= 2{{$}}
  for (int i = 0; i < n; i++)
    scale(A[i] + 1, f, n - 1);
}

// 4. Same, from &A[i][2].
void r_scale_addr(int n, double A[N][N], double f) {
  // CHECK: rows.c:[[#LOOP8:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : [i][k + 2] of 'A'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 + 2 * (double)(((__INTPTR_TYPE__)n - 2))) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 768 B across 1 region(s): A (map(tofrom: A[0:n][0:48]), 384 B/elem){{$}}
  // CHECK: - map guard: n >= 1 && n >= 3{{$}}
  for (int i = 0; i < n; i++)
    scale(&A[i][2], f, n - 2);
}

// 5. Row i gets row i - 1: carried from one iteration to the next.
void r_carried(int n, double A[N][N]) {
  // CHECK: rows.c:[[#LOOP9:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: add_into reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: RW add_into(): d[k] : [i][k] of 'A'{{$}}
  // CHECK-NEXT: R add_into(): s[k] : [i - 1][k] of 'A'{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - RW add_into(): d[k] and R add_into(): s[k]: the same element is touched 1 iteration(s) apart{{$}}
  // CHECK: rejected   : array-dependence{{$}}
  // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 1; i < n; i++)
    add_into(A[i], A[i - 1], n);
}

// 6. Every iteration writes row 0.
void r_same_row(int n, double A[N][N], double f) {
  // CHECK: rows.c:[[#LOOP10:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : [0][k] of 'A'{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - RW scale(): r[k]: every iteration touches the same element{{$}}
  // CHECK: rejected   : array-dependence{{$}}
  // CHECK: deps       : 1 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++)
    scale(A[0], f, n);
}

// 7. Runs past the end of each row (2N elements from a row of N): refused.
void r_overrun(double A[N][N], double f) {
  // CHECK: rows.c:[[#LOOP11:@LINE+13]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 24{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (0 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : non-affine: the argument 'A[2 * i]' points into a row of 48 elements, and the callee's subscript runs outside it{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot test RW scale(): r[k]: RW scale(): r[k] is non-affine (the argument 'A[2 * i]' points into a row of 48 elements, and the callee's subscript runs outside it){{$}}
  // CHECK: rejected   : non-affine-subscript{{$}}
  // CHECK: deps       : 1 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < N / 2; i++)
    scale(A[2 * i], f, 2 * N);
}

// 8. A row of a 3-D array, indexed as a plane by the callee.
void r_planes(int n, double B[][L][N], double f) {
  // CHECK: rows.c:[[#LOOP12:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: plane_scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW plane_scale(): p[j][k] : [i][j][k] of 'B'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((6 + 12 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 4608 B across 1 region(s): B (map(tofrom: B[0:n][0:6][0:48]), 2304 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++)
    plane_scale(B[i], f, n);
}

// 9. A row of a 3-D array, as an element address.
void r_cube_rows(int n, double B[][L][N], double f) {
  // CHECK: rows.c:[[#LOOP13:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : [i][j][k] of 'B'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((6 + 12 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 4608 B across 1 region(s): B (map(tofrom: B[0:n][0:6][0:48]), 2304 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++)
    // CHECK: rows.c:[[#LOOP14:@LINE+13]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 6{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP13]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW scale(): r[k] : [i][j][k] of 'B'{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD if (6 * ((2 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 768 B across 1 region(s): B (map(tofrom: B[i:1][0:6][0:48]), 2304 B/elem){{$}}
    // CHECK: - map guard: i >= 0 && n >= 1{{$}}
    for (int j = 0; j < L; j++)
      scale(&B[i][j][0], f, n);
}

// 10. Through a struct field (CoMD's zeroReal3(s->atoms->f[i])).
void r_fields(int n, struct atoms *s) {
  // CHECK: rows.c:[[#LOOP15:@LINE+18]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: zero3 reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 6 (6 affine){{$}}
  // CHECK-NEXT: R s->f : [0]{{$}}
  // CHECK-NEXT: W s->u[i] : [i]{{$}}
  // CHECK-NEXT: R s->u : [0]{{$}}
  // CHECK-NEXT: W zero3(): a[0] : [i][0] of 's->f'{{$}}
  // CHECK-NEXT: W zero3(): a[1] : [i][1] of 's->f'{{$}}
  // CHECK-NEXT: W zero3(): a[2] : [i][2] of 's->f'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 15 pair(s), 15 independent (7 SIV, 8 type){{$}}
  // CHECK: alias      : 's->u' and 's->f' may overlap: checked at run time{{$}}
  // CHECK: alias guard: (((__INTPTR_TYPE__)n - 1) >= 0 && ((__INTPTR_TYPE__)s->u + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)s->f + ((8 * ((0) * 3 + 0) < 8 * ((0) * 3 + 1) ? 8 * ((0) * 3 + 0) : 8 * ((0) * 3 + 1)) < 8 * ((0) * 3 + 2) ? (8 * ((0) * 3 + 0) < 8 * ((0) * 3 + 1) ? 8 * ((0) * 3 + 0) : 8 * ((0) * 3 + 1)) : 8 * ((0) * 3 + 2)) || (__INTPTR_TYPE__)s->f + ((8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 0 + 1) > 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 1 + 1) ? 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 0 + 1) : 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 1 + 1)) > 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 2 + 1) ? (8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 0 + 1) > 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 1 + 1) ? 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 0 + 1) : 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 1 + 1)) : 8 * ((((__INTPTR_TYPE__)n - 1)) * 3 + 2 + 1)) <= (__INTPTR_TYPE__)s->u + 0)){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < n; i++) {
    zero3(s->f[i]);
    s->u[i] = 0.0;
  }
}

// 11. A callee that takes the rows and the row number.
void r_nested(int n, double A[N][N], double f) {
  // CHECK: rows.c:[[#LOOP16:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale_row reaches 1 function(s), max depth 1: scale@1{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW scale_row(): scale(): r[k] : [i][k] of 'A'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((2 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 768 B across 1 region(s): A (map(tofrom: A[0:n][0:48]), 384 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++)
    scale_row(A, i, f, n);
}

// 12. Rows of an array of pointers: loaded, not a row.
void r_pointers(int n, double *P[N], double f) {
  // CHECK: rows.c:[[#LOOP17:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (1 affine){{$}}
  // CHECK-NEXT: R P[i] : [i]{{$}}
  // CHECK-NEXT: RW scale(): r[k] : non-affine: parameter 'r' receives 'P[i]' (argument is not a named pointer or array plus an offset){{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot tell what RW scale(): r[k] writes (parameter 'r' receives 'P[i]' (argument is not a named pointer or array plus an offset)){{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++)
    scale(P[i], f, n);
}

// 13. Rows of a VLA: not handled.
void r_vla(int n, int m, double V[n][m], double f) {
  // CHECK: rows.c:[[#LOOP18:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (0 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : non-affine: parameter 'r' receives 'V[i]' (argument is not a named pointer or array plus an offset){{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot tell what RW scale(): r[k] writes (parameter 'r' receives 'V[i]' (argument is not a named pointer or array plus an offset)){{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++)
    scale(V[i], f, m);
}

// 14. The rows pointer changes inside the loop.
void r_moving(int n, double (*R)[N], double f) {
  // CHECK: rows.c:[[#LOOP19:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 1 (0 affine){{$}}
  // CHECK-NEXT: RW scale(): r[k] : non-affine: parameter 'r' receives 'R[0]' (argument's base pointer 'R' is modified inside the loop){{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - cannot tell what RW scale(): r[k] writes (parameter 'r' receives 'R[0]' (argument's base pointer 'R' is modified inside the loop)){{$}}
  // CHECK: rejected   : unknown-base, scalar-dependence{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++) {
    scale(R[0], f, n);
    R++;
  }
}

// Review cases (2026-12-16). 15. The row starts one before A[i]: p[k] is
// A[i][k - 1], whose first element is the last of row i - 1.
static void shift_sum(double *p, int m) {
  // CHECK: rows.c:[[#LOOP20:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : k{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W p[k] : [k]{{$}}
  // CHECK-NEXT: R p[k] : [k]{{$}}
  // CHECK-NEXT: R p[k + 1] : [k + 1]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - W p[k] and R p[k + 1]: the same element is touched 1 iteration(s) apart{{$}}
  // CHECK: rejected   : array-dependence{{$}}
  // CHECK: deps       : 3 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int k = 0; k < m; k++)
    p[k] = p[k] + p[k + 1];
}
void r_before(int n, int m, double A[N][N]) {
  // CHECK: rows.c:[[#LOOP21:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: shift_sum reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (1 affine){{$}}
  // CHECK-NEXT: W shift_sum(): p[k] : non-affine: the argument 'A[i] - 1' points into a row of 48 elements, and the callee's subscript runs outside it{{$}}
  // CHECK-NEXT: R shift_sum(): p[k] : non-affine: the argument 'A[i] - 1' points into a row of 48 elements, and the callee's subscript runs outside it{{$}}
  // CHECK-NEXT: R shift_sum(): p[k + 1] : [i][k] of 'A'{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot test W shift_sum(): p[k]: W shift_sum(): p[k] is non-affine (the argument 'A[i] - 1' points into a row of 48 elements, and the callee's subscript runs outside it){{$}}
  // CHECK: rejected   : non-affine-subscript{{$}}
  // CHECK: deps       : 3 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 1; i < n; i++)
    shift_sum(A[i] - 1, m);
}

// 16. A row pointer used as a flat matrix (`p[r * N + j]`): row r of A.
static void bump_row(double *p, int r) {
  // CHECK: rows.c:[[#LOOP22:@LINE+11]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 48{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W p[r * N + j] : [j + 48*r]{{$}}
  // CHECK-NEXT: R p[r * N + j] : [j + 48*r]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int j = 0; j < N; j++)
    p[r * N + j] = p[r * N + j] * 0.5 + 1.0;
}
void r_flat(int n, double A[N][N], double *y) {
  // CHECK: rows.c:[[#LOOP23:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: bump_row reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 4 (2 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R A[i - 1][3] : [i - 1][3]{{$}}
  // CHECK-NEXT: W bump_row(): p[r * N + j] : non-affine: the argument 'A[0]' points into a row of 48 elements, and the callee's subscript steps a row or more at a time{{$}}
  // CHECK-NEXT: R bump_row(): p[r * N + j] : non-affine: the argument 'A[0]' points into a row of 48 elements, and the callee's subscript steps a row or more at a time{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot test R A[i - 1][3] and W bump_row(): p[r * N + j]: W bump_row(): p[r * N + j] is non-affine (the argument 'A[0]' points into a row of 48 elements, and the callee's subscript steps a row or more at a time){{$}}
  // CHECK: rejected   : non-affine-subscript, pointer-overlap{{$}}
  // CHECK: hint       : declare parameter 'y' of 'r_flat' restrict, if no call lets what 'y' points to overlap anything else 'r_flat' accesses (here 'A'): restrict promises that for the whole function [fixes pointer-overlap]{{$}}
  // CHECK: deps       : 4 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 1; i < n; i++) {
    bump_row(A[0], i);
    y[i] = A[i - 1][3];
  }
}

// 17. Read only, but refused too: with no subscripts for A, y and A can't
// be checked apart (UNKNOWN).
static double row_sum(const double *p, int r) {
  double s = 0.0;
  // CHECK: rows.c:[[#LOOP24:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 48{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: R p[r * N + j] : [j + 48*r]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - loop-carried dependence: 's' carries a value from one iteration to the next{{$}}
  // CHECK: rejected   : scalar-dependence{{$}}
  // CHECK: deps       : 0 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int j = 0; j < N; j++)
    s = s * 0.5 + p[r * N + j];
  return s;
}
void r_flat_read(int n, double A[N][N], double *y) {
  // CHECK: rows.c:[[#LOOP25:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: row_sum reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 2 (1 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R row_sum(): p[r * N + j] : non-affine: the argument 'A[0]' points into a row of 48 elements, and the callee's subscript steps a row or more at a time{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - 'y' and 'A' may overlap (not restrict, and not every call is known to pass disjoint objects), and no run-time check is possible: the range of 'A' it touches is unknown: row_sum(): p[r * N + j] is non-affine{{$}}
  // CHECK: rejected   : pointer-overlap{{$}}
  // CHECK: hint       : declare parameter 'y' of 'r_flat_read' restrict, if no call lets what 'y' points to overlap anything else 'r_flat_read' accesses (here 'A'): restrict promises that for the whole function [fixes pointer-overlap]{{$}}
  // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++)
    y[i] = row_sum(A[0], i);
}

// 18. One row on: A[i - 1] + N is where row i starts, and iteration i + 1
// reads that row.
void r_next_row(int n, int m, double A[N][N], double *y) {
  // CHECK: rows.c:[[#LOOP26:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: scale reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R A[i - 1][0] : [i - 1][0]{{$}}
  // CHECK-NEXT: RW scale(): r[k] : non-affine: the argument 'A[i - 1] + N' points into a row of 48 elements, and the callee's subscript runs outside it{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot test R A[i - 1][0] and RW scale(): r[k]: RW scale(): r[k] is non-affine (the argument 'A[i - 1] + N' points into a row of 48 elements, and the callee's subscript runs outside it){{$}}
  // CHECK: rejected   : non-affine-subscript, pointer-overlap{{$}}
  // CHECK: hint       : declare parameter 'y' of 'r_next_row' restrict, if no call lets what 'y' points to overlap anything else 'r_next_row' accesses (here 'A'): restrict promises that for the whole function [fixes pointer-overlap]{{$}}
  // CHECK: deps       : 3 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 1; i < n; i++) {
    scale(A[i - 1] + N, 0.5, m);
    y[i] = A[i - 1][0];
  }
}
