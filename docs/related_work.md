# Related work: where P05 sits

This is the working draft of the paper's related-work section. A citation marked **[verify]** has not
been read in full yet. Only its abstract or metadata has been checked, so nothing below may claim
more about it than its abstract does until it is read. Bibliographic details (venue, pages, authors,
DOI) were checked against the publishers' and authors' records on 2026-12-05; a claim about what a
tool *does* stays [verify] until the paper itself is read.

**Read in full on 2026-12-15:** PIPS/Par4All (IMPACT 2011), Cetus (IEEE Computer 2009), OpenMPC
(PPoPP 2009) and Polly-ACC (ICS 2016); their rows below cite sections. iPat/OMP is paywalled (IEICE)
and stays [verify]. ROSE AutoPar has not been read either.

## The comparison

| Tool | Finds parallelism itself? | Interprocedural safety | GPU offload | Offload decision | Output | Soundness |
|---|---|---|---|---|---|---|
| iPat/OMP (2006) | yes, with programmer interaction | [verify] | no (CPU OpenMP) | n/a | OpenMP source | static, user-confirmed |
| Cetus (Purdue) | yes (Banerjee-Wolfe, privatization, reductions, induction variables) | **no** in the 2009 paper: it misses ammp's loops "mainly because of the function calls within the loops and the absence of interprocedural analyses" (planned as ongoing work) | not in core Cetus. OpenMPC (Lee, Min, Eigenmann, PPoPP 2009, pp. 101–110), built on Cetus, translates existing OpenMP to CUDA: every parallel region with a work-sharing construct becomes a kernel region (§3.2.1); its interprocedural transfer optimizations were "applied manually" (§5) | none (OpenMPC offloads every kernel region) | OpenMP source | static |
| ROSE AutoPar (LLNL) | yes | via semantic annotations | no | n/a | OpenMP source | static |
| Par4All / PIPS | yes | **yes**: summary effects, interprocedural preconditions and convex array regions (Creusillet & Irigoin, IJPP 1996) translated at call sites; regions also give the host/GPU transfers (§3.1-3.4, 4.3) | yes (CUDA/OpenCL) | GPU or not: an asymptotic comparison of a symbolic complexity polynomial with the regions' footprint polynomial, at compile time, run time or both (§4.1, described as possible; whether Par4All implements it is unverified). Not three-way, no measured machine constants | CUDA/OpenCL/OpenMP source | static (abstract interpretation over polyhedra) |
| PPCG (2013) | yes (static-control parts only) | no | yes (CUDA) | none: always maps to GPU | CUDA source | static, polyhedral |
| Polly-ACC (2016) | yes (SCoPs in IR) | no: calls only after an optional inline-simplify cycle (§4.1); each function's SCoPs are mapped separately, a run-time library caching data across them (§5). LTO with heavy inlining is mentioned for lbm only as something that "may be possible" (§6.3) | yes | GPU or the (sequential) host code by a three-layer heuristic: >= 2 loops or >= 40 instructions; a parallel permutable band; >= 10·512² dynamic instructions, checked at run time when bounds are parametric (§4.6). No transfer term, no machine constants | binary, not source | static, polyhedral |
| DiscoPoP | suggests candidates | dynamic (profiling) | not originally; newer versions may [verify] | n/a | hints for the programmer | **unsound** (profile-based) |
| OpenMP Advisor (2023) + data-reuse tool (2020) | **no**: starts from existing kernels | n/a | yes | ML cost model (COMPOFF, MLP), must be trained on the target | OpenMP variants | n/a |
| AutoParLLM / OMPGPT / OMPar (2023–24) | yes | none explicit | mostly CPU pragmas | none | OpenMP source | **no guarantee** (LLM output, validated by tests) |
| **P05 (this work)** | **yes** | **call-site-aware summaries**: a callee's array accesses are substituted with each call's arguments and run through the same dependence tests (recursive or opaque callees make the loop UNKNOWN); cross-file callees imported | **yes (OpenMP target)**, with map sections from the subscripts' ranges and `target data` regions across loops; pointers apart statically or by a run-time check that selects the GPU or the host version | **analytic 3-way GPU/CPU/seq with closed-form run-time guards**, its constants measured by microbenchmarks per machine (M4, T4) | **standard OpenMP source** | **static, conservative**: pointer overlap is proven impossible (distinct objects, element types, `restrict`, all callers visible) or guarded by a run-time overlap check, else the loop is not parallelized |

