// RUN: %p05 -policy naive -rewrite -o %t.c %s -- %cflags | FileCheck %s
// RUN: FileCheck --check-prefix=CODE %s < %t.c
// RUN: %p05 -policy naive -hoist-checks=off %s -- %cflags | FileCheck --check-prefix=OFF %s
// RUN: %p05 -policy naive -hoist-macros=off %s -- %cflags | FileCheck --check-prefix=NOMACRO %s
// RUN: %p05 -policy naive -gpu-alias-checks=off %s -- %cflags | FileCheck --check-prefix=NOBRANCH %s
//
// Phase 3.3 (-hoist-checks, -hoist-macros): regions over pointers that are
// only checked apart at run time. The region's condition C tests the hulls
// of every such pair apart; each GPU loop in it becomes `{ if (C) { GPU } else
// { host } }`, so when C is false nothing is mapped and every loop runs its
// host version on host data (eval/runtime/hoistchecks_main.c calls each with
// its arrays apart, identical and partly overlapping). Under -policy naive,
// which hoists without pricing.
//
// CHECK: Analyzed {{[0-9]+}} loop(s).
// Before Phase 3.3 (and with -hoist-checks=off) none of these loops joins a
// region: a loop with a run-time overlap check was never a candidate.
// OFF: Analyzed {{[0-9]+}} loop(s).
// OFF-NOT: resident in target data

// 1. A time loop over two pointer parameters that may overlap: one region
// around it, its first test (0 < steps) and the hulls' test in C.
// CHECK: data region (line [[#@LINE+2]]): resident in target data if(n >= 3 && (int)(0) < (steps) && ((__INTPTR_TYPE__)b + {{.*}} <= (__INTPTR_TYPE__)a + {{.*}} || {{.*}})); behind the region's run-time overlap check: if (C) the GPU loop, else its host version
void hc_time(double *a, double *b, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 1; i < n - 1; i++)
      b[i] = 0.5 * (a[i - 1] + a[i + 1]);
    for (int i = 1; i < n - 1; i++)
      a[i] = b[i];
  }
}
// CODE-LABEL: void hc_time(
// CODE-NEXT: #pragma omp target data map(tofrom: b[1:((__INTPTR_TYPE__)n - 2)]) map(tofrom: a[0:n]) if([[C:.*]]){{$}}
// CODE-NEXT: for (int t = 0; t < steps; t++) {
// CODE-NEXT: { if ([[C]]) {
// CODE-NEXT: #pragma omp target teams distribute parallel for map(from: b[1:((__INTPTR_TYPE__)n - 2)]) map(to: a[0:n]){{$}}
// CODE-NEXT: for (int i = 1; i < n - 1; i++)
// CODE-NEXT: b[i] = 0.5 * (a[i - 1] + a[i + 1]);
// CODE-NEXT: } else if (((__INTPTR_TYPE__)b
// CODE-NEXT: #pragma omp parallel for{{$}}
// CODE-NEXT: for (int i = 1; i < n - 1; i++)
// CODE-NEXT: b[i] = 0.5 * (a[i - 1] + a[i + 1]);
// CODE-NEXT: } else {
// CODE-NEXT: for (int i = 1; i < n - 1; i++)
// CODE-NEXT: b[i] = 0.5 * (a[i - 1] + a[i + 1]);
// CODE-NEXT: } }
// CODE-NEXT: { if ([[C]]) {
// CODE-NEXT: #pragma omp target teams distribute parallel for map(from: a[1:((__INTPTR_TYPE__)n - 2)]) map(to: b[1:((__INTPTR_TYPE__)n - 2)]){{$}}

// 2. Two loops in a row: a run of statements, in { }.
// CHECK: data region (line [[#@LINE+2]]): resident in target data if({{.*}}); behind the region's run-time overlap check
void hc_run(double *x, double *y, int n) {
  for (int i = 0; i < n; i++)
    y[i] = x[i] * 2.0;
  for (int i = 0; i < n; i++)
    x[i] = y[i] + 1.0;
}
// CODE-LABEL: void hc_run(
// CODE-NEXT: #pragma omp target data map(tofrom: y[0:n]) map(tofrom: x[0:n]) if([[C2:.*]])
// CODE-NEXT: {
// CODE-NEXT: { if ([[C2]]) {

// 3. Host code between the loops: `target update`s around it, under C.
// CHECK: data region (line [[#@LINE+2]]): resident in target data if({{.*}}); behind the region's run-time overlap check
void hc_host(double *a, double *b, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      b[i] = a[i] + 1.0;
    a[0] = b[0] * 0.5;
    for (int i = 0; i < n; i++)
      a[i] = b[i] * 0.25 + a[i];
  }
}
// CODE-LABEL: void hc_host(
// CODE: #pragma omp target update if([[C3:.*]]) from(b[0:n], a[0:n])
// CODE-NEXT: a[0] = b[0] * 0.5;
// CODE-NEXT: #pragma omp target update if([[C3]]) to(a[0:n])

