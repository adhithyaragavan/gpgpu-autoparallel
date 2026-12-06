// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 29 loop(s).
// Phase 3.3 (-gpu-occupancy): a GPU loop handing out P parallel iterations,
// P below the machine's saturation_iterations S, runs at P / S of the
// device's rate. Only a -machine file with the key prices it
// (tests/occupancy.test); the built-in defaults don't, so the CHECK lines
// here are the old pricing. P is the trip count, times the inner loop's
// under collapse(2).
// Runtime: eval/runtime/occupancy_main.c (also POLICY=gated
// P05_FLAGS=-machine=tests/Inputs/occupancy.json).
#define N 512
#define R 8192
double A[N][N], B[N][N], x[N];
double W[R][64];
double big[1 << 20], bigo[1 << 20];

// 1. heat-3d's shape: the inner range depends on i (no collapse), so the
// GPU pragma hands out n iterations, each a serial nest.
void o_tri(int n) {
  // CHECK: occupancy.c:[[#LOOP0:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
  // CHECK-NEXT: R x[k] : [k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 * (double)(n) + 3 * (double)(n) * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 12296 B across 3 region(s): A (map(tofrom: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), x (map(to: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: occupancy.c:[[#LOOP1:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP0]]:3, 1 child loop(s), perfect nest, triangular{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
    // CHECK-NEXT: R x[k] : [k]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(i) * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 4120 B across 3 region(s): A (map(tofrom: A[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((i > 511 ? 511 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) + 1 : 0)][0:512]), 4096 B/elem), x (map(to: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
    for (int j = 0; j <= i; j++)
      // CHECK: occupancy.c:[[#LOOP2:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP1]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
      // CHECK-NEXT: R x[k] : [k]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW A[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < n; k++)
        A[i][j] += B[j][k] * x[k];
}

// 2. collapse(2) with a run-time inner trip count: P = n * m.
void o_collapse(int n, int m) {
  // CHECK: occupancy.c:[[#LOOP3:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((1 * (double)(m) + 3 * (double)(m) * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 12288 B across 2 region(s): A (map(tofrom: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:((((((__INTPTR_TYPE__)n - 1) > ((__INTPTR_TYPE__)m - 1) ? ((__INTPTR_TYPE__)n - 1) : ((__INTPTR_TYPE__)m - 1)) > 511 ? 511 : (((__INTPTR_TYPE__)n - 1) > ((__INTPTR_TYPE__)m - 1) ? ((__INTPTR_TYPE__)n - 1) : ((__INTPTR_TYPE__)m - 1)))) + 1 > 0 ? (((((__INTPTR_TYPE__)n - 1) > ((__INTPTR_TYPE__)m - 1) ? ((__INTPTR_TYPE__)n - 1) : ((__INTPTR_TYPE__)m - 1)) > 511 ? 511 : (((__INTPTR_TYPE__)n - 1) > ((__INTPTR_TYPE__)m - 1) ? ((__INTPTR_TYPE__)n - 1) : ((__INTPTR_TYPE__)m - 1)))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: occupancy.c:[[#LOOP4:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP3]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(m) * ((3 * (double)(m)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 4112 B across 2 region(s): A (map(tofrom: A[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[((i < 0 ? i : 0) < 0 ? 0 : (i < 0 ? i : 0)):((((i > ((__INTPTR_TYPE__)m - 1) ? i : ((__INTPTR_TYPE__)m - 1)) > 511 ? 511 : (i > ((__INTPTR_TYPE__)m - 1) ? i : ((__INTPTR_TYPE__)m - 1)))) - (((i < 0 ? i : 0) < 0 ? 0 : (i < 0 ? i : 0))) + 1 > 0 ? (((i > ((__INTPTR_TYPE__)m - 1) ? i : ((__INTPTR_TYPE__)m - 1)) > 511 ? 511 : (i > ((__INTPTR_TYPE__)m - 1) ? i : ((__INTPTR_TYPE__)m - 1)))) - (((i < 0 ? i : 0) < 0 ? 0 : (i < 0 ? i : 0))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    for (int j = 0; j < m; j++)
      // CHECK: occupancy.c:[[#LOOP5:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP4]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
      // CHECK-NEXT: R B[k][j] : [k][j]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW A[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < m; k++)
        A[i][j] += B[i][k] * B[k][j];
}