The P05 row states where the tool stands now, and labels the Phase 1/2 targets as targets. Update the row as each target lands. Never claim a target before it is done.

## The gap P05 fills (one paragraph for the paper)

Tools that *find* parallelism (Cetus, AutoPar, iPat/OMP) target CPU threads; Cetus (2009) has no
interprocedural analysis. The GPU-targeted derivatives such as OpenMPC translate existing OpenMP code
to CUDA, and turn every work-sharing region into a kernel, with no GPU/CPU/sequential decision. Tools that *decide* about offloading (OpenMP Advisor/COMPOFF) assume
the parallel kernel already exists, and they use an ML model whose training mode runs on the target
hardware (per the OpenMP Advisor abstract).
Polyhedral GPU mappers (PPCG, Polly-ACC) are powerful within static-control loop nests, but they reason
about function calls only after inlining (Polly-ACC: an optional inline cycle), and Polly-ACC's offload
test is a fixed work threshold. They emit CUDA or binaries rather than maintainable source.
**PIPS/Par4All is the closest prior work and must be credited plainly:** its convex array regions
(1996) are interprocedural summaries translated at call sites, used both for parallelization and for
GPU transfers, and its paper describes an asymptotic work-versus-footprint offload test. So
call-site-aware summaries are not P05's novelty by themselves. What P05 adds is a measured, per-machine
three-way choice (GPU, CPU threads, sequential) with closed-form run-time guards, run-time overlap
checks that pick the GPU or the host version, output as standard OpenMP `target` offload rather than
CUDA through a custom runtime, and an evaluation against expert OpenMP on applications.
LLM-based parallelizers give no correctness guarantee. P05 combines static, conservative discovery that
reasons across call boundaries with an explainable, analytic decision between GPU, CPU and sequential.
Its output is standard, human-readable OpenMP. Evaluating it against expert hand-written OpenMP on real
applications shows how close that gets.

**Threat to watch:** Cerberus (github.com/wizardwithcodehazard/Cerberus) is a recent, unpublished
student project that does ML-gated OpenMP offload with a dependence check. It is close in spirit. Per its README it uses an XGBoost model rather than an analytic one, and there is
no paper. Whether it does any interprocedural analysis is [verify]: read the code before claiming it doesn't. Cite it if it is published before submission.

## Reading list (priority order)

1. **iPat/OMP.** M. Ishihara, H. Honda, M. Sato. *Development and Implementation of an Interactive
   Parallelization Assistance Tool for OpenMP: iPat/OMP.* IEICE Trans. Inf. & Syst. E89-D(2):399–407,
   2006. doi:10.1093/ietisy/e89-d.2.399. Suggested by J. Badwaik. Read it in full: which dependence
   tests does it use, and does it handle calls?
2. **OpenMP Advisor.** A. Mishra, A. M. Malik, M. Lin, B. Chapman. *OpenMP Advisor: A Compiler Tool
   for Heterogeneous Architectures.* IWOMP 2023, Springer LNCS, doi:10.1007/978-3-031-40744-4_3;
   arXiv:2301.03636. This is the closest work on the
   offload decision.
3. **COMPOFF.** A. Mishra, S. Chheda, C. Soto, A. M. Malik, M. Lin, B. Chapman. *COMPOFF: A Compiler
   Cost model using Machine Learning to predict the Cost of OpenMP Offloading.* IEEE IPDPSW 2022,
   pp. 391–400, doi:10.1109/IPDPSW55747.2022.00074. An MLP trained per GPU; its evaluation is six
   variants of one kernel (Wilson Dslash). No released artifact found, so `eval/decisions/` compares
   against our own learned baseline, labelled as such.
