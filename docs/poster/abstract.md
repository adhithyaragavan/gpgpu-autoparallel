# ISC 2027 Research Poster: short abstract (250 words max)

Topic area: Programming Environments & System Software (Compilers, Tools, and AI-Assisted Programming)

## Title

Interprocedural Automatic Parallelization of Unmodified C for CPUs and GPUs, with a Calibrated Three-Way Offload Decision

## Abstract

Porting sequential C to CPUs and GPUs with OpenMP still means deciding by hand, loop by loop, whether a
loop can run in parallel and where. Most parallelizers target CPU threads or see calls only through
inlining. Offload advisors assume the parallel kernel already exists. We present P05, a Clang-based
source-to-source tool that does both. Its dependence tests see through calls: each callee's array
accesses are substituted with each call's arguments. Pointer overlap is proven impossible or checked at
run time; otherwise the loop stays sequential. A cost model calibrated per machine by microbenchmarks
chooses GPU offload, CPU threads or sequential execution for each loop, and P05 emits standard OpenMP.
On 30 PolyBench/C kernels on a 10-core Apple M4, P05's output matches sequential bit for bit, at 2.08x
geomean speedup (Polly 2.62x, GCC's auto-parallelizer 0.98x). On a Tesla T4 node: 1.41x, threading every
safe loop 1.20x and offloading it 0.90x; offloading loses up to 77x, but wins by >10% on 9 kernels, a
target for future GPU pricing. On XSBench, P05 parallelizes 4 of the expert's 5 parallel loops, at
0.95-0.99 of expert speed on four of five configurations, and all four need the call-site-aware
summaries. On CoMD it matches 9 of 15 expert loops (whole program, FP reductions enabled). In 53
PolyBench pragma groups it makes no wrong parallelization (Archer race detector, exact outputs); OMPar
is wrong on 36-48% of its groups and gpt-oss-120b on 15%.
