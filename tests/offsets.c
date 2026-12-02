// RUN: %p05 %s -- %cflags | FileCheck %s
// CHECK: Analyzed 38 loop(s).
// Phase 3.2: CoMD's force-loop shapes.
//   -box-offsets: an inner loop `for (i = M*b; i < M*b + X; i++)` over box
//     b's slots, X an array element `n[b]` or a local copy of one that is
//     never written again. The bound inspector checks X <= M (or < M for
//     `<=`) at run time, and the dependence test sees i = M*b + t with
//     t in [0, M-1].
//   -typed-reads: a read of memory the analysis can't name (a row of an
//     `int **` table) is no hazard when no write in the loop has a type
//     that may alias it (strict aliasing; same-width integers alias).
//   -box-work: the guard prices the inner loops by the inspected mean of X.
// Every SAFE case has a twin that must not be. Also RUN by
// scripts/check_parallel.sh with eval/runtime/offsets_main.c.

#define M 64

// --- SAFE -------------------------------------------------------------------

// LJ force: the atoms of box b against those of its 27 neighbours (the
// neighbour table is an `int **` the loop only reads).
void o_force(int nb, const int *restrict na, int **nbr,
             double (*restrict f)[3], double *restrict U,
             const double (*restrict r)[3]) {
  // CHECK: offsets.c:[[#LOOP0:@LINE+29]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 10 (8 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: R nbr[b][t] : non-affine: base is a pointer loaded from memory ('nbr[b]'){{$}}
  // CHECK-NEXT: R nbr[b] : [b]{{$}}
  // CHECK-NEXT: R na[jb] : non-affine: uses 'jb' (= nbr[b][t]): subscript reads memory ('nbr[b][t]'){{$}}
  // CHECK-NEXT: R r[i][0] : [i][0]{{$}}
  // CHECK-NEXT: R r[j][0] : [j][0]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: RW f[i][m] : [i][m]{{$}}
  // CHECK-NEXT: R r[j][m] : [j][m]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 3 pair(s), 3 independent (3 Banerjee); 1 read(s) of unnamed memory of a type no write in the loop has{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'na' and 'f' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'nbr' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'nbr' and 'f' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'r' and 'U' can't overlap (restrict){{$}}
  // CHECK: alias      : 'r' and 'f' can't overlap (restrict){{$}}
  // CHECK: alias      : 'U' and 'f' can't overlap (restrict){{$}}
  // CHECK: alias      : 'i' stays below its start + 64: its loop's bound checked at run time{{$}}
  // CHECK: alias guard: (((__INTPTR_TYPE__)nb - 1) >= 0 && p05_all_le_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 64)){{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(nb) * ((54 + 513 * (((__INTPTR_TYPE__)nb - {{[0-9]+}}) >= 0 ? p05_trips_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 0) / (double)(((__INTPTR_TYPE__)nb - 1) - 0 + 1) : 0.0)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: pointer disjointness is only checked at run time -> CPU_PARALLEL, guarded by the check{{$}}
  for (int b = 0; b < nb; b++) {
    int ni = na[b];
    // CHECK: offsets.c:[[#LOOP1:@LINE+27]]:5{{$}}
    // CHECK: kind       : CONSTANT_BOUND{{$}}
    // CHECK: trip count : 27{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP0]]:3, 1 child loop(s){{$}}
    // CHECK: nest ivs   : b, t{{$}}
    // CHECK: accesses   : 9 (7 affine){{$}}
    // CHECK-NEXT: R nbr[b][t] : non-affine: base is a pointer loaded from memory ('nbr[b]'){{$}}
    // CHECK-NEXT: R nbr[b] : [b]{{$}}
    // CHECK-NEXT: R na[jb] : non-affine: uses 'jb' (= nbr[b][t]): subscript reads memory ('nbr[b][t]'){{$}}
    // CHECK-NEXT: R r[i][0] : [i][0]{{$}}
    // CHECK-NEXT: R r[j][0] : [j][0]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: RW f[i][m] : [i][m]{{$}}
    // CHECK-NEXT: R r[j][m] : [j][m]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W U[i]: every iteration touches the same element{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 3 pair(s), 0 independent; 1 read(s) of unnamed memory of a type no write in the loop has{{$}}
    // CHECK: alias      : 'nbr' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: alias      : 'nbr' and 'f' can't overlap (incompatible element types){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: alias      : 'na' and 'f' can't overlap (incompatible element types){{$}}
    // CHECK: alias      : 'r' and 'U' can't overlap (restrict){{$}}
    // CHECK: alias      : 'r' and 'f' can't overlap (restrict){{$}}
    // CHECK: alias      : 'U' and 'f' can't overlap (restrict){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int t = 0; t < 27; t++) {
      int jb = nbr[b][t];
      int nj = na[jb];
      // CHECK: offsets.c:[[#LOOP2:@LINE+21]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP1]]:5, 1 child loop(s), perfect nest, triangular{{$}}
      // CHECK: nest ivs   : b, t, i{{$}}
      // CHECK: accesses   : 6 (6 affine){{$}}
      // CHECK-NEXT: R r[i][0] : [i][0]{{$}}
      // CHECK-NEXT: R r[j][0] : [j][0]{{$}}
      // CHECK-NEXT: W U[i] : [i]{{$}}
      // CHECK-NEXT: R U[i] : [i]{{$}}
      // CHECK-NEXT: RW f[i][m] : [i][m]{{$}}
      // CHECK-NEXT: R r[j][m] : [j][m]{{$}}
      // CHECK-NEXT: safety     : SAFE{{$}}
      // CHECK: deps       : 3 pair(s), 3 independent (3 SIV){{$}}
      // CHECK: alias      : 'r' and 'U' can't overlap (restrict){{$}}
      // CHECK: alias      : 'r' and 'f' can't overlap (restrict){{$}}
      // CHECK: alias      : 'U' and 'f' can't overlap (restrict){{$}}
      // CHECK: collapse   : no, the inner loop is not SAFE on its own{{$}}
      // CHECK: profitability : GPU_OFFLOAD if ((double)(b * M + ni) * ((1 + 15 * (double)(nj)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
      // CHECK: - data/iteration: 88 B across 3 region(s): r (map(to: r[((64 * (__INTPTR_TYPE__)b) < (64 * (__INTPTR_TYPE__)jb) ? (64 * (__INTPTR_TYPE__)b) : (64 * (__INTPTR_TYPE__)jb)):(((64 * (__INTPTR_TYPE__)b + (__INTPTR_TYPE__)ni - 1) > (64 * (__INTPTR_TYPE__)jb + (__INTPTR_TYPE__)nj - 1) ? (64 * (__INTPTR_TYPE__)b + (__INTPTR_TYPE__)ni - 1) : (64 * (__INTPTR_TYPE__)jb + (__INTPTR_TYPE__)nj - 1))) - (((64 * (__INTPTR_TYPE__)b) < (64 * (__INTPTR_TYPE__)jb) ? (64 * (__INTPTR_TYPE__)b) : (64 * (__INTPTR_TYPE__)jb))) + 1][0:3]), 24 B/elem), U (map(tofrom: U[(64 * (__INTPTR_TYPE__)b):ni]), 8 B/elem), f (map(tofrom: f[(64 * (__INTPTR_TYPE__)b):ni][0:3]), 24 B/elem){{$}}
      // CHECK: - map guard: ((64 * (__INTPTR_TYPE__)b) < (64 * (__INTPTR_TYPE__)jb) ? (64 * (__INTPTR_TYPE__)b) : (64 * (__INTPTR_TYPE__)jb)) >= 0 && (64 * (__INTPTR_TYPE__)b) >= 0 && ni >= 1 && nj >= 1{{$}}
      for (int i = M * b; i < b * M + ni; i++)
        // CHECK: offsets.c:[[#LOOP3:@LINE+20]]:9{{$}}
        // CHECK: kind       : VARIABLE_BOUND{{$}}
        // CHECK: trip count : <not statically known>{{$}}
        // CHECK: nest       : depth 3, parent [[#LOOP2]]:7, 1 child loop(s){{$}}
        // CHECK: nest ivs   : b, t, i, j{{$}}
        // CHECK: accesses   : 6 (6 affine){{$}}
        // CHECK-NEXT: R r[i][0] : [i][0]{{$}}
        // CHECK-NEXT: R r[j][0] : [j][0]{{$}}
        // CHECK-NEXT: W U[i] : [i]{{$}}
        // CHECK-NEXT: R U[i] : [i]{{$}}
        // CHECK-NEXT: RW f[i][m] : [i][m]{{$}}
        // CHECK-NEXT: R r[j][m] : [j][m]{{$}}
        // CHECK-NEXT: safety     : UNSAFE{{$}}
        // CHECK: - W U[i]: every iteration touches the same element{{$}}
        // CHECK: rejected   : array-dependence{{$}}
        // CHECK: deps       : 3 pair(s), 0 independent{{$}}
        // CHECK: alias      : 'r' and 'U' can't overlap (restrict){{$}}
        // CHECK: alias      : 'r' and 'f' can't overlap (restrict){{$}}
        // CHECK: alias      : 'U' and 'f' can't overlap (restrict){{$}}
        // CHECK: profitability : SEQUENTIAL{{$}}
        for (int j = jb * M; j < jb * M + nj; j++) {
          double d = r[i][0] - r[j][0];
          U[i] = 0.5 * U[i] + d;
          // CHECK: offsets.c:[[#LOOP4:@LINE+12]]:11{{$}}
          // CHECK: kind       : CONSTANT_BOUND{{$}}
          // CHECK: trip count : 3{{$}}
          // CHECK: nest       : depth 4, parent [[#LOOP3]]:9, 0 child loop(s){{$}}
          // CHECK: nest ivs   : b, t, i, j, m{{$}}
          // CHECK: accesses   : 2 (2 affine){{$}}
          // CHECK-NEXT: RW f[i][m] : [i][m]{{$}}
          // CHECK-NEXT: R r[j][m] : [j][m]{{$}}
          // CHECK-NEXT: safety     : SAFE{{$}}
          // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
          // CHECK: alias      : 'f' and 'r' can't overlap (restrict){{$}}
          // CHECK: profitability : SEQUENTIAL{{$}}
          for (int m = 0; m < 3; m++)
            f[i][m] -= d * r[j][m];
        }
    }
  }
}