4. **Data transfer and reuse analysis.** Mishra, Malik, Chapman. *Data Transfer and Reuse Analysis
   Tool for GPU-Offloading Using OpenMP.* IWOMP 2020, LNCS 12295, pp. 280–294,
   doi:10.1007/978-3-030-58144-2_18. A Clang tool for programs that already offload with OpenMP: it
   finds data between kernels that needn't be transferred. This is directly relevant to
   P05's data-region hoisting (Phase 2), which must be positioned against it.
5. **Polly-ACC.** T. Grosser, T. Hoefler. *Polly-ACC: Transparent Compilation to Heterogeneous
   Hardware.* ICS 2016. doi:10.1145/2925426.2926286.
6. **PPCG.** S. Verdoolaege et al. *Polyhedral Parallel Code Generation for CUDA.* ACM TACO 9(4):54,
   2013. doi:10.1145/2400682.2400713.
7. **Cetus.** C. Dave, H. Bae, S.-J. Min, S. Lee, R. Eigenmann, S. Midkiff. *Cetus: A Source-to-Source
   Compiler Infrastructure for Multicores.* IEEE Computer 42(12):36–42, 2009.
8. **ROSE AutoPar.** C. Liao, D. Quinlan, J. Willcock, T. Panas. *Semantic-Aware Automatic
   Parallelization of Modern Applications Using High-Level Abstractions.* IJPP, 2010. Also IWOMP 2009.
9. **Par4All / PIPS.** M. Amini, C. Ancourt, F. Coelho, B. Creusillet, S. Guelton, F. Irigoin,
   P. Jouvelot, R. Keryell, P. Villalon. *PIPS Is not (just) Polyhedral Software: Adding GPU Code
   Generation in PIPS.* IMPACT 2011 (with CGO 2011), hal-00744312. PIPS's interprocedural analyses
   generate the host/GPU transfers. Par4All (github.com/Par4All/par4all) is no longer maintained.
   **Read 2026-12-15.** The paper has no performance evaluation (it points to par4all.org); Par4All's
   own results are in Amini et al., *Par4All: From Convex Array Regions to Heterogeneous Computing*,
   IMPACT 2012 (not read). Interprocedural array regions: B. Creusillet, F. Irigoin, *Interprocedural
   Array Region Analyses*, IJPP 24(6):513–546, 1996.
10. **DiscoPoP.** Z. Li, R. Atre, Z. Ul-Huda, A. Jannesari, F. Wolf. *DiscoPoP: A Profiling Tool to
    Identify Parallelization Opportunities.* Tools for High Performance Computing 2014, Springer
    2015, pp. 37–54, doi:10.1007/978-3-319-16012-2_3. Also *Unveiling parallelization
    opportunities in sequential programs*, JSS 2016.
11. **LLM-based parallelizers:**
    - AutoParLLM (Mahmud et al., arXiv:2310.04047)
    - OMPGPT (Chen et al., Euro-Par 2024, doi:10.1007/978-3-031-69577-3_9, arXiv:2401.16445; scored by exact match with the reference pragma)
    - OMPar (Kadosh et al., arXiv:2409.14771, 2024)
    - Learning to Parallelize with OpenMP by Augmented Heterogeneous AST (MLSys 2023)
12. **Background textbook:** R. Allen, K. Kennedy. *Optimizing Compilers for Modern Architectures.*
    Morgan Kaufmann, 2001. Covers the dependence tests used in Phase 1: ZIV/SIV/GCD/Banerjee.

## Comparators in the evaluation

These comparators should be runnable on our hardware:
- **Polly**: `clang -O3 -mllvm -polly -mllvm -polly-parallel`, linked against the OpenMP runtime (`-fopenmp`/`-lomp`), CPU only. Polly-ACC was removed from
  LLVM in March 2023 (commit 19afbfe, review D142580), so no GPU comparator is available from Polly.
- **GCC**: `gcc -O2 -ftree-parallelize-loops=N`, CPU.
- **Expert hand-written OpenMP** that ships with PolyBench-ACC / XSBench / CoMD. This is the main
  yardstick.
- **P05 `-policy naive`**: the ablation baseline.

The LLM tools are measured by `eval/llm_baseline/` (Phase 2.5 item 4): OMPar on a Colab GPU and a
frontier model through its API. Not run: Cetus, Par4All, AutoParLLM and OMPGPT. These are discussed
qualitatively only, and the paper says so.