// 4. A macro bound (-hoist-macros): written as spelled in C.
#define HC_STEPS steps
// CHECK: data region (line [[#@LINE+3]]): resident in target data if(n >= 1 && (int)(0) < (HC_STEPS) && {{.*}}); behind the region's run-time overlap check
// NOMACRO: data region (line [[#@LINE+2]]): not hoisted: the bounds of a loop around a GPU loop can't be written before the region
void hc_macro(double *a, double *b, int n, int steps) {
  for (int t = 0; t < HC_STEPS; t++) {
    for (int i = 0; i < n; i++)
      b[i] = a[i] * 3.0;
    for (int i = 0; i < n; i++)
      a[i] = b[i] - 1.0;
  }
}

// 5. A loop whose text can't be copied (a label): the region fails, since
// the rewriter's fallback (the CPU pragma) would run on resident data.
// CHECK: data region (line [[#@LINE+2]]): not hoisted: its overlap check needs a host copy of line [[#@LINE+3]], but its body has a label, which a copy would define twice
void hc_label(double *a, double *b, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++) {
    here:
      b[i] = a[i] + 2.0;
    }
    for (int i = 0; i < n; i++)
      a[i] = b[i] * 0.5;
  }
}

// 6. Rows of a 2-D array: the hull is in rows (512 B each).
// CHECK: data region (line [[#@LINE+2]]): resident in target data if({{.*}}(__INTPTR_TYPE__)B + 512 * {{.*}}); behind the region's run-time overlap check
void hc_rows(int n, double (*A)[64], double (*B)[64], int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      for (int j = 0; j < 64; j++)
        B[i][j] = A[i][j] * 0.5;
    for (int i = 0; i < n; i++)
      for (int j = 0; j < 64; j++)
        A[i][j] = B[i][j] + 1.0;
  }
}

// 7. Read-only bases that may overlap: tested too (they can't both be
// mapped if their sections partly overlap).
// CHECK: data region (line [[#@LINE+2]]): resident in target data if({{.*}}(__INTPTR_TYPE__)p + {{.*}}(__INTPTR_TYPE__)q + {{.*}}); behind the region's run-time overlap check
void hc_reads(const double *p, const double *q, double *restrict o, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      o[i] = p[i] + q[i];
    for (int i = 0; i < n; i++)
      o[i] = o[i] * q[i];
  }
}

// Review cases (2026-12-05).
// 8. A loop that checks a read-only restrict pair itself (p, q), in a
// region where p is written elsewhere (so restrict alone calls the pair
// apart): the pair is tested on the hulls anyway, so the region is checked
// and q == p runs everything on the host (before: the loop ran on the host
// on its own check while the region held o on the device).
// CHECK: data region (line [[#@LINE+3]]): resident in target data if({{.*}}(__INTPTR_TYPE__)p + {{.*}}(__INTPTR_TYPE__)q + {{.*}}); behind the region's run-time overlap check
void hc_ownpair(double *restrict p, double *restrict q, double *restrict o, int n,
                int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      o[i] = p[i] + q[i] + o[i];
    for (int i = 0; i < n; i++)
      p[i + n] = o[i] * 0.5;
  }
}

// 9. The same pair in a region made checked by another pair (u, w): its
// hulls p[0:2n] and q[..] must not be mapped overlapping (before: illegal
// mapping, abort).
// CHECK: data region (line [[#@LINE+3]]): resident in target data if({{.*}}(__INTPTR_TYPE__)p + {{.*}}(__INTPTR_TYPE__)q + {{.*}}); behind the region's run-time overlap check
void hc_hullpair(double *restrict p, double *restrict q, double *restrict o, double *u,
                 double *w, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      o[i] = p[i + n] + q[i];
    for (int i = 0; i < n; i++)
      p[i] = o[i] * 0.5;
    for (int i = 0; i < n; i++)
      u[i] = w[i] + 1.0;
  }
}

// 10. A macro redefined inside the region: its bound can't be written at
// the region's start (before: the start saw s1, the loops s2).
#define HC_LIM s1
// CHECK: data region (line [[#@LINE+2]]): not hoisted: a macro bound would be written at its start, and a preprocessor line inside it may change the macro
void hc_redef(double *a, double *b, int n, int s1, int s2) {
  for (int t = 0; t < HC_LIM; t++) {
#undef HC_LIM
#define HC_LIM s2
    for (int i = 0; i < n; i++)
      b[i] = a[i] * 0.5 + b[i];
    for (int i = 0; i < n; i++)
      a[i] = b[i] + 1.0;
  }
}

// 11. Host code through a macro: the region isn't emitted (a location in a
// macro), and the loops' branch tests must not name the region's p05_lo
// constants (before: undeclared identifier). The driver compiles it.
#define HC_ZERO(x) x[0] = 0.0
void hc_hostmacro(double *a, double *b, int n, int steps) {
  for (int t = 0; t < steps; t++) {
    for (int i = 0; i < n; i++)
      b[i] = a[i] + a[i + n];
    HC_ZERO(b);
    for (int i = 0; i < n; i++)
      a[i + n] = b[i] * 2.0;
  }
}

// NOBRANCH-NOT: behind the region's run-time overlap check