// 3. collapse(2) with a constant inner trip count: P = n * 512.
void o_collapse_const(int n) {
  // CHECK: occupancy.c:[[#LOOP6:@LINE+14]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
  // CHECK-NEXT: R x[k] : [k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: collapse   : 2 (with 'j'){{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((512 + 1536 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 12296 B across 3 region(s): A (map(tofrom: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), x (map(to: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
  for (int i = 0; i < n; i++)
    // CHECK: occupancy.c:[[#LOOP7:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 512{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP6]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
    // CHECK-NEXT: R x[k] : [k]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
    // CHECK: profitability : GPU_OFFLOAD if (512 * ((3 * (double)(n)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 32 B across 3 region(s): A (map(tofrom: A[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[(i < 0 ? 0 : i):(((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 > 0 ? ((i > 511 ? 511 : i)) - ((i < 0 ? 0 : i)) + 1 : 0)][0:512]), 4096 B/elem), x (map(to: x[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
    for (int j = 0; j < N; j++)
      // CHECK: occupancy.c:[[#LOOP8:@LINE+14]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP7]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: RW A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
      // CHECK-NEXT: R x[k] : [k]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - RW A[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 1 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < n; k++)
        A[i][j] += B[i][k] * x[k];
}

// 4. Constant trips (the known-trip branch): 64 rows, the inner loop
// carries a dependence (no collapse): P = 64.
void o_rows(void) {
  // CHECK: occupancy.c:[[#LOOP9:@LINE+14]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 64{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : GPU_OFFLOAD{{$}}
  // CHECK: - data/iteration: 40896 B across 2 region(s): A (map(tofrom: A[0:64][0:512]), 4096 B/elem), B (map(to: B[1:511][0:512]), 4096 B/elem){{$}}
  for (int i = 0; i < 64; i++)
    // CHECK: occupancy.c:[[#LOOP10:@LINE+14]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 511{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP9]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W A[i][j] and R A[i][j - 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 1; j < N; j++)
      // CHECK: occupancy.c:[[#LOOP11:@LINE+14]]:7{{$}}
      // CHECK: kind       : CONSTANT_BOUND{{$}}
      // CHECK: trip count : 512{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP10]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : i, j, k{{$}}
      // CHECK: accesses   : 3 (3 affine){{$}}
      // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
      // CHECK-NEXT: R B[j][k] : [j][k]{{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - W A[i][j]: every iteration touches the same element{{$}}
      // CHECK: rejected   : array-dependence{{$}}
      // CHECK: deps       : 2 pair(s), 1 independent (1 ZIV){{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < N; k++)
        A[i][j] = A[i][j - 1] * 0.5 + B[j][k];
}