// The bound read directly.
void o_direct(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP5:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 Banerjee){{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'i' stays below its start + 64: its loop's bound checked at run time{{$}}
  // CHECK: alias guard: (((__INTPTR_TYPE__)nb - 1) >= 0 && p05_all_le_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 64)){{$}}
  // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(nb) * ((1 + 5 * (((__INTPTR_TYPE__)nb - {{[0-9]+}}) >= 0 ? p05_trips_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 0) / (double)(((__INTPTR_TYPE__)nb - 1) - 0 + 1) : 0.0)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: pointer disjointness is only checked at run time -> CPU_PARALLEL, guarded by the check{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP6:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP5]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (M * b + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = M * b; i < M * b + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
}

// `<=`: slots M*b .. M*b + na[b], so na[b] < M.
void o_le(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP7:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 Banerjee){{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'i' stays below its start + 64: its loop's bound checked at run time{{$}}
  // CHECK: alias guard: (((__INTPTR_TYPE__)nb - 1) >= 0 && p05_all_le_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 63)){{$}}
  // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(nb) * ((1 + 5 * (((__INTPTR_TYPE__)nb - {{[0-9]+}}) >= 0 ? p05_trips_int(na, 0, ((__INTPTR_TYPE__)nb - 1), -1) / (double)(((__INTPTR_TYPE__)nb - 1) - 0 + 1) : 0.0)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: pointer disjointness is only checked at run time -> CPU_PARALLEL, guarded by the check{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP8:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP7]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (M * b + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = M * b; i <= M * b + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
}

// Boxes of 32.
void o_small(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP9:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 Banerjee){{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'i' stays below its start + 32: its loop's bound checked at run time{{$}}
  // CHECK: alias guard: (((__INTPTR_TYPE__)nb - 1) >= 0 && p05_all_le_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 32)){{$}}
  // CHECK: collapse   : no, the inner loop's range is not a fixed, exact rectangle{{$}}
  // CHECK: profitability : CPU_PARALLEL if ((double)(nb) * ((1 + 5 * (((__INTPTR_TYPE__)nb - {{[0-9]+}}) >= 0 ? p05_trips_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 0) / (double)(((__INTPTR_TYPE__)nb - 1) - 0 + 1) : 0.0)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: pointer disjointness is only checked at run time -> CPU_PARALLEL, guarded by the check{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP10:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP9]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (32 * b + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = 32 * b; i < 32 * b + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
}

// A table row read while only doubles are written.
void o_table(int nb, int **tab, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP11:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 4 (3 affine){{$}}
  // CHECK-NEXT: W U[b] : [b]{{$}}
  // CHECK-NEXT: R U[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV); 1 read(s) of unnamed memory of a type no write in the loop has{{$}}
  // CHECK: alias      : 'U' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : CPU_PARALLEL if (nb >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: tab[b][0] has no named base -> CPU_PARALLEL, which needs no map{{$}}
  for (int b = 0; b < nb; b++)
    U[b] = U[b] + tab[b][0];
}

// --- NOT SAFE ---------------------------------------------------------------

// The copy changes after its declaration.
void o_changed(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP12:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - could not prove W U[i] independent{{$}}
  // CHECK: rejected   : unproven-dependence{{$}}
  // CHECK: deps       : 2 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++) {
    int ni = na[b];
    ni += 1;
    // CHECK: offsets.c:[[#LOOP13:@LINE+12]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP12]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: profitability : CPU_PARALLEL if (M * b + ni >= {{[0-9]+}}){{$}}
    // CHECK: - data region (line {{[0-9]+}}): not hoisted: 'b' changes inside it{{$}}
    for (int i = M * b; i < M * b + ni; i++)
      U[i] = 0.5 * U[i] + b;
  }
}

// Reads the next slot: box b's last atom reads box b + 1's first.
void o_next(int nb, const int *restrict na, double *restrict U,
            const double *restrict V) {
  // CHECK: offsets.c:[[#LOOP14:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 4 (4 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i + 1] : [i + 1]{{$}}
  // CHECK-NEXT: R V[i] : [i]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - could not prove W U[i] independent{{$}}
  // CHECK: rejected   : unproven-dependence{{$}}
  // CHECK: deps       : 2 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'U' and 'V' can't overlap (restrict){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP15:@LINE+17]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP14]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 4 (4 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i + 1] : [i + 1]{{$}}
    // CHECK-NEXT: R V[i] : [i]{{$}}
    // CHECK-NEXT: safety     : UNSAFE{{$}}
    // CHECK: - W U[i] and R U[i + 1]: the same element is touched 1 iteration(s) apart{{$}}
    // CHECK: rejected   : array-dependence{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: alias      : 'U' and 'V' can't overlap (restrict){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int i = M * b; i < M * b + na[b]; i++)
      U[i] = U[i + 1] + V[i];
}

// The bound's offset is not the start: slots M*b .. M*b + M + na[b] - 1
// reach box b + 1's.
void o_past(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP16:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - could not prove W U[i] independent{{$}}
  // CHECK: rejected   : unproven-dependence{{$}}
  // CHECK: deps       : 2 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP17:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP16]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (M * b + M + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = M * b; i < M * b + M + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
}

// Twice the stride in the bound: box b ends at slot 2*M*b + na[b].
void o_stride(int nb, const int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP18:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (3 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - could not prove W U[i] independent{{$}}
  // CHECK: rejected   : unproven-dependence{{$}}
  // CHECK: deps       : 2 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP19:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP18]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (2 * M * b + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = M * b; i < 2 * M * b + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
}

// The loop writes the counts it reads its bounds from.
void o_writes_counts(int nb, int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP20:@LINE+17]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 5 (5 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i] : [i]{{$}}
  // CHECK-NEXT: W na[b + 1] : [b + 1]{{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - R na[b] and W na[b + 1]: the same element is touched 1 iteration(s) apart{{$}}
  // CHECK: rejected   : array-dependence, unproven-dependence{{$}}
  // CHECK: deps       : 5 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++) {
    // CHECK: offsets.c:[[#LOOP21:@LINE+14]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP20]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 3 (3 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i] : [i]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : CPU_PARALLEL if (M * b + na[b] >= {{[0-9]+}}){{$}}
    // CHECK: - GPU offload declined: no map() section: can't map 'na': no access to it runs on every iteration, so the ends of its range aren't surely touched -> CPU_PARALLEL, which needs no map{{$}}
    for (int i = M * b; i < M * b + na[b]; i++)
      U[i] = 0.5 * U[i] + b;
    if (b + 1 < nb)
      na[b + 1] = na[b];
  }
}

// A table row read while ints are written: the row may be them.
void o_table_int(int nb, int **tab, int *restrict cnt) {
  // CHECK: offsets.c:[[#LOOP22:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 4 (3 affine){{$}}
  // CHECK-NEXT: W cnt[b] : [b]{{$}}
  // CHECK-NEXT: R cnt[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: alias      : 'cnt' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    cnt[b] = cnt[b] + tab[b][0];
}

// Same width, other signedness: may alias.
void o_table_unsigned(int nb, int **tab, unsigned *restrict cnt) {
  // CHECK: offsets.c:[[#LOOP23:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 4 (3 affine){{$}}
  // CHECK-NEXT: W cnt[b] : [b]{{$}}
  // CHECK-NEXT: R cnt[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: alias      : 'cnt' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    cnt[b] = cnt[b] + (unsigned)tab[b][0];
}

// A char write may be anything.
void o_table_char(int nb, int **tab, char *restrict c) {
  // CHECK: offsets.c:[[#LOOP24:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W c[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'c' and 'tab' can't overlap (restrict){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    c[b] = (char)tab[b][0];
}

// Another table's row pointers written while rows are read: `int *`
// writes can't change `int`s (SAFE: the write is named, apart by restrict).
void o_table_ptrs(int nb, int **tab, int **restrict out) {
  // CHECK: offsets.c:[[#LOOP25:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 4 (3 affine){{$}}
  // CHECK-NEXT: W out[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : SAFE{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV); 1 read(s) of unnamed memory of a type no write in the loop has{{$}}
  // CHECK: alias      : 'out' and 'tab' can't overlap (restrict){{$}}
  // CHECK: profitability : CPU_PARALLEL if (nb >= {{[0-9]+}}){{$}}
  // CHECK: - GPU offload declined: no map() section: tab[b][0] has no named base -> CPU_PARALLEL, which needs no map{{$}}
  for (int b = 0; b < nb; b++)
    out[b] = tab[b] + tab[b][0];
}

// --- Review regressions (2026-12-02): each must not be SAFE -----------------

// -box-offsets: i / 2 reads box b / 2's slots (the value bound must see i,
// not the box offset t).
void o_half(int nb, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP26:@LINE+13]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 1 child loop(s), perfect nest{{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 2 (1 affine){{$}}
  // CHECK-NEXT: W U[i] : [i]{{$}}
  // CHECK-NEXT: R U[i / 2] : non-affine: subscript uses operator '/'; in [32, 64*nb - 1]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - cannot test W U[i] and R U[i / 2]: R U[i / 2] is non-affine (subscript uses operator '/'){{$}}
  // CHECK: rejected   : non-affine-subscript{{$}}
  // CHECK: deps       : 2 pair(s), 1 independent (1 Banerjee){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 1; b < nb; b++)
    // CHECK: offsets.c:[[#LOOP27:@LINE+13]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP26]]:3, 0 child loop(s), triangular{{$}}
    // CHECK: nest ivs   : b, i{{$}}
    // CHECK: accesses   : 2 (1 affine){{$}}
    // CHECK-NEXT: W U[i] : [i]{{$}}
    // CHECK-NEXT: R U[i / 2] : non-affine: subscript uses operator '/'{{$}}
    // CHECK-NEXT: safety     : UNKNOWN{{$}}
    // CHECK: - cannot test W U[i] and R U[i / 2]: R U[i / 2] is non-affine (subscript uses operator '/'){{$}}
    // CHECK: rejected   : non-affine-subscript{{$}}
    // CHECK: deps       : 2 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: profitability : SEQUENTIAL{{$}}
    for (int i = M * b; i < M * b + M; i++)
      U[i] = U[i / 2] + 1.0;
}

// -typed-reads: a callee's int write (the call itself is a double).
static int o_setc(int *c, int k, int v) { c[k] = v; return 1; }
void o_callee_write(int nb, int **tab, int *restrict cnt, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP28:@LINE+19]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: o_setc reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 4 (3 affine){{$}}
  // CHECK-NEXT: W U[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: W o_setc(): c[k] : [b] of 'cnt'{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 2 pair(s), 2 independent (2 SIV){{$}}
  // CHECK: alias      : 'U' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'U' and 'cnt' can't overlap (incompatible element types){{$}}
  // CHECK: alias      : 'tab' and 'cnt' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    U[b] = 0.5 * o_setc(cnt, b, tab[b][0] + 1);
}

// A callee's int read (the call itself is a double).
static double o_rd(int **t, int b) { return (double)t[b][0]; }
void o_callee_read(int nb, int **tab, int *restrict cnt) {
  // CHECK: offsets.c:[[#LOOP29:@LINE+16]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: o_rd reaches 0 function(s), max depth 0: <nothing> (leaf){{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W cnt[b] : [b]{{$}}
  // CHECK-NEXT: R o_rd(): t[b][0] : non-affine: base is a pointer loaded from memory ('t[b]'){{$}}
  // CHECK-NEXT: R o_rd(): t[b] : [b] of 'tab'{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R o_rd(): t[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('t[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'cnt' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    cnt[b] = (int)o_rd(tab, b) + 1;
}

// A may_alias float write.
typedef float __attribute__((may_alias)) o_mfloat;
void o_may_alias(int nb, o_mfloat *w, int **tab) {
  // CHECK: offsets.c:[[#LOOP30:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W w[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'w' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    w[b] = (float)tab[b][0] + 0.5f;
}

// A vector write.
typedef int o_v4 __attribute__((vector_size(16)));
void o_vector(int nb, o_v4 *w, int **tab) {
  // CHECK: offsets.c:[[#LOOP31:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W w[b] : [b]{{$}}
  // CHECK-NEXT: R tab[b][0] : non-affine: base is a pointer loaded from memory ('tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R tab[b][0] reads memory this analysis cannot name (base is a pointer loaded from memory ('tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'w' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    w[b] = (o_v4){tab[b][0], 1, 2, 3};
}

// A float write and a complex read (laid out as two floats).
void o_complex(int nb, float *w, float _Complex **tab) {
  // CHECK: offsets.c:[[#LOOP32:@LINE+15]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 0 child loop(s){{$}}
  // CHECK: nest ivs   : b{{$}}
  // CHECK: accesses   : 3 (2 affine){{$}}
  // CHECK-NEXT: W w[2 * b] : [2*b]{{$}}
  // CHECK-NEXT: R *tab[b] : non-affine: dereferences something other than a named pointer plus an offset ('*tab[b]'){{$}}
  // CHECK-NEXT: R tab[b] : [b]{{$}}
  // CHECK-NEXT: safety     : UNKNOWN{{$}}
  // CHECK: - R *tab[b] reads memory this analysis cannot name (dereferences something other than a named pointer plus an offset ('*tab[b]')), which a write in the loop could alias{{$}}
  // CHECK: rejected   : unknown-base{{$}}
  // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
  // CHECK: alias      : 'w' and 'tab' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int b = 0; b < nb; b++)
    w[2 * b] = __real__(*tab[b]) + 1.0f;
}

// -box-work: a GPU loop's guard that sums na (read before each run) must
// not become a hoisted region's condition: the next loop writes na while
// the region would hold it on the device.
void o_steps(int T, int nb, int *restrict na, double *restrict U) {
  // CHECK: offsets.c:[[#LOOP33:@LINE+20]]:3{{$}}
  // CHECK: kind       : VARIABLE_BOUND{{$}}
  // CHECK: trip count : <not statically known>{{$}}
  // CHECK: nest       : depth 0, 2 child loop(s){{$}}
  // CHECK: nest ivs   : t{{$}}
  // CHECK: accesses   : 8 (8 affine){{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: RW U[b] : [b]{{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W na[b] : [b]{{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: R na[b] : [b]{{$}}
  // CHECK-NEXT: W na[0] : [0]{{$}}
  // CHECK-NEXT: R na[0] : [0]{{$}}
  // CHECK-NEXT: safety     : UNSAFE{{$}}
  // CHECK: - could not prove R na[b] and W na[b] independent{{$}}
  // CHECK: rejected   : unproven-dependence, array-dependence{{$}}
  // CHECK: deps       : 14 pair(s), 0 independent{{$}}
  // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
  // CHECK: profitability : SEQUENTIAL{{$}}
  for (int t = 0; t < T; t++) {
    // CHECK: offsets.c:[[#LOOP34:@LINE+16]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP33]]:3, 1 child loop(s){{$}}
    // CHECK: nest ivs   : t, b{{$}}
    // CHECK: accesses   : 2 (2 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: RW U[b] : [b]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 1 pair(s), 1 independent (1 SIV){{$}}
    // CHECK: alias      : 'na' and 'U' can't overlap (incompatible element types){{$}}
    // CHECK: profitability : GPU_OFFLOAD if ((double)(nb) * ((2 + 5 * (((__INTPTR_TYPE__)nb - {{[0-9]+}}) >= 0 ? p05_trips_int(na, 0, ((__INTPTR_TYPE__)nb - 1), 0) / (double)(((__INTPTR_TYPE__)nb - 1) - 0 + 1) : 0.0)) - {{[0-9]+}}) >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 20 B across 2 region(s): na (map(to: na[0:nb]), 4 B/elem), U (map(tofrom: U[0:nb]), 8 B/elem){{$}}
    // CHECK: - map guard: nb >= 1{{$}}
    // CHECK: - data region (line {{[0-9]+}}): not hoisted: a GPU loop's work guard sums a table at run time{{$}}
    // CHECK: - data region (line {{[0-9]+}}): not hoisted: a GPU loop's work guard sums a table at run time{{$}}
    for (int b = 0; b < nb; b++) {
      int n = na[b];
      double s = 0.0;
      // CHECK: offsets.c:[[#LOOP35:@LINE+13]]:7{{$}}
      // CHECK: kind       : VARIABLE_BOUND{{$}}
      // CHECK: trip count : <not statically known>{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP34]]:5, 0 child loop(s), triangular{{$}}
      // CHECK: nest ivs   : t, b, i{{$}}
      // CHECK: accesses   : 0 (0 affine){{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - floating-point reduction on 's' (changes the last bits of the result; enable with -fp-reductions){{$}}
      // CHECK: rejected   : fp-reduction{{$}}
      // CHECK: hint       : rerun with -fp-reductions to get reduction(+: s) (accepts results that differ in the last bits) [fixes fp-reduction]{{$}}
      // CHECK: hints      : applying every hint above makes this loop SAFE{{$}}
      // CHECK: deps       : 0 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int i = M * b; i < M * b + n; i++)
        s += (double)i * 0.5;
      U[b] += s;
    }
    // CHECK: offsets.c:[[#LOOP36:@LINE+17]]:5{{$}}
    // CHECK: kind       : VARIABLE_BOUND{{$}}
    // CHECK: trip count : <not statically known>{{$}}
    // CHECK: nest       : depth 1, parent [[#LOOP33]]:3, 1 child loop(s){{$}}
    // CHECK: nest ivs   : t, b{{$}}
    // CHECK: accesses   : 4 (4 affine){{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: W na[b] : [b]{{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: R na[b] : [b]{{$}}
    // CHECK-NEXT: safety     : SAFE{{$}}
    // CHECK: deps       : 4 pair(s), 4 independent (4 SIV){{$}}
    // CHECK: profitability : GPU_OFFLOAD if (nb >= {{[0-9]+}}){{$}}
    // CHECK: - data/iteration: 8 B across 1 region(s): na (map(tofrom: na[0:nb]), 4 B/elem){{$}}
    // CHECK: - map guard: nb >= 1{{$}}
    // CHECK: - data region (line {{[0-9]+}}): not hoisted: a GPU loop's work guard sums a table at run time{{$}}
    // CHECK: - data region (line {{[0-9]+}}): not hoisted: a GPU loop's work guard sums a table at run time{{$}}
    for (int b = 0; b < nb; b++) {
      double x = (double)na[b];
      // CHECK: offsets.c:[[#LOOP37:@LINE+11]]:7{{$}}
      // CHECK: kind       : CONSTANT_BOUND{{$}}
      // CHECK: trip count : 200{{$}}
      // CHECK: nest       : depth 2, parent [[#LOOP36]]:5, 0 child loop(s){{$}}
      // CHECK: nest ivs   : t, b, k{{$}}
      // CHECK: accesses   : 0 (0 affine){{$}}
      // CHECK-NEXT: safety     : UNSAFE{{$}}
      // CHECK: - loop-carried dependence: 'x' carries a value from one iteration to the next{{$}}
      // CHECK: rejected   : scalar-dependence{{$}}
      // CHECK: deps       : 0 pair(s), 0 independent{{$}}
      // CHECK: profitability : SEQUENTIAL{{$}}
      for (int k = 0; k < 200; k++)
        x = x * 0.75 + 0.1 * (double)k / (x + 1.0);
      na[b] = na[b] == 64 ? 0 : na[b] + 1 + (int)(x * 0.0);
    }
    na[0] = na[0] + 0;
  }
}
