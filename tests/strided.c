// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 46 loop(s).
// Phase 3.2 (-strided): an access whose address moves a page or more per
// iteration of the innermost loop around it, over a run of at least 64
// (B[k][j] under k), costs at least the machine's column-walk time. Only a -machine file with
// strided_access_ns prices it (tests/strided.test); the built-in defaults
// don't, so the CHECK lines here are the old pricing.
// Runtime: eval/runtime/strided_main.c (P05_FLAGS=-machine=...).
#define N 512
double A[N][N], B[N][N], C[N][N], x[N], y[N];
double H2[N][256], S3[3][4096], *P[N];
float H4[N][1024];

// 1. gemm order, symbolic sizes: B[k][j] walks a column.
void s_gemm(int n) {
  // CHECK: strided.c:[[#LOOP0:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 * (double)(n) + 3 * (double)(n) * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16384 B across 3 region(s): C (map(tofrom: C[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), A (map(to: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP1:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP0]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 4120 B across 3 region(s): C (map(tofrom: C[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), A (map(to: A[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    for (int j = 0; j < n; j++)
      // CHECK: strided.c:[[#LOOP2:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP1]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
      // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW C[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < n; k++)
        C[i][j] += A[i][k] * B[k][j];
}

// 2. row walk: nothing strided.
void s_rows(int n) {
  // CHECK: strided.c:[[#LOOP3:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16384 B across 3 region(s): C (map(tofrom: C[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), A (map(to: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP4:@LINE+13]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP3]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD if (n >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 32 B across 3 region(s): C (map(tofrom: C[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), A (map(to: A[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    for (int j = 0; j < n; j++)
      C[i][j] += A[i][j] * B[i][j];
}

// 3. one strided access per iteration of a 1-D loop of symbolic trip count.
void s_col1(int n) {
  // CHECK: strided.c:[[#LOOP5:@LINE+11]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W x[i] : [i]{{$}}
  // CHECK-NEXT: R A[i][0] : [i][0]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = 0; i < n; i++)
    x[i] = A[i][0] * 2.0;
}

// 4. constant trips: A[j][i] under j, 512 per iteration of i.
void s_const(void) {
  // CHECK: strided.c:[[#LOOP6:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 512{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: RW x[i] : [i]{{$}}
  // CHECK-NEXT: R A[j][i] : [j][i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  for (int i = 0; i < N; i++)
    // CHECK: strided.c:[[#LOOP7:@LINE+13]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP6]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: RW x[i] : [i]{{$}}
    // CHECK-NEXT: R A[j][i] : [j][i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - RW x[i]: every iteration touches the same element{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 1 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 0; j < N; j++)
      x[i] += A[j][i];
}

// 5. strided only around the inner loop (once per i): amortized, not priced.
void s_once(int n, int m) {
  // CHECK: strided.c:[[#LOOP8:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: R A[i][0] : [i][0]{{$}}
  // CHECK-NEXT: RW B[i][j] : [i][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((2 * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 12296 B across 3 region(s): y (map(from: y[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem), A (map(to: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(tofrom: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++) {
    y[i] = A[i][0];
    // CHECK: strided.c:[[#LOOP9:@LINE+11]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP8]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW B[i][j] : [i][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD if (m >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 16 B across 1 region(s): B (map(tofrom: B[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    for (int j = 0; j < m; j++)
      B[i][j] += 1.0;
  }
}

// 6. element size times row length: 256 doubles are 2 KiB (not), 1024
// floats are 4 KiB.
void s_narrow(void) {
  // CHECK: strided.c:[[#LOOP10:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 8{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW H2[i][j] : [i][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'i'){{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  // CHECK: - data region (line {{[0-9]+}}): not hoisted: with the transfer shared across its kernel runs, no loop in it is cheapest on the GPU{{$}}
  for (int j = 0; j < 8; j++)
    // CHECK: strided.c:[[#LOOP11:@LINE+10]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP10]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, i{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW H2[i][j] : [i][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : CPU_PARALLEL{{$}}
    for (int i = 0; i < N; i++)
      H2[i][j] *= 2.0;
  // CHECK: strided.c:[[#LOOP12:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 8{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW H4[i][j] : [i][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'i'){{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  // CHECK: - data region (line {{[0-9]+}}): not hoisted: with the transfer shared across its kernel runs, no loop in it is cheapest on the GPU{{$}}
  for (int j = 0; j < 8; j++)
    // CHECK: strided.c:[[#LOOP13:@LINE+10]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP12]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, i{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW H4[i][j] : [i][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : CPU_PARALLEL{{$}}
    for (int i = 0; i < N; i++)
      H4[i][j] *= 2.0f;
}

