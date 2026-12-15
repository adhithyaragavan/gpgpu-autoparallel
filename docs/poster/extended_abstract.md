# ISC 2027 Research Poster: extended abstract (1000 words max)

Interprocedural Automatic Parallelization of Unmodified C for CPUs and GPUs, with a Calibrated
Three-Way Offload Decision

## 1. Problem

With OpenMP one source runs sequentially, on CPU threads or on a GPU, but for every loop someone must
prove its iterations independent, through its calls, and decide whether offload or threads pay off.
Existing tools cover parts of this:
- Cetus, ROSE AutoPar and (interactively) iPat/OMP find parallel loops for CPU threads.
- Par4All/PIPS analyses calls and describes gating offload on estimated work versus transfers.
- PPCG does not analyse calls; Polly-ACC inlines them, then gates on a work threshold.
- OpenMP Advisor/COMPOFF place existing kernels, with a model trained on the target.
- LLM-based parallelizers give no correctness guarantee.

We ask whether one tool can prove loops parallel across calls, choose GPU, threads or sequential per
loop and machine, and approach expert OpenMP.

## 2. Approach

P05 is a Clang LibTooling tool that rewrites C into standard OpenMP.

**Safety.** Subscripts become affine forms over the nest's counters and symbolic parameters. For each
loop, dependence tests (ZIV, SIV, GCD, Banerjee) decide whether two of its iterations can touch the
same element. Scalars are privatized and integer reductions recognized. FP reductions are
opt-in, as reassociation changes results. Verdicts are SAFE, UNSAFE or UNKNOWN, and only SAFE
loops are rewritten. The analysis assumes C's aliasing and overflow rules.

**Call-site-aware summaries.** For each function, P05 records which offsets of each pointer parameter
and global it reads or writes, as affine functions of the callee's parameters. The summaries are built
bottom-up over the call graph and substituted with each call's arguments. So `update(&a[i])` writing
`p[0]` is tested as a write to `a[i]`. Callees from other input files are
imported, and recursive or unknown callees make the loop UNKNOWN.

**Aliasing.** Pointers are proven apart by distinct objects, element types, `restrict`, or (when all
callers are visible) the arguments every call passes. Otherwise a run-time overlap check joins the
`if()` clause; if neither works, the loop stays sequential.

**Decision.** An analytic model prices sequential, CPU-threaded and GPU execution for each SAFE loop.
It counts work and bytes per iteration, transfer of `map()` sections derived from subscript ranges,
launch and start-up costs, strided column walks and GPU occupancy. Its constants come from
microbenchmarks run once per machine. Trip counts known only at run time become thresholds in
`if(target:)`/`if(parallel:)` clauses. Disjointness known only at run time selects a GPU or host
branch.

## 3. Evaluation

Benchmarks: PolyBench/C 4.2.1 (30 kernels, LARGE), and XSBench and CoMD with their expert OpenMP
pragmas stripped. Machines: an Apple M4 (10 cores, clang 22) and a Kaggle Tesla T4 node (4 vCPUs,
`nvc -mp=gpu`). Outputs are checked against sequential: PolyBench as exact hex floats (except on the T4:
ludcmp 2-5e-9 from `nvc` vectorization, offloaded symm 2e-16), XSBench by its checksum, CoMD's energies to 1e-9.

**Correctness.** On PolyBench kernels (MEDIUM, CPU pragmas), P05 made 0 wrong parallelizations in 53
pragma groups, checked with exact outputs at 2/8/16 threads and the Archer race detector. The learned
parallelizer OMPar was wrong on 48% of its groups (36% with a longer generation limit), and
gpt-oss-120b on 15%, mostly through shared inner counters only Archer exposed. Its zero covers only loops
it proved.

**CPU (M4).** P05's output is bit-identical to sequential on all 30 kernels; Polly's is not on 5.
Geomean speedups at 10 threads (November tool, run with Polly): P05 2.08x, Polly 2.62x, GCC's
auto-parallelizer 0.98x, every SAFE loop parallel 1.37x. P05's choice is within 10% of the better of "sequential" and "every SAFE loop parallel" on 27 of 30
kernels.

**GPU (T4).** In one session, P05 reaches 1.41x over sequential `nvc`, against 1.20x for threading
every SAFE loop and 0.90x for offloading it. P05 uses the GPU only on 2mm and 3mm; most of its gain is
host threads, but chosen ones: threading everything leaves durbin at 0.17x. Offloading everything
loses up to 77x (durbin; heat-3d 0.22x, where P05 gets 2.41x). But it is faster by >10% on 9 kernels,
including 2mm, 3mm and mvt (4.10x vs 1.78x); finding them is the cost model's next step.

**Applications vs experts.** In XSBench, P05 parallelizes 4 of the expert's 5 `parallel for` loops. It
runs at 0.95-0.99 of expert speed on four of five configurations at 4 and 10 threads. The fifth
(0.35-0.52) times the expert's task-parallel sort, outside P05's scope. CoMD is analysed
whole-program. P05 matches 7 of its 15 expert loops with FP reductions enabled (4 without). With them
it reaches 0.89-0.91 of expert speed on Lennard-Jones, but 0.23-0.35 on EAM, whose force loops it
misses.

**Ablations.**
- Replacing the summaries with whole-function side-effect flags loses all four XSBench expert loops.
- Without the rule for objects declared in the loop body, XSBench keeps one, at 0.16-0.34 of expert
  speed.
- With every rule beyond the core tests off, matched expert loops fall from 4 to 0 (XSBench) and 7 to 2 (CoMD).
- Pricing inner loops of unknown trip count as one iteration more than halves the M4 geomean (2.24x
  to 1.05x, current tool).

## 4. Future work

The cost model was developed on PolyBench itself: occupancy, strided walks and symbolic trips were
added after runs exposed errors. Its T4 GPU choices come next, then data-centre GPUs. Coverage is
limited by opaque library callees and indirect subscripts.

## References

Cetus: Dave et al., IEEE Computer 2009. AutoPar: Liao et al., IJPP 2010. iPat/OMP: Ishihara et al.,
IEICE 2006. Par4All/PIPS: Amini et al., IMPACT 2011. PPCG: Verdoolaege et al., TACO 2013. Polly-ACC:
Grosser, Hoefler, ICS 2016. OpenMP Advisor: Mishra et al., IWOMP 2023. COMPOFF: Mishra et al.,
IPDPSW 2022. OMPar: Kadosh et al., arXiv 2024. Archer: Atzeni et al., IPDPS 2016. XSBench: Tramm et al.,
PHYSOR 2014. Polly: Grosser et al., PPL 2012. PolyBench/C: Pouchet, Yuki, 2016. CoMD: ExMatEx.
gpt-oss: OpenAI, arXiv 2025.