// 5. A constant outer count with run-time inner work: 64 < S (the capped
// test alone), and R = 8192 >= S (fills the device).
void o_const_small(int n) {
  // CHECK: occupancy.c:[[#LOOP12:@LINE+16]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 64{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : GPU_OFFLOAD if (64 * ((6 * (double)(((__INTPTR_TYPE__)n - 1))) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 8200 B across 2 region(s): A (map(tofrom: A[0:64][0:512]), 4096 B/elem), x (map(to: x[1:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 : 0)]), 8 B/elem){{$}}
  for (int i = 0; i < 64; i++)
    // CHECK: occupancy.c:[[#LOOP13:@LINE+16]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP12]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W A[i][j] and R A[i][j - 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 1; j < n; j++)
      A[i][j] = A[i][j - 1] * 0.5 + x[j] * x[j] * x[j];
}
void o_const_large(int m) {
  // CHECK: occupancy.c:[[#LOOP14:@LINE+16]]:3{{$}}
  // CHECK: kind       : CONSTANT_BOUND{{$}}
  // CHECK: trip count : 8192{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: W W[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R W[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 5 pair(s), 5 independent (5 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : GPU_OFFLOAD if (8192 * ((6 * (double)(((__INTPTR_TYPE__)m - 1))) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 1024 B across 1 region(s): W (map(tofrom: W[0:8192][0:64]), 512 B/elem){{$}}
  for (int i = 0; i < R; i++)
    // CHECK: occupancy.c:[[#LOOP15:@LINE+16]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP14]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W W[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R W[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R W[i][j] : [i][j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W W[i][j] and R W[i][j - 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 5 pair(s), 4 independent (4 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 1; j < m; j++)
      W[i][j] = W[i][j - 1] * 0.5 + W[i][j] * W[i][j] * W[i][j];
}

// 6. A symbolic trip count, constant-trip work (the per-element rates):
// the crossover moves up to where the device is filled.
void o_flat(int n) {
  // CHECK: occupancy.c:[[#LOOP16:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 2 (2 affine){{$}}
  // CHECK-NEXT: R bigo[i] : [i]{{$}}
  // CHECK-NEXT: W big[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: profitability : GPU_OFFLOAD if (n >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 16 B across 2 region(s): bigo (map(to: bigo[0:(((((__INTPTR_TYPE__)n - 1) > 1048575 ? 1048575 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 1048575 ? 1048575 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem), big (map(from: big[0:(((((__INTPTR_TYPE__)n - 1) > 1048575 ? 1048575 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 1048575 ? 1048575 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)]), 8 B/elem){{$}}
  // CHECK: - map guard: n >= 1{{$}}
  for (int i = 0; i < n; i++) {
    double v = bigo[i];
    // CHECK: occupancy.c:[[#LOOP17:@LINE+11]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 256{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP16]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, r{{$}}
    // CHECK: accesses   : 0 (0 affine){{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - loop-carried dependence: 'v' carries a value from one iteration to the next{{$}}
    // CHECK: rejected   : scalar-dependence{{$}}
    // CHECK: deps       : 0 pair(s), 0 independent{{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int r = 0; r < 256; r++)
      v = v * 0.999 + 0.001;
    big[i] = v;
  }
}

