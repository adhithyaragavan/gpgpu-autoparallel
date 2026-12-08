// Poster example: the same call shape on both sides of a dependence.
static void axpy1(double *y, const double *x, double a) { y[0] += a * x[0]; }
static void shift1(double *y, double a) { y[1] = a * y[0]; }

void kernel(int n, double a, double *y, const double *x) {
  #pragma omp parallel for if(parallel: (n >= 2048) && ((__INTPTR_TYPE__)y + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)x + 0 || (__INTPTR_TYPE__)x + 8 * (((__INTPTR_TYPE__)n - 1) + 1) <= (__INTPTR_TYPE__)y + 0))
  for (int i = 0; i < n; i++)
    axpy1(&y[i], &x[i], a);
}

void recur(int n, double a, double *y) {
  for (int i = 0; i < n - 1; i++)
    shift1(&y[i], a);
}