// 7. a run-time row length counts as long.
void s_vla(int n, double (*restrict a)[n], double *restrict v) {
  // CHECK: strided.c:[[#LOOP14:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: RW v[i] : [i]{{$}}
  // CHECK-NEXT: R a[j][i] : [j][i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'v' and 'a' can't overlap (restrict){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (2 * (double)(n)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: 'a' points to arrays of non-constant size -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP15:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP14]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: RW v[i] : [i]{{$}}
    // CHECK-NEXT: R a[j][i] : [j][i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - RW v[i]: every iteration touches the same element{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 1 pair(s), 0 independent{{$}}
    // CHECK: alias      : 'v' and 'a' can't overlap (restrict){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 0; j < n; j++)
      v[i] += a[j][i];
}

// 8. through a callee: not counted (its accesses are the callee's).
static double at(int k, int j) { return B[k][j]; }
void s_call(int n) {
  // CHECK: strided.c:[[#LOOP16:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: at reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R at(): B[k][j] : [k][j] of 'B'{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (1 * (double)(n) + 3 * (double)(n) * (double)(n)) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: a callee reaches a global, or memory through a pointer that wasn't composed into the loop -> CPU_PARALLEL, which needs no map{{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP17:@LINE+15]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP16]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: at reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R at(): B[k][j] : [k][j] of 'B'{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : CPU_PARALLEL if ((double)(n) * (3 * (double)(n)) >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: a callee reaches a global, or memory through a pointer that wasn't composed into the loop -> CPU_PARALLEL, which needs no map{{$}}
    for (int j = 0; j < n; j++)
      // CHECK: strided.c:[[#LOOP18:@LINE+15]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP17]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: at reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW C[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
      // CHECK-NEXT: R at(): B[k][j] : [k][j] of 'B'{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW C[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < n; k++)
        C[i][j] += A[i][k] * at(k, j);
}

// 9. a short run (3 rows): the next i reuses its lines. Not priced.
void s_short(int n) {
  // CHECK: strided.c:[[#LOOP19:@LINE+12]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 1 (1 affine){{$}}
  // CHECK-NEXT: RW S3[c][i] : [c][i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'c'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if (n >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16 B across 1 region(s): S3 (map(tofrom: S3[0:3][0:4096]), 32768 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP20:@LINE+10]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 3{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP19]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, c{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: RW S3[c][i] : [c][i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : CPU_PARALLEL{{$}}
    for (int c = 0; c < 3; c++)
      S3[c][i] *= 2.0;
}

// 10. walking up a column is a walk too.
void s_neg(int n) {
  // CHECK: strided.c:[[#LOOP21:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: RW x[i] : [i]{{$}}
  // CHECK-NEXT: R A[N - 1 - j][i] : [-j + 511][i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((4 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 4112 B across 2 region(s): x (map(tofrom: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem), A (map(to: A[((-(__INTPTR_TYPE__)n + 512) < 0 ? 0 : (-(__INTPTR_TYPE__)n + 512)):((511) - (((-(__INTPTR_TYPE__)n + 512) < 0 ? 0 : (-(__INTPTR_TYPE__)n + 512))) + 1 > 0 ? (511) - (((-(__INTPTR_TYPE__)n + 512) < 0 ? 0 : (-(__INTPTR_TYPE__)n + 512))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP22:@LINE+13]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP21]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: RW x[i] : [i]{{$}}
    // CHECK-NEXT: R A[N - 1 - j][i] : [-j + 511][i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - RW x[i]: every iteration touches the same element{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 1 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 0; j < n; j++)
      x[i] += A[N - 1 - j][i];
}