// 7. heat-3d's time loop: the two nests share a `target data` region, whose
// condition carries their guards.
void o_steps(int steps, int n) {
  // CHECK: occupancy.c:[[#LOOP18:@LINE+21]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : t{{$}}
  // CHECK: accesses   : 10 (10 affine){{$}}
  // CHECK-NEXT: W B[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i - 1][j] : [i - 1][j]{{$}}
  // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
  // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R B[i - 1][j] : [i - 1][j]{{$}}
  // CHECK-NEXT: R B[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - could not prove W B[i][j] independent{{$}}
  // CHECK: rejected   : unproven-dependence{{$}}
  // CHECK: deps       : 10 pair(s), 0 independent{{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int t = 0; t < steps; t++) {
    // CHECK: occupancy.c:[[#LOOP19:@LINE+17]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP18]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : t, i{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W B[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i - 1][j] : [i - 1][j]{{$}}
    // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
    // CHECK: profitability : GPU_OFFLOAD{{$}}
    // CHECK: - data/iteration: 8192 B across 2 region(s): B (map(tofrom: B[1:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 : 0)][0:512]), 4096 B/elem), A (map(to: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    // CHECK: - data region (line {{[0-9]+}}): resident in target data if((double)(n) * ((1 * (double)(((__INTPTR_TYPE__)n - 1)) + 7 * (double)(((__INTPTR_TYPE__)n - 1)) * (double)(((__INTPTR_TYPE__)n - 1))) - 15560) >= 262144); transfer 0.667x of its own maps per run (4 section copies over 2*t kernel runs per entry){{$}}
    for (int i = 1; i < n; i++)
      // CHECK: occupancy.c:[[#LOOP20:@LINE+16]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP19]]:5, 1 child loop(s), perfect nest, triangular{{$}}
      // CHECK: nest ivs   : t, i, j{{$}}
      // CHECK: accesses   : 5 (5 affine){{$}}
      // CHECK-NEXT: W B[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R A[i - 1][j] : [i - 1][j]{{$}}
      // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
      // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
      // CHECK-NEXT: safety     : SAFE{{$}}
      // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
      // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
      // CHECK: profitability : CPU_PARALLEL if ((double)(i) * (7 * (double)(((__INTPTR_TYPE__)n - 1))) >= {{[0-9]+}}){{$}}
      // CHECK: - GPU offload declined: no map() section: the map() clause can't name a bound of B[i][j]: 'i' is shadowed in 'o_steps', so the check can't name it -> CPU_PARALLEL, which needs no map{{$}}
      for (int j = 1; j <= i; j++)
        // CHECK: occupancy.c:[[#LOOP21:@LINE+16]]:9{{$}}
        // CHECK: kind       : VARIABLE_BOUND{{$}}
        // CHECK: trip count : <not statically known>{{$}}
        // CHECK: nest       : depth 3, parent [[#LOOP20]]:7, 0 child loop(s){{$}}
        // CHECK: nest ivs   : t, i, j, k{{$}}
        // CHECK: accesses   : 5 (5 affine){{$}}
        // CHECK-NEXT: W B[i][j] : [i][j]{{$}}
        // CHECK-NEXT: R A[i][j] : [i][j]{{$}}
        // CHECK-NEXT: R A[i - 1][j] : [i - 1][j]{{$}}
        // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
        // CHECK-NEXT: R A[i][k] : [i][k]{{$}}
        // CHECK-NEXT: safety     : UNSAFE{{$}}
        // CHECK: - W B[i][j]: every iteration touches the same element{{$}}
        // CHECK: rejected   : array-dependence{{$}}
        // CHECK: deps       : 1 pair(s), 0 independent{{$}}
        // CHECK: profitability : SEQUENTIAL{{$}}
        for (int k = 1; k < n; k++)
          B[i][j] = 0.25 * (A[i][j] + A[i - 1][j] + A[i][j - 1] + A[i][k]);
    // CHECK: occupancy.c:[[#LOOP22:@LINE+17]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP18]]:3, 1 child loop(s), perfect nest{{$}}
    // CHECK: nest ivs   : t, i{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R B[i - 1][j] : [i - 1][j]{{$}}
    // CHECK-NEXT: R B[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
    // CHECK: profitability : GPU_OFFLOAD{{$}}
    // CHECK: - data/iteration: 8192 B across 2 region(s): A (map(tofrom: A[1:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 : 0)][0:512]), 4096 B/elem), B (map(to: B[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem){{$}}
    // CHECK: - data region (line {{[0-9]+}}): resident in target data if((double)(n) * ((1 * (double)(((__INTPTR_TYPE__)n - 1)) + 7 * (double)(((__INTPTR_TYPE__)n - 1)) * (double)(((__INTPTR_TYPE__)n - 1))) - 15560) >= 262144); transfer 0.667x of its own maps per run (4 section copies over 2*t kernel runs per entry){{$}}
    for (int i = 1; i < n; i++)
      // CHECK: occupancy.c:[[#LOOP23:@LINE+16]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP22]]:5, 1 child loop(s), perfect nest, triangular{{$}}
      // CHECK: nest ivs   : t, i, j{{$}}
      // CHECK: accesses   : 5 (5 affine){{$}}
      // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
      // CHECK-NEXT: R B[i - 1][j] : [i - 1][j]{{$}}
      // CHECK-NEXT: R B[i][j - 1] : [i][j - 1]{{$}}
      // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
      // CHECK-NEXT: safety     : SAFE{{$}}
      // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
      // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
      // CHECK: profitability : CPU_PARALLEL if ((double)(i) * (7 * (double)(((__INTPTR_TYPE__)n - 1))) >= {{[0-9]+}}){{$}}
      // CHECK: - GPU offload declined: no map() section: the map() clause can't name a bound of A[i][j]: 'i' is shadowed in 'o_steps', so the check can't name it -> CPU_PARALLEL, which needs no map{{$}}
      for (int j = 1; j <= i; j++)
        // CHECK: occupancy.c:[[#LOOP24:@LINE+16]]:9{{$}}
        // CHECK: kind       : VARIABLE_BOUND{{$}}
        // CHECK: trip count : <not statically known>{{$}}
        // CHECK: nest       : depth 3, parent [[#LOOP23]]:7, 0 child loop(s){{$}}
        // CHECK: nest ivs   : t, i, j, k{{$}}
        // CHECK: accesses   : 5 (5 affine){{$}}
        // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
        // CHECK-NEXT: R B[i][j] : [i][j]{{$}}
        // CHECK-NEXT: R B[i - 1][j] : [i - 1][j]{{$}}
        // CHECK-NEXT: R B[i][j - 1] : [i][j - 1]{{$}}
        // CHECK-NEXT: R B[i][k] : [i][k]{{$}}
        // CHECK-NEXT: safety     : UNSAFE{{$}}
        // CHECK: - W A[i][j]: every iteration touches the same element{{$}}
        // CHECK: rejected   : array-dependence{{$}}
        // CHECK: deps       : 1 pair(s), 0 independent{{$}}
        // CHECK: profitability : SEQUENTIAL{{$}}
        for (int k = 1; k < n; k++)
          A[i][j] = 0.25 * (B[i][j] + B[i - 1][j] + B[i][j - 1] + B[i][k]);
  }
}

