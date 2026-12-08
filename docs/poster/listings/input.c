static void axpy1(double *y, const double *x,
                  double a) { y[0] += a * x[0]; }
static void shift1(double *y, double a)
                  { y[1] = a * y[0]; }

void kernel(int n, double a, double *y,
            const double *x) {
  for (int i = 0; i < n; i++)
    axpy1(&y[i], &x[i], a);  (*\textcolor{pblue}{\bfseries// SAFE}*)
}
void recur(int n, double a, double *y) {
  for (int i = 0; i < n - 1; i++)
    shift1(&y[i], a);        (*\textcolor{porange}{\bfseries// UNSAFE}*)
}