// 11. an address is not an access.
void s_addr(int n) {
  // CHECK: strided.c:[[#LOOP23:@LINE+11]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: W P[i] : [i]{{$}}
  // CHECK-NEXT: & A[i][0] : [i][0]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int i = 0; i < n; i++)
    P[i] = &A[i][0];
}

// 12. three reads of one element: one walk.
void s_dup(int n) {
  // CHECK: strided.c:[[#LOOP24:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 4 (4 affine){{$}}
  // CHECK-NEXT: W C[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
  // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
  // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 8192 B across 2 region(s): C (map(tofrom: C[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP25:@LINE+13]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP24]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 4 (4 affine){{$}}
    // CHECK-NEXT: W C[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
    // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
    // CHECK-NEXT: R B[j][i] : [j][i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
    for (int j = 0; j < n; j++)
      C[i][j] = B[j][i] + B[j][i] * B[j][i];
}

// 13. the walk is in the m term, the work's leading term is m * m:
// amortized, not priced.
void s_lower(int n, int m) {
  // CHECK: strided.c:[[#LOOP26:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R A[j][i] : [j][i]{{$}}
  // CHECK-NEXT: R B[p][q] : [p][q]{{$}}
  // CHECK-NEXT: W x[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(m) + 2 * (double)(m) * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 8200 B across 3 region(s): A (map(to: A[0:(((((__INTPTR_TYPE__)m - 1) > 511 ? 511 : ((__INTPTR_TYPE__)m - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)m - 1) > 511 ? 511 : ((__INTPTR_TYPE__)m - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)m - 1) > 511 ? 511 : ((__INTPTR_TYPE__)m - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)m - 1) > 511 ? 511 : ((__INTPTR_TYPE__)m - 1))) + 1 : 0)][0:512]), 4096 B/elem), x (map(from: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++) {
    double s = 0.0;
    // CHECK: strided.c:[[#LOOP27:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP26]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R A[j][i] : [j][i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 0; j < m; j++)
      s += A[j][i];
    // CHECK: strided.c:[[#LOOP28:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP26]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, p{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R B[p][q] : [p][q]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int p = 0; p < m; p++)
      // CHECK: strided.c:[[#LOOP29:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP28]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, p, q{{$}}
      // CHECK: accesses   : 1 (1 affine){{$}}
      // CHECK-NEXT: R B[p][q] : [p][q]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
      // CHECK: rejected   : fp-reduction{{$}}
      // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
      // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
      // CHECK: deps       : 0 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int q = 0; q < m; q++)
        s += B[p][q];
    x[i] = s;
  }
}