// 8. A strided outer loop: P = n / 8 (the bound text n is not the count),
// and a descending one, whose count isn't written (not priced).
void o_stride(int n) {
  // CHECK: occupancy.c:[[#LOOP25:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : GPU_OFFLOAD if ((double)(n) * ((6 * (double)(((__INTPTR_TYPE__)n - 1))) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - data/iteration: 8200 B across 2 region(s): A (map(tofrom: A[0:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) + 1 : 0)][0:512]), 4096 B/elem), x (map(to: x[1:(((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 > 0 ? ((((__INTPTR_TYPE__)n - 1) > 511 ? 511 : ((__INTPTR_TYPE__)n - 1))) - (1) + 1 : 0)]), 8 B/elem){{$}}
  for (int i = 0; i < n; i += 8)
    // CHECK: occupancy.c:[[#LOOP26:@LINE+16]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP25]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W A[i][j] and R A[i][j - 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 1; j < n; j++)
      A[i][j] = A[i][j - 1] * 0.5 + x[j] * x[j] * x[j];
}
void o_down(int n) {
  // CHECK: occupancy.c:[[#LOOP27:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : i{{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
  // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: R x[j] : [j]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
  // CHECK: profitability : CPU_PARALLEL if (n >= {{[0-9]+}}){{$}}
  for (int i = N - 1; i >= n; i--)
    // CHECK: occupancy.c:[[#LOOP28:@LINE+16]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 511{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP27]]:3, 0 child loop(s){{$}}
    // CHECK: nest ivs   : i, j{{$}}
    // CHECK: accesses   : 5 (5 affine){{$}}
    // CHECK-NEXT: W A[i][j] : [i][j]{{$}}
    // CHECK-NEXT: R A[i][j - 1] : [i][j - 1]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: R x[j] : [j]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W A[i][j] and R A[i][j - 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int j = 1; j < N; j++)
      A[i][j] = A[i][j - 1] * 0.5 + x[j] * x[j] * x[j];
}