// 14. Column-length tables: a parameter declared with its rows (as in
// PolyBench's kernels) is a pointer, but the walk still covers Bp's 1100
// rows, though n is symbolic.
double Cq[600][600], Aq[600][1100], Bq[1100][600];
void s_param(int n, double Cp[600][600], double Ap[600][1100],
             double Bp[1100][600]) {
  // CHECK: strided.c:[[#LOOP30:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW Cp[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R Ap[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R Bp[k][j] : [k][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'Cp' and 'Ap' may overlap: checked at run time{{$}}
  // CHECK: alias      : 'Cp' and 'Bp' may overlap: checked at run time{{$}}
  // CHECK: alias guard: ((__INTPTR_TYPE__)Cp + 8 * ((((__INTPTR_TYPE__)n - 1)) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Ap + 8 * ((0) * 1100 + 0) || (__INTPTR_TYPE__)Ap + 8 * ((((__INTPTR_TYPE__)n - 1)) * 1100 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Cp + 8 * ((0) * 600 + 0)) && ((__INTPTR_TYPE__)Cp + 8 * ((((__INTPTR_TYPE__)n - 1)) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Bp + 8 * ((0) * 600 + 0) || (__INTPTR_TYPE__)Bp + 8 * ((((__INTPTR_TYPE__)n - 1)) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Cp + 8 * ((0) * 600 + 0)){{$}}
  // CHECK: collapse   : no, the inner loop needs its own run-time alias check{{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 * (double)(n) + 3 * (double)(n) * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 23200 B across 3 region(s): Cp (map(tofrom: Cp[0:n][0:600]), 4800 B/elem), Ap (map(to: Ap[0:n][0:1100]), 8800 B/elem), Bp (map(to: Bp[0:n][0:600]), 4800 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
  for (int i = 0; i < n; i++)
    // CHECK: strided.c:[[#LOOP31:@LINE+19]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP30]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW Cp[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R Ap[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R Bp[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: alias      : 'Cp' and 'Ap' may overlap: checked at run time{{$}}
    // CHECK: alias      : 'Cp' and 'Bp' may overlap: checked at run time{{$}}
    // CHECK: alias guard: ((__INTPTR_TYPE__)Cp + 8 * (((__INTPTR_TYPE__)i) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Ap + 8 * (((__INTPTR_TYPE__)i) * 1100 + 0) || (__INTPTR_TYPE__)Ap + 8 * (((__INTPTR_TYPE__)i) * 1100 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Cp + 8 * (((__INTPTR_TYPE__)i) * 600 + 0)) && ((__INTPTR_TYPE__)Cp + 8 * (((__INTPTR_TYPE__)i) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Bp + 8 * ((0) * 600 + 0) || (__INTPTR_TYPE__)Bp + 8 * ((((__INTPTR_TYPE__)n - 1)) * 600 + ((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)Cp + 8 * (((__INTPTR_TYPE__)i) * 600 + 0)){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 4824 B across 3 region(s): Cp (map(tofrom: Cp[i:1][0:600]), 4800 B/elem), Ap (map(to: Ap[i:1][0:1100]), 8800 B/elem), Bp (map(to: Bp[0:n][0:600]), 4800 B/elem){{$}}
    // CHECK: - map guard: i >= 0 && n >= 1{{$}}
    // CHECK: - GPU behind the run-time overlap check: if (check) the GPU loop, else the original loop{{$}}
    for (int j = 0; j < n; j++)
      // CHECK: strided.c:[[#LOOP32:@LINE+16]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP31]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW Cp[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R Ap[i][k] : [i][k]{{$}}
      // CHECK-NEXT: R Bp[k][j] : [k][j]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW Cp[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: alias      : 'Cp' and 'Ap' may overlap: checked at run time{{$}}
      // CHECK: alias      : 'Cp' and 'Bp' may overlap: checked at run time{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < n; k++)
        Cp[i][j] += Ap[i][k] * Bp[k][j];
}

// 15. Two walks of different lengths in one loop, 100 rows (below the
// table's first entry) and 512: priced at their average, weighted by how
// often each runs.
void s_mixed(void) {
  // CHECK: strided.c:[[#LOOP33:@LINE+13]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 512{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 4 (4 affine){{$}}
  // CHECK-NEXT: R A[k][j] : [k][j]{{$}}
  // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
  // CHECK-NEXT: W x[j] : [j]{{$}}
  // CHECK-NEXT: W y[j] : [j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  for (int j = 0; j < N; j++) {
    double s = 0.0, t = 0.0;
    // CHECK: strided.c:[[#LOOP34:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 100{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP33]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R A[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < 100; k++)
      s += A[k][j];
    // CHECK: strided.c:[[#LOOP35:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP33]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 't' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: t) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < N; k++)
      t += B[k][j];
    x[j] = s;
    y[j] = t;
  }
}

// 16. Symbolic work with walks of two lengths, each in its own leading
// term: Aq's 600 rows under m, Bq's 1100 under p. The cost is weighted per
// term, as the walks per op are.
void s_two(int m, int p) {
  // CHECK: strided.c:[[#LOOP36:@LINE+14]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 600{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 4 (4 affine){{$}}
  // CHECK-NEXT: R Aq[k][j] : [k][j]{{$}}
  // CHECK-NEXT: R Bq[k][j] : [k][j]{{$}}
  // CHECK-NEXT: R Bq[k][j] : [k][j]{{$}}
  // CHECK-NEXT: W Cq[0][j] : [0][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if (600 * ((1 + 2 * (double)(m) + 3 * (double)(p)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 13608 B across 3 region(s): Aq (map(to: Aq[0:(((((__INTPTR_TYPE__)m - 1) > 599 ? 599 : ((__INTPTR_TYPE__)m - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)m - 1) > 599 ? 599 : ((__INTPTR_TYPE__)m - 1))) + 1 : 0)][0:1100]), 8800 B/elem), Bq (map(to: Bq[0:(((((__INTPTR_TYPE__)p - 1) > 1099 ? 1099 : ((__INTPTR_TYPE__)p - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)p - 1) > 1099 ? 1099 : ((__INTPTR_TYPE__)p - 1))) + 1 : 0)][0:600]), 4800 B/elem), Cq (map(tofrom: Cq[0:1][0:600]), 4800 B/elem){{$}}
  for (int j = 0; j < 600; j++) {
    double s = 0.0, t = 0.0;
    // CHECK: strided.c:[[#LOOP37:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP36]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R Aq[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < m; k++)
      s += Aq[k][j];
    // CHECK: strided.c:[[#LOOP38:@LINE+15]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP36]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: R Bq[k][j] : [k][j]{{$}}
    // CHECK-NEXT: R Bq[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 't' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: t) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < p; k++)
      t += Bq[k][j] * Bq[k][j];
    Cq[0][j] = s + t;
  }
}

// 17. A stepped walk covers its trip count's rows (512), not its range's
// (4096).
double Tq[4096][520];
void s_step(void) {
  // CHECK: strided.c:[[#LOOP39:@LINE+11]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 520{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : j{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: R Tq[k][j] : [k][j]{{$}}
  // CHECK-NEXT: W Cq[1][j] : [1][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  for (int j = 0; j < 520; j++) {
    double s = 0.0;
    // CHECK: strided.c:[[#LOOP40:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP39]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : j, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R Tq[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < 4096; k += 8)
      s += Tq[k][j];
    Cq[1][j] = s;
  }
}

// 18. Own columns: the parallel i picks A's column, k walks it.
void s_owncol(void) {
  // CHECK: strided.c:[[#LOOP41:@LINE+11]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 512{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: R A[k][i] : [k][i]{{$}}
  // CHECK-NEXT: W x[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : CPU_PARALLEL{{$}}
  for (int i = 0; i < N; i++) {
    double s = 0.0;
    // CHECK: strided.c:[[#LOOP42:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP41]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, k{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R A[k][i] : [k][i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int k = 0; k < N; k++)
      s += A[k][i];
    x[i] = s;
  }
}

// 19. Not own: column i + j, a window every thread's overlaps.
void s_window(void) {
  // CHECK: strided.c:[[#LOOP43:@LINE+12]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 504{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: R A[k][i + j] : [k][i + j]{{$}}
  // CHECK-NEXT: W y[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD{{$}}
  // CHECK: - data/iteration: 4169.016 B across 2 region(s): A (map(to: A[0:512][0:512]), 4096 B/elem), y (map(from: y[0:504]), 8 B/elem){{$}}
  for (int i = 0; i < N - 8; i++) {
    double s = 0.0;
    // CHECK: strided.c:[[#LOOP44:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 8{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP43]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 1 (1 affine){{$}}
    // CHECK-NEXT: R A[k][i + j] : [k][i + j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
    // CHECK: rejected   : fp-reduction{{$}}
    // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
    // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 0; j < 8; j++)
      // CHECK: strided.c:[[#LOOP45:@LINE+14]]:7{{$}}
      // CHECK: kind       : CONSTANT_BOUND{{$}}
      // CHECK: trip count : 512{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP44]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 1 (1 affine){{$}}
      // CHECK-NEXT: R A[k][i + j] : [k][i + j]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
      // CHECK: rejected   : fp-reduction{{$}}
      // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
      // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
      // CHECK: deps       : 0 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < N; k++)
        s += A[k][i + j];
    y[i] = s;
  }
}
