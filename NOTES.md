# Design Decisions & Scope Log

Running log of real decisions and simplifications, in the order made. This becomes the basis of the
finale writeup — each entry should be a decision plus the reasoning, not just a fact.

## Format for entries

```
### <date> — <short title>
**Decision:** what was decided.
**Reasoning:** why, including what tradeoff was accepted.
**Alternative considered:** what else was possible and why it was rejected (if relevant).
```

---

### Day 0 — Clang LibTooling instead of ROSE

**Decision:** Build on Clang LibTooling rather than the ROSE framework suggested in the original brief.

**Reasoning:** ROSE's main relevant strength — native parsing of programs that already contain
CUDA/OpenMP/UPC syntax — doesn't apply to this project, since the input is plain sequential C/C++ and
the tool *generates* OpenMP directives rather than parsing existing GPU code. ROSE's build setup is a
known, disproportionate time sink, which is an unacceptable risk on a solo, time-boxed build. Clang
LibTooling provides equivalent source-level AST traversal and source-to-source rewriting (via
`RecursiveASTVisitor`/`ASTMatchers` + `Rewriter`), is far better documented, and has a much lower setup
cost.

**Alternative considered:** Sticking with ROSE as specified in the brief. Rejected due to build-time risk
outweighing the (largely inapplicable) CUDA-awareness benefit for this specific input domain.

---

### Day 2 — Constant bounds folded, not literal-matched

**Decision:** A loop counts as `CONSTANT_BOUND` when its bound expression folds via Clang's
`Expr::EvaluateAsInt`, not only when it is a literal `IntegerLiteral` node.

**Reasoning:** `for (int i = 0; i < N; i++)` with `const int N = 512` has a trip count that is
every bit as known at compile time as `i < 512`. Matching only literals would classify it
`VARIABLE_BOUND` and hand the profitability heuristic "trip count unknown" for a loop whose size
we demonstrably know — the heuristic would then decline to offload a 512-iteration loop for no
real reason. `EvaluateAsInt` also picks up `8 * 8`, `sizeof(a)/sizeof(a[0])` and enum constants.
It defaults to `SE_NoSideEffects`, so it will not fold anything that has to run code.

**Alternative considered:** Strict `dyn_cast<IntegerLiteral>`. Simpler to describe, but it
understates what the analysis actually knows.

---

### Day 2 — Classification and trip count are separate facts

**Decision:** `LoopKind` is decided by the *bound* alone; the exact iteration count lives in a
separate `std::optional<int64_t> TripCount` that is only filled when start, bound and step are
all known.

**Reasoning:** They genuinely come apart. `for (int i = start; i < 1000; i++)` has a constant
bound but an unknown trip count. Collapsing the two would force a choice between lying about the
kind and lying about the count. Keeping them separate means consumers must check the optional
rather than infer a number from the kind — slightly more work at each call site, but no wrong
answers.

---

### Day 2 — A call in the bound expression is UNRECOGNIZED, not variable-bound

**Decision:** `for (int i = 0; i < f(n); i++)` is rejected outright rather than treated as a
loop with symbolic bound `f(n)`.

**Reasoning:** The condition is re-evaluated on every iteration. If `f` has side effects or
returns a different value each call, there is no fixed bound to reason about, and the loop may
not even be a counted loop. Recording it as "bound is `f(n)`" would look like ordinary symbolic
information while quietly being unsound.

---

### Day 2 — Per-loop callee recording replaces the Day 0 global call print

**Decision:** Calls are collected per loop body into `LoopInfo::Callees`, and unresolvable
indirect calls set a separate `HasIndirectCall` flag rather than being dropped.

**Reasoning:** The Day 0 visitor printed every `CallExpr` in the file indented as though it sat
inside a loop — in `example.c` the call to `process` at line 20 is at top level but printed as
if nested. That is the wrong data shape to build interprocedural analysis on. Tracking indirect
calls separately matters because an unresolvable callee must *block* parallelization later;
silently dropping it would leave a soundness hole exactly where the analysis is weakest.

**Scope note:** Verifying that the loop body does not reassign the induction variable is *not*
done yet — it is body analysis, deferred to the Week 2 safety pass, and flagged as a TODO in
`src/analysis/LoopInfo.h`. It is a hard prerequisite before any pragma is emitted.

---

### Day 4 — Benchmark set finalized: three demo programs, not just test fixtures

**Decision:** The 2-3 program demo set is `example.c`, `saxpy.c`, `small_update.c`.
`loop_shapes.c`/`loop_unrecognized.c` stay as classifier unit-test fixtures, not
part of the demo set — they exist to exercise loop-shape edge cases, not to tell
an end-to-end story.

**Reasoning:** The three demo programs are deliberately spread across the axis
Week 2's profitability heuristic needs to discriminate on, while keeping the
"call inside the hot loop" shape constant across all three (that's the headline
case a naive intraprocedural parallelizer misses):
- `example.c` — moderate size (1000), the original Day 0 sanity case.
- `saxpy.c` — classic BLAS kernel, large trip count (65536), dense/coalesced
  access. Expected to land clearly GPU-profitable.
- `small_update.c` — trip count 8. Safe to parallelize (pure helper, no
  aliasing), but expected to land NOT profitable — kernel-launch/transfer
  overhead would dwarf the work. Without this case, the profitability heuristic
  has nothing to say no to, and "safe implies offload" would go unfalsified.

**Alternative considered:** Pulling from PolyBench/C or Rodinia. Rejected for
now — hand-written kernels are small enough to fully understand and modify
(needed once codegen and profitability land), and SAXPY is a real, recognizable
kernel rather than a toy, so it doesn't cost the demo credibility.

---

### Day 5-6 — Interprocedural resolution via clang::CallGraph, keyed by FunctionDecl, not by loop

**Decision:** Added `CallResolver` (`src/analysis/CallResolver.h/.cpp`), wrapping
`clang::CallGraph`. It exposes `getDirectCallees(FunctionDecl*)` (one hop, deduplicated) and
`getReachable(FunctionDecl*)` (transitive BFS closure, with `HasOpaqueCallee` and `HasRecursion`
flags). Queried by `FunctionDecl*`, not stored as a new field on `LoopInfo`. Days 5 and 6 were done
together rather than split, since every demo benchmark's loop-body callee (`scale`, `axpy_elem`,
`clamp_unit`) is a leaf — one-hop resolution alone would have produced nothing distinguishable
from the `LoopInfo::Callees` list Day 2 already built, making it unverifiable on its own.

**Reasoning:** "What does function X call" is a fact about X, not about any particular loop —
several loops can share a callee, and once the walk is transitive, several other functions can
reach it too. Keying by `FunctionDecl*` lets one `clang::CallGraph`, built once per translation
unit, answer every query, and mirrors the `LoopKind`/`TripCount` precedent from Day 2: two facts
that are genuinely separate should not be collapsed into one record just because they're usually
asked about together.

**Implementation detail worth recording:** `clang::CallGraph::getOrInsertNode` canonicalizes the
`Decl*` it stores nodes under, but the paired `getNode` lookup does a raw map find with no
canonicalization (confirmed against upstream `clang/lib/Analysis/CallGraph.cpp`). Since
`CallExpr::getDirectCallee()` — what `LoopInfo::Callees` is built from — can return a
non-canonical redeclaration, a naive `CG.getNode(someCallee)` can silently return null for a
function that plainly has calls, indistinguishable from "calls nothing." `CallResolver`
canonicalizes both the query input and every returned callee explicitly.

**Cycle detection is a separate 3-color DFS, not a BFS "already visited" flag.** The original plan
sketch described marking `HasRecursion` whenever the BFS walk re-encountered an already-discovered
function. That is wrong: two independent functions calling a shared helper (a diamond — `a` and
`b` both call `c`, no cycle) revisits `c` the same way a genuine cycle would, so the naive check
would flag ordinary shared helpers as recursive. Caught during the adversarial self-review, not
during initial implementation. Fixed by running a dedicated DFS with three-state coloring
(on-stack / done / unvisited) that only flags an edge back to a function *still on the current
path* — a true back-edge — never a re-visit of a function already fully explored via a different
path.

**Alternative considered:** A `TransitiveCallees` field on `LoopInfo`. Rejected for the same reason
given above — it duplicates data whenever two loops share a callee and gives the Day 6 walker
nowhere natural to live independent of any one loop.

**Scope note:** This layer produces reachability facts only (how many functions, how deep, any
opaque body, any recursion) — no side-effect or safety judgment. That is Week 2 (Days 8-10).
`tests/call_chains.c` was added as a dedicated fixture (2-level chain, 3-level chain, opaque
callee, mutual recursion) since no benchmark in the 3-program demo set exercises more than one
call hop.

---

### Day 8-10 — Safety analysis: tri-state verdict, coarse callee effects, and a strict body-dependence rule

**Decision:** Added `SafetyAnalyzer` (`src/analysis/SafetyAnalysis.h/.cpp`), which turns
`CallResolver`'s reachability facts into a per-loop `SafetyVerdict` (`Safe` / `Unknown` / `Unsafe`,
not a bool). Two independent hazard sources feed it:

1. **Interprocedural** — `FunctionEffects`, computed per function from its own body only and
   memoized: does it write through a pointer parameter, or touch a global/`static`? Folded across
   every callee `LoopInfo::Callees` records and everything `CallResolver::getReachable` says is
   transitively reachable from them, so a global write three call-hops down is caught, not just a
   direct callee's own writes.
2. **Intraprocedural** — the loop body itself: does it reassign its own induction variable, and is
   every array/pointer access in the body (read *or* write) indexed by exactly the induction
   variable? This closes the two TODOs left open in `LoopInfo.h` since Day 2.

**Reasoning — tri-state, not bool:** `Unknown` (opaque callee body, indirect call, recursion, an
unresolvable write target) and `Unsafe` (a hazard actually *found*) block parallelization
identically downstream, so the split costs nothing in soundness — but collapsing them would repeat
the exact mistake `HasIndirectCall` and `HasOpaqueCallee` were already careful not to make:
conflating "cannot see" with "looked and found nothing wrong."

**Reasoning — call-site-independent effects:** a function is flagged for writing through *some*
pointer parameter regardless of which argument any particular call site passed for it. This is what
lets the interprocedural half stay coarse with zero alias analysis between call sites, at the cost of
flagging some genuinely safe calls (see over-approximations below) — a precision-for-soundness trade
in the conservative direction only, matching ROADMAP.md's explicit sanctioning of a coarse
"writes through a pointer arg or touches a global" check over real points-to analysis.

**Reasoning — the body rule requires *every* access, not just writes, to equal the induction
variable:** this is what makes it sound without alias analysis for two references to the *same*
object — element i and element i' of one array can only be the same location when i == i', full
stop, regardless of what else in the program aliases that array. A weaker rule checking only write
targets would miss `y[i] = x[i - 1]` when x and y alias.

**Adversarial review finding (self-run, not a subagent — see below):** that same soundness argument
does *not* extend to two *distinct* pointer/array parameters that might alias each other with a
nonzero shift. Constructed and empirically confirmed:

```c
void alias_shift_hazard(double *a, double *b, int n) {
  for (int i = 0; i < n; i++) a[i] = b[i] + 1.0;   // verifies SAFE
}
```

If a caller ever passes `b == a + 1`, this is `a[i] = a[i+1] + 1.0` in disguise: iteration `k` reads
`a[k+1]`, iteration `k+1` later writes `a[k+1]` — a real cross-iteration RAW hazard, invisible to
this checker because it never reasons about whether two *different* parameters could alias. The
original header comment claimed unconditional soundness; it was wrong and has been corrected to
state the real, unverified assumption this whole layer rests on: distinct pointer/array parameters
don't alias (the same promise C's `restrict` keyword makes explicit, here made implicitly). Verifying
it for real is exactly the points-to analysis ROADMAP.md already scoped out — not fixed, only
honestly documented.

A second finding from the same pass, in the safe direction (a completeness gap, not a soundness
one): any 2D-style access (`m[i][j]`, `a[i*cols+j]`) inside a loop properly nested over `i` then `j`
verifies `UNSAFE` for both loops, because the outer subscript's index is `j` (or an affine
expression), never the bare induction variable of the loop being judged — this layer has no notion
of "belongs to a properly nested inner loop." No 2D loop nest can currently verify SAFE. Not fixed:
none of the three demo benchmarks are 2D, and doing it properly is a real scope increase, not a bug
fix — logged here so it isn't forgotten if a future benchmark needs it.

**Process note:** the background review subagent failed three times in a row on transient
infrastructure errors (a sleep interrupt, then a persistent self-signed-certificate/connectivity
error) before producing any output. Rather than keep retrying a broken channel, the adversarial pass
was done directly — construct hostile snippets by hand, run them through `./build/p05tool`, compare
actual output against hand-derived expected behavior. Both findings above came from that pass, which
is the same standard the Day 5-6 review applied to catch the diamond-vs-cycle bug in `CallResolver`.

**Verification:** all three demo benchmarks (`example.c`, `saxpy.c`, `small_update.c`) verify SAFE,
including their `main()` init loops. `tests/safety_cases.c` — a new fixture, twelve loops covering
every category (safe pure/transitive-pure/body-local-temp; unsafe direct/transitive global write,
pointer-param write, induction-variable reassignment, neighbor access, scatter write, reduction;
unknown opaque callee, unknown indirect call) — matches its expected-verdict comments exactly.
`tests/call_chains.c`'s opaque-callee and mutual-recursion cases land `UNKNOWN`; its two- and
three-level pure chains land `SAFE`. `benchmarks/loop_shapes.c`'s existing `LoopKind` classifications
are unchanged; its one genuinely loop-carried case (`a[i] = a[i + 1]`, reading a neighbor) now
correctly reports `UNSAFE` as new information layered on top, not a regression of the shape check.

**Alternative considered:** a plain `bool IsSafe`. Rejected for the tri-state reasoning above — the
distinction is free to keep and answers "how do you know it's safe?" far better in the finale Q&A
than a verdict that can't tell "checked and it's clean" from "couldn't check."

---

### Day 11-13 — GPU-profitability heuristic: a cost model, not a score

**Decision:** Added `ProfitabilityAnalyzer` (`src/analysis/Profitability.h/.cpp`), which turns a
SAFE loop's shape, data-access, and interprocedural op-count facts into an `OffloadTarget`
(`GpuOffload` / `CpuParallel` / `Sequential` — three-valued for the same reason `SafetyVerdict` is:
"safe but eight iterations" is a real, distinct case from "safe and worth threading", not a
degenerate corner of the binary GPU/CPU split the roadmap originally sketched). The decision is a
roofline-style cost model — `t_seq`, `t_cpu`, `t_gpu` computed from a documented `MachineModel`
struct (launch overhead, PCIe/DRAM/GPU bandwidth, CPU/GPU throughput, core count), target =
argmin — rather than the weighted feature score ROADMAP.md's original wording suggested. The
reported gate cascade (work, transfer, intensity, verdict) is a *rendering* of that same
computation: every threshold printed is derived from `MachineModel`, not a second, independently
hand-picked set of numbers to defend. All six `MachineModel` fields are `llvm::cl::opt` overrides
(`--pcie-bandwidth`, `--gpu-throughput`, etc.), so "is this just tuned to your benchmarks?" is
answered by re-running with different hardware, not by argument — confirmed empirically:
`--pcie-bandwidth=64` (an NVLink-class link) flips `saxpy.c` from `CPU_PARALLEL` to `GPU_OFFLOAD`
on the same loop, same analysis.

**The finding that shaped the plan:** working the model's arithmetic *before* writing benchmarks
around it (the adversarial-review habit applied one step earlier than usual) surfaced that the
default `MachineModel` implies a break-even arithmetic intensity of **~2.85 flop/byte** — the flop
count divided by bytes moved across PCIe, below which the transfer cost always dominates no matter
how large the loop. All three existing demo benchmarks sit 10-50x below that wall:
`example.c`/`process` (0.06), `saxpy.c` (0.08 — despite its own header comment, written in Week 1,
calling it "the headline GPU-profitable case"; SAXPY being memory-bound is a textbook result, not
an artifact of this model, and that comment was wrong and has been corrected). `small_update.c`
never gets the chance to be memory-bound — its trip count of 8 loses to `Sequential` outright.
**No benchmark existing before this pass was GPU-profitable under an honest model.** Two
consequences, both acted on: `benchmarks/compute_heavy.c` was added — a straight-line 40-FMA
helper (80 flops against 16 bytes, 5.0 flop/byte) that clears the wall and verifies an
unconditional `GPU_OFFLOAD` — so Days 14-16's codegen has a real input for its GPU path; and
`saxpy.c`'s role in the demo story flips from "the GPU case" to "the case that proves the tool
doesn't just offload everything safe", which is a *better* fit for the brief's actual success
criterion than the original framing was.

**Reasoning — symbolic bounds get a solved threshold, not a guess or a demotion:** most SAFE loops
in the existing benchmark/fixture set have a parameter bound (`example.c`'s `process`, most of
`safety_cases.c`), so treating "trip count unknown" as an automatic CPU fallback would silently
punish the project's own headline cross-function demo case for having a symbolic bound rather than
for being unprofitable. Instead: because flops(n) and bytes(n) are both proportional to n at a
fixed per-element ratio, whichever term wins each target's `max(compute, memory)` is the same for
every n > 0 — so each side collapses to one linear function of n, and the GPU/CPU crossover has an
exact closed form (`n* = (KernelLaunchUs - ThreadStartUs) / (rate_cpu - rate_gpu)`) rather than
needing a numeric search. Rounded up to a power of two, that becomes `GPU_OFFLOAD if (n >= T)`,
rendered in Week 3 as OpenMP's own `if()` clause — a spec feature, not new machinery.
`tests/profitability_cases.c`'s `gpu_conditional_case` (the same 80-flop kernel as
`compute_heavy.c`, but with a parameter bound) verifies `T = 8192`, solved from `n* ≈ 4966.9`.

**Reasoning — stride needs no gate of its own:** a loop with step `s` touches `T` elements but
*spans* `T·s` of index space, and a `map()` clause covering a strided access has to map the whole
span. Charging `TransferBytes` on the span while `TouchedBytes` (the DRAM-traffic term used for
`t_seq`/`t_cpu`) stays on the true touched count means poor coalescing shows up automatically as
transfer cost the model already prices, with no separate hand-set stride penalty to defend.
`tests/profitability_cases.c`'s `strided_case` (step 16, 65536 touched elements spanning
1,048,576) verifies `CPU_PARALLEL` with the GPU path dominated by a 1.4ms transfer term — 16x the
unstrided cost on the same touched-element count.

**Reasoning — scatter access needs no gate either, for a different reason:** it cannot reach this
pass at all. `SafetyAnalyzer` already requires every array access to be indexed by exactly the
induction variable, so `data[idx[i]]`-style scatter is already `UNSAFE` before profitability runs.
The "access pattern" feature ROADMAP.md's Week 2 note asked for is therefore mostly pre-filtered by
the safety pass; what is left of it here is stride, handled above.

**Reasoning — the interprocedural op count is the genuinely load-bearing half, same shape of
argument as Days 8-10's transitive safety walk:** `example.c`'s loop body is
`data[i] = scale(data[i], factor)` — zero arithmetic operators visible without crossing the call
boundary into `scale`. A profitability pass that stopped at the loop body would price every
call-wrapped kernel at 0 flops/iteration and always decline it, for the wrong reason. `getOpCount`
is memoized per function (mirroring `SafetyAnalyzer::getEffects`) and folded across
`CallResolver::getReachable`'s transitive set the same way `FunctionEffects` is.

**Known limitations, documented rather than hidden (full list in `Profitability.h`):** op counts
are static — a loop or branch inside a callee is counted once, not trip-count times, so
`compute_heavy.c`'s `heavy_elem` had to be written straight-line rather than as a loop, and this is
a real lower-bound risk for any future control-flow-heavy benchmark. All operations are weighted
equally (a divide costs the same as an add). Cache reuse across iterations isn't modelled. Mapped
regions always start at index 0, so a loop over `[1000, 2000)` would map 2000 elements, not 1000 —
none of the current benchmarks have a nonzero start, so this hasn't bitten yet. And the six
`MachineModel` defaults are order-of-magnitude estimates for a generic discrete PCIe GPU, not
measurements of any real device — the CLI overrides are the honest answer to that, not a claim the
defaults are correct.

**Verification:** all four demo benchmarks now report a profitability verdict —
`example.c`/`process` and both `saxpy.c` loops and `small_update.c` all correctly decline GPU
(`CPU_PARALLEL` or `SEQUENTIAL`), `compute_heavy.c`/`heavy_transform` lands unconditional
`GPU_OFFLOAD`. New fixture `tests/profitability_cases.c` (six loops: unconditional `GPU_OFFLOAD`,
conditional `GPU_OFFLOAD if (n >= 8192)`, two `CPU_PARALLEL` cases — low-intensity and strided —
`SEQUENTIAL` at trip 8, and a known-`UNSAFE` loop confirming the safety gate blocks profitability
outright rather than pricing and declining it) matches every expected verdict exactly, numbers
hand-derived before running the tool and confirmed to match to three decimal places. No regression
in `benchmarks/loop_shapes.c`/`loop_unrecognized.c`'s `LoopKind` classifications or
`tests/safety_cases.c`/`tests/call_chains.c`'s `SafetyVerdict`s — all unchanged from Days 8-10.

**Alternative considered:** a weighted 0-1 feature score (trip count, data volume, intensity,
pattern each normalized and summed against a cutoff), the option ROADMAP.md's original wording most
directly suggested. Rejected because the weights would be the least defensible numbers in the
entire project — "why is trip count weighted 0.35?" has no better answer than "it seemed
reasonable" — whereas every number the cost model produces traces back to one of six named,
sourced, overridable machine parameters.

---

### Day 14 — GPU pragma insertion: sibling file, declare target folded in, if(target:) guard

**Decision:** New `src/codegen/OmpRewriter`, wired behind a `-rewrite` flag, acts only on
`Evaluated && GpuOffload` verdicts. It writes to a sibling `<name>.omp.c` rather than in place, and
in the same pass wraps every transitively reachable callee of an offloaded loop in
`#pragma omp declare target` / `end declare target` — pulled forward from Days 15-16's scope. The
guard clause on a conditional verdict is emitted as `if(target: <GuardExpr>)`, not a bare `if(...)`.

**Reasoning:** The map clauses and guard condition are read straight off
`ProfitabilityVerdict::Regions` / `GuardExpr` — no second walk of the loop body, which is exactly
what Days 11-13 built those fields to make possible. Sibling-file output keeps the sequential
baseline diffable per this file's repo-layout convention, and means `-rewrite`'s absence leaves
every existing report byte-identical (verified against all nine benchmark/test inputs). Folding
`declare target` in now — rather than deferring it to Day 15 — means Day 15 starts from an actual
compile attempt instead of a guaranteed failure on the first call inside a target region: a target
construct cannot call a function without a device-side compilation, and `CallResolver::getReachable`
already produces the exact transitive set needed, the same walk `ProfitabilityAnalyzer::getOpCount`
makes. The `target:` modifier on `if` is required rather than stylistic — `target teams distribute
parallel for` is a combined construct where more than one constituent directive accepts `if`, so an
unqualified `if()` is ambiguous about which one it gates. That said, since the guarded construct
runs entirely on the host when the condition is false, this doubles as today's only taste of the
CPU-parallel path, without pre-empting Days 17-18's own pragma for genuinely `CPU_PARALLEL` verdicts.

Four cases are declined and recorded in `RewriteSummary::Skipped` rather than silently skipped or
mishandled, matching how `HasIndirectCall` and `SafetyVerdict::Unknown` are surfaced upstream: a
loop not written in the main file (LoopCollector has no such filter), a loop whose location is a
macro expansion (Rewriter's source-location model doesn't support rewriting there), a loop
lexically nested inside one already annotated (nested `target teams` is invalid OpenMP — untested
by current benchmarks, but free to guard against), and a callee with no main-file definition
(cannot be wrapped, and Day 15 will need another way to make it available to the device build).

**Verification:** all nine benchmark/test inputs produce byte-identical reports with `-rewrite`
omitted. `benchmarks/compute_heavy.c -rewrite` emits exactly the pragma the analysis report already
printed (`map(from: out[0:65536]) map(to: in[0:65536])`) with `heavy_elem` wrapped in
`declare target`. `tests/profitability_cases.c -rewrite` emits both the unconditional case and
`if(target: n >= 8192)` on the parameter-bound case, matching `GPU_OFFLOAD if (n >= 8192)` in the
report exactly; its known-`UNSAFE` loop is correctly left untouched. `saxpy.c`, `example.c`,
`small_update.c`, and `tests/safety_cases.c` all correctly annotate zero loops and write no file.
Both rewritten files pass `clang -fsyntax-only -fopenmp` cleanly.

**Known gap, deferred to Day 15 on purpose:** this machine has `libomp.dylib` (host OpenMP) but no
`libomptarget` and no discrete GPU, so a `-fsyntax-only` host-side parse is the strongest check
available locally — actually linking and running a device binary needs either different hardware or
an explicit "host-fallback build only" scope cut, and that decision belongs to Day 15, not today.

**Alternative considered:** in-place rewriting via `Rewriter::overwriteChangedFiles()`. Rejected —
it destroys the sequential baseline the repo layout is built around keeping alongside the tool's
output, and complicates the exact diff-based verification this pass depends on for correctness.

---

### Day 14 (cont.) — adversarial review of the pragma-insertion commit found eight real bugs; all fixed

**Decision:** Ran an adversarial review agent against the just-committed `OmpRewriter` diff before
calling Day 14 done, per standing practice. It found eight reproducible correctness bugs — two of
them capable of emitting a pragma whose `map()` clause describes the wrong memory region, which
`-fsyntax-only` cannot catch because the C is syntactically valid either way. All eight are fixed
in a follow-up commit; a ninth item (`-rewrite`/`-o` and the nine `MachineModel` flags all hidden
from `--help`) was fixed alongside them since the one-line cause was the same category mismatch.

**The two data-correctness bugs, both in `Profitability.cpp`'s extent computation, not the new
codegen file — the review is what made them observable as wrong emitted code rather than latent:**
- A loop bounded by `<=` (`for (i = 0; i <= 99; i++)`, 100 iterations) mapped only 99 elements —
  the extent text was the bound's literal value, silently one short of the trip count whenever the
  comparison was inclusive. Fixed: `Extent` is bumped by one when `LI.CmpOp == BO_LE`, on both the
  constant- and parameter-bound paths.
- A descending loop (`for (i = N-1; i >= 0; i--)`) mapped `[0:0]` — its "bound" is the *lower*
  limit, not an element count, and the extent model has no representation for that. Rather than
  extend the model under review pressure, `OmpRewriter::rewriteLoop` now declines any loop whose
  `CmpOp` is `BO_GT`/`BO_GE` and records why; reversed-traversal mapping is future work.

**The six codegen-file bugs, all in `OmpRewriter.cpp`:**
- The nested-loop guard used a strict `<` on end locations, so brace-less nesting
  (`for (...) for (...) body;`, where both `ForStmt`s share an end location) went undetected and
  produced invalid doubly-nested `target teams`. Fixed to an inclusive `contains()` test, shared
  now between the lexical-nesting check and the new dynamic-nesting check below.
- The pragma was inserted assuming `for` starts its own line. `if (c) for (...)` and a single-line
  function body both put a `#pragma` mid-line, which does not parse. Fixed with a `startsOwnLine`
  check (walks backward from the loop's `SourceLocation` to the nearest `\n`, failing on any
  non-whitespace) that only prepends a newline when the assumption doesn't hold — the common
  already-own-line case stays exactly as compact as before (verified byte-identical against the
  original `compute_heavy.omp.c`).
- Nothing stopped a function whose *own body contains* an offloaded loop from also being wrapped in
  `declare target` when called from a second offloaded loop — a target region invoked from inside
  another target region, invisible to `-fsyntax-only` because the nesting is dynamic (through a
  call), not lexical. `finalize()` now checks each `declare target` candidate's source range against
  every already-annotated loop's location and declines with a named reason.
- `InsertTextBefore`/`InsertTextAfterToken`'s `bool` returns (true on failure) were ignored at every
  call site. A macro-generated closing brace (`#define ENDF }`) reproduced this concretely: the
  opening `declare target` pragma was inserted, the closing one silently wasn't, and everything to
  EOF ended up inside an unclosed device region. Both declare-target inserts are now pre-validated
  with `Rewriter::isRewritable` before either runs (avoiding a half-applied pair), and the loop
  pragma's own insert is checked and skipped-with-reason on failure rather than assumed to succeed.
- `-o` with more than one input file silently let each translation unit overwrite the last one's
  output while printing a success line for both. `main` now rejects `-o` outright when the tool's
  source path list has more than one entry.
- `PendingDeclareTargets` is a `DenseSet<FunctionDecl*>`, so `finalize()`'s iteration order — and
  therefore the declare-target report lines — depended on pointer values rather than the program.
  Fixed by sorting into source order before processing; verified identical across five consecutive
  runs on a fixture with five declare-target candidates spanning two offloaded loops.

**Verification:** every fix reproduced from a failing case first (kept under
`/private/tmp/.../scratchpad/rev/`, not committed — throwaway fixtures, not benchmarks), then
re-checked passing after the fix, then the full nine-input regression sweep re-run end to end: the
*only* line that changed from the pre-review baseline is the intended `a[0:99]` → `a[0:100]` fix:
identical everywhere else, `compute_heavy.omp.c` regenerates byte-for-byte identical to the original
commit's version, and all four correct-refusal benchmarks still refuse.

**Reasoning for fixing all eight rather than triaging to "good enough for a demo":** every one of
them is silent — wrong output or an invalid file with no diagnostic pointing at the cause, which is
the worst failure mode for something that is about to be handed to an actual OpenMP offload compiler
on Day 15. A loop that gets skipped-with-a-reason is a known gap; a loop that gets a `map(from:
out[0:0])` and compiles clean is a bug someone finds by getting wrong numbers out of a device run,
possibly well into Day 15 or later, with much less signal about where it came from.

<!-- Add new entries below as you build. -->

---

### Days 15-16 — Three-tier verification without a GPU, and instrumenting the benchmarks

**Decision:** Build a three-tier evidence ladder (`scripts/build_and_run.sh` +
`scripts/check_maps.py`) that gets as close as this machine allows to DAY_BY_DAY.md's "compile
rewritten source with your OpenMP offload toolchain, get it to actually build" / "get it running and
producing output" — rather than declaring the day done on `-fsyntax-only` alone, or blocked outright
by the missing device.

**What's actually available on this machine, checked directly, not assumed:** Homebrew LLVM 22.1.8
ships `libomp.dylib` (host OpenMP runtime) but no `libomptarget`; `omp_get_num_devices()` returns 0
at runtime. Both device-arch probes fail explicitly — `nvptx-arch` returns nothing (no NVIDIA GPU),
`amdgpu-arch` reports "No AMD GPU detected". Forcing `--offload-arch=sm_70` fails at "cannot find
libdevice" (no CUDA toolkit installed); with `-nocudalib` it instead fails inside the NVPTX backend
("PTX version 4.2 does not support target 'sm_70'... minimum required PTX version is 6.0" — an
`ptxas`-version mismatch, not a codegen bug); `--offload-arch=gfx90a -nogpulib` crashes inside the
AMDGPU backend on a Mach-O section-specifier error (ROCm's ELF-oriented offloading sections aren't
meaningful on this Mach-O host, unrelated to the tool's own output). So real device execution is
correctly out of reach here, exactly as CLAUDE.md predicted going into Day 15 — but three narrower
checks all turned out to be possible and are what the ladder is built on:

- **Tier 1 (host build & run).** `clang -fopenmp -O2` on a rewritten `.omp.c` links against
  `libomp.dylib` alone and runs — `__kmpc_fork_teams`/`__kmpc_fork_call`/`__kmpc_for_static_init_4`
  are present in `nm`. With no `-fopenmp-targets`, OpenMP's own semantics make the host the initial
  device, so `target teams distribute parallel for` legitimately executes as 1 team × N host threads
  (confirmed via `omp_get_num_teams()`/`omp_get_num_threads()` printed from inside a probe region —
  1 and 10 respectively on this 10-core machine, following `OMP_NUM_THREADS`). This is conformant
  fallback behavior, not a trick.
- **Tier 2 (device codegen).** `-fopenmp-targets=nvptx64-nvidia-cuda --offload-arch=sm_52
  -nocudalib --offload-device-only -S` emits real NVPTX for a rewritten file, without needing a CUDA
  toolkit at all (`-nocudalib` skips only the libdevice math-intrinsics link, not codegen). This
  compiles the *device* side of the target region — the part `-fsyntax-only` never touches.
- **Tier 3 (map-clause verification).** `--offload-host-only -S -emit-llvm` lowers each `map()`
  clause to entries in `@.offload_sizes`/`@.offload_maptypes` — e.g. `compute_heavy.omp.c`'s
  `map(from: out[0:65536]) map(to: in[0:65536])` lowers to `[524288, 8, 524288, 8]` /
  `[0x22, 0x4000, 0x21, 0x4000]`, decoded per `llvm/Frontend/OpenMP/OMPConstants.h` as `from`+
  `TARGET_PARAM`/`ATTACH`/`to`+`TARGET_PARAM`/`ATTACH`, with 524288 = 65536 × 8 bytes exactly.
  `scripts/check_maps.py` automates this decode-and-compare against the pragma text the tool itself
  reported, so the two are checked against each other, not eyeballed.

**What each tier does not prove, stated explicitly because it's the load-bearing caveat:** Tier 1's
host-fallback execution does not exercise `map()` at all — on the host-as-device, map clauses
degenerate to no-ops over already-shared memory, so a completely wrong `map()` clause would still run
and still produce the right answer here. That is exactly why Tier 3 exists as a separate check rather
than being inferred from Tier 1 passing. Tier 2 proves the device side *compiles*, not that a real
device *executes* it correctly. Tier 3 proves what Clang's host-side runtime call will tell a real
offload runtime to move — not that the runtime moves it correctly, or that the values landing at the
device addresses are the right ones. None of the three is a substitute for running on an actual GPU;
that gap is inherited forward, not closed.

**A real, checked assumption that turned out false — declare-target's necessity on this compiler:**
CLAUDE.md's Day 14 entry states "a target region cannot call a function without a device-side
compilation, so without it Day 15 would open on a guaranteed compile failure." I tried to build a
negative control on exactly that claim: stripped `#pragma omp declare target` /
`#pragma omp end declare target` from a copy of `compute_heavy.omp.c` and re-ran Tier 2. It compiled
clean anyway, with `heavy_elem` still present as a device `.func` in the PTX. Pushed further with a
synthetic two-hop case (`heavy_elem` calling a second, also-unmarked `inner_helper`) — same result,
`inner_helper` also present in the device PTX. Homebrew Clang 22.1.8 implicitly promotes any
same-translation-unit function transitively reachable from a `target` region to device compilation,
with no `declare target` pragma required at all, contradicting the assumption as stated for this
specific toolchain version.

This does **not** make the tool's `declare target` wrapping pass wrong or dead code — it's still the
behavior the OpenMP spec requires generally (separate compilation, other compilers/older Clang
versions, indirect reachability the implicit analysis can't see through), and being explicit rather
than relying on one compiler's inference is the more defensible, portable design. But the specific
claim "without it, compilation guaranteed to fail" is now corrected to "without it, compilation is
not guaranteed to fail on Clang 22's implicit target-region analysis, but is not portable and is not
what the standard's separate-compilation model assumes" — and Tier 2's real, demonstrated negative
control turned out to be different from the one first attempted: stripping the pragma *line itself*
(as if a rewriter bug silently dropped an insertion the report claimed happened) does correctly FAIL
Tier 2's entry-count assertion — 0 `.entry __omp_offloading_` symbols in the PTX against the tool's
reported 1 pragma line — which is the assertion that actually has teeth on this toolchain.

**Making the benchmarks runnable at all.** None of the ten `.c` files in `benchmarks/`/`tests/`
contained a single `#include`, `printf`, or use of a computed result before this — `clang -O2 -S
benchmarks/compute_heavy.c` compiled `main` to `mov w0, #0; ret`, since nothing consumed
`heavy_transform`'s output. "Producing output" was structurally impossible. Fixed by adding
`#include <stdio.h>` plus a checksum-and-print to each of the four benchmarks that has a `main()`
(`compute_heavy`, `saxpy`, `example`, `small_update`) — `tests/*.c` stay analyzer-only fixtures with
no `main`, unchanged, since that was never their role.

Checked, not assumed, that this doesn't quietly change the safety/profitability analysis under test:
macOS SDK headers are declaration-only, so `#include <stdio.h>` adds zero loops to any report (only
requires the tool be invoked with `-isysroot $(xcrun --show-sdk-path)` so `stdio.h` resolves). The
checksum loop itself (`for (i) sum += arr[i]`) is a new loop each report gains exactly one of, and it
is correctly flagged `UNSAFE` — `loop-carried dependence: writes to 'sum', which is not declared
inside the loop body` — which is `SafetyAnalysis.h`'s documented reduction over-approximation working
exactly as designed, not a new gap. Verified with a full nine-input regression sweep: the four
untouched `tests/`/other `benchmarks/` fixtures are byte-identical to the Day 14 baseline; the four
instrumented benchmarks differ from baseline by exactly the expected one new `UNSAFE` loop block plus
shifted line numbers, nothing else moved. `benchmarks/compute_heavy.omp.c` was regenerated after the
edit; its pragma text (`map(from: out[0:65536]) map(to: in[0:65536])`) is unchanged — only the
`#include` and the checksum block were added around it.

No timing instrumentation added — deferred to Day 20, once the CPU-fallback path (Days 17-18) exists
to be measured against.

**Alternative considered:** Separate harness files (`benchmarks/harness/<name>_main.c`) instead of
editing the benchmarks in place, keeping the analyzed `.c` files pristine. Rejected: it would require
removing `main()` from each benchmark, which changes the analyzed report anyway (fewer loops, one
fewer function), so it doesn't actually avoid report churn — it just moves where the churn is, while
adding a second file and a second build step per benchmark for no offsetting benefit.

**Adversarial review found and fixed one real bug:** `has_offload` in `build_and_run.sh` was
determined by `[[ -f "$omp_src" ]]` alone. `p05tool --rewrite -o <path>` never deletes or truncates
`<path>` when nothing gets annotated, and `build/bench/` was never cleaned between runs — so a
`.omp.c` left over from an earlier invocation (different machine-model flags tried by hand, an older
commit, a benchmark that used to annotate) would be silently picked up and tested as if it were this
run's output. Reproduced directly: seeded a mismatched `.omp.c` at `build/bench/example.omp.c`
(`example.c` currently annotates zero loops) and confirmed the pre-fix script built and ran it under
`example`'s stage names regardless. Fixed with `rm -f "$omp_src"` immediately before regenerating,
plus deriving `has_offload` from the tool's own `nothing annotated` report text rather than file
presence — so a stale file surviving some other way still can't be mistaken for this run's output.
Re-verified against the same reproduction (file now absent after regenerate; the four-benchmark
sweep and `compute_heavy`'s full-tier pass are otherwise identical to before the fix).

### Days 17-18 — CPU-threaded fallback path: a solved guard, a targeted degrade, and a real verdict bug

**Decision:** Extend `OmpRewriter` to emit `#pragma omp parallel for` for `CPU_PARALLEL` loops, not
just `#pragma omp target teams distribute parallel for` for `GPU_OFFLOAD` ones. Three sub-decisions
made along the way:

1. Close a gap Days 11-13 had left open by design: a symbolic-bound `CPU_PARALLEL` verdict previously
   ended in "trip count is a runtime parameter and assumed not pathologically small" — an honest
   caveat, but an avoidable one. `Profitability.cpp` already solves the GPU-vs-CPU crossover in closed
   form for a symbolic bound; the CPU-vs-sequential crossover is the same algebra against a different
   pair of rates (`t_seq(n) = RateSeq * n`, `t_cpu(n) = RateCpu * n + ThreadStartUs`, solve for `n*`),
   so it costs nothing new to derive and removes a documented weak point. `ProfitabilityVerdict` gained
   `CpuBeatsSeq` (bool, computed for every evaluated loop) and `CpuGuardExpr` (the symbolic-bound
   threshold, mirroring `GuardExpr`), and the rewrite pass renders it as `if(parallel: n >= T)`.
2. Only one of `OmpRewriter`'s three existing GPU declines degrades to the CPU pragma instead of
   emitting nothing: a descending loop. The other two (macro-expansion location, lexically nested
   inside an already-annotated loop) are objections about the rewrite mechanism itself and apply
   identically to `parallel for`. The descending case is different in kind: it's declined specifically
   because `ArrayRegion`'s mapped-region model reads the loop's bound text as an element count, which
   a descending loop's lower limit is not (see Day 14's entry and `Profitability.h`'s `ExtentText`
   comment) — and `parallel for` has no `map()` clause at all, so that specific objection evaporates.
   Degrading is gated on the verdict's own `CpuBeatsSeq`, so a degraded loop is still a target the cost
   model endorses, not just "whatever's left when GPU doesn't work." The substitution is recorded as an
   explicit `Skipped` line (`"degraded to CPU-threaded ... instead of the GPU_OFFLOAD verdict"`), never
   silent — `RewriteSite` gained a `Kind` field so the report and `finalize()` can always tell which
   pragma actually landed at a given site, independent of what the original verdict said.
3. No `private()`/`reduction()` clauses on the CPU pragma. Not an oversight: `SafetyAnalyzer` already
   requires every scalar written in a loop body to be declared fresh inside it, and OpenMP predetermines
   the loop control variable private on its own, so there is no shared-scalar hazard left to clause
   against. A real reduction (`sum += a[i]`) is already `UNSAFE` under the existing body-dependence rule
   and never reaches this pass. Documented in `OmpRewriter.h` rather than left as an unexplained gap.

**A real bug found and fixed while extending this, not introduced by it:** the symbolic-bound branch's
final `else` — reached whenever the GPU rate didn't beat the CPU rate — chose `CPU_PARALLEL`
unconditionally, without ever checking whether host threading beat running the loop sequentially at
all. Every benchmark and fixture in this repo has `RateCpu < RateSeq` under the default machine model
(8 cores, 25% single-core DRAM share), so no verdict anyone had actually seen was wrong — but
`--cpu-cores=1 --single-core-dram-share=1.0` makes `RateCpu == RateSeq`, which both produces a verdict
the model's own numbers don't support *and* would have divided by zero in the new CPU-vs-sequential
crossover. Fixed by computing `CpuBeatsSeq` independently before the final decision and routing to
`SEQUENTIAL`, with a named reason, when it's false. Verified with the negative control the fix was
built for: `p05tool --cpu-cores=1 --single-core-dram-share=1.0 benchmarks/example.c` now reports
`SEQUENTIAL` for the loop that previously reported `CPU_PARALLEL` unconditionally.

**`small_update.c` still emits nothing, and that's correct, not a shortfall.** The Day 15-16 entry's
"Next" line predicted all three CPU-eligible benchmarks would gain pragmas once this landed. Two did
(`example.c`, `saxpy.c`); `small_update.c`'s only `SAFE` loop has trip count 8, and the cost model
correctly rules it `SEQUENTIAL` — no target recovers a 5μs thread-start cost over eight iterations.
Bending that benchmark to force a pragma would erase the one thing it exists to demonstrate (safe and
profitable are different questions), so `scripts/build_and_run.sh`'s SKIP reason for it was corrected
instead of the benchmark: "no parallelizable loop... correctly ruled SEQUENTIAL" rather than "CPU
fallback is Days 17-18."

**`scripts/build_and_run.sh` needed to tell GPU and CPU pragmas apart, not just count them.** Tier 1
(host build & run) doesn't care which pragma kind got a loop there, but Tiers 2-3 (device codegen,
map-clause verification) are meaningless for a `parallel for` with no `map()` clause and no device
offloading entry. The report's `^  line ` lines are split into `gpu_pragmas` (containing `omp target`)
and `cpu_pragmas` (the rest); Tier 1 gates on their sum, Tiers 2-3 gate on `gpu_pragmas` alone with a
SKIP reason naming why CPU pragmas don't apply, rather than the old single `has_offload` flag that
would have made Tier 2's entry-count assertion fail the moment `saxpy.c` gained CPU pragmas but no GPU
ones.

**Result:** `compute_heavy` is an unchanged full-tier PASS (regression check on the GPU path — it also
picked up a second, previously-unannotated `CPU_PARALLEL` loop, the array-init loop in `main`, since
that loop was never `GpuOffload` and so was invisible to Day 14's pass). `example` and `saxpy` go from
full SKIP to a genuine Tier 1 PASS: built, run, and checksum-diffed against the sequential baseline
(bit-identical — every rewritten loop here is element-independent with no reduction, so a mismatch
would have meant a real safety-analysis miss, not a rounding difference). `small_update` SKIPs for the
reason above. Two new fixtures added to `tests/profitability_cases.c`
(`cpu_conditional_case`, `gpu_offload_descending_case`) exercise the symbolic CPU guard and the
degrade path respectively — the descending case was additionally hand-verified end to end (compiled,
run, checksum-diffed against its own sequential form outside the fixture set) before being committed
as a regression fixture, the same discipline Day 14's review applied.

Full nine-input regression sweep (without `--rewrite`) confirmed byte-identical to the pre-Days-17-18
baseline except the new `cpu-vs-seq` reason lines and `if(...)` guards this change adds to existing
`CPU_PARALLEL` verdicts, and the two new fixture cases — no `GPU_OFFLOAD`, `SEQUENTIAL`, or `UNSAFE`
verdict anywhere flipped.

### Days 17-18 (cont.) — adversarial review of the CPU-fallback commit found one real, silent, compile-breaking bug

**Bug:** `LoopAnalysis.cpp` only populates `LoopInfo::BoundText` for `Kind == VariableBound`. A
`ConstantBound` loop with an unknown `TripCount` — a shape `CLAUDE.md` explicitly documents as
expected ("a `CONSTANT_BOUND` loop can still have an unknown trip count (variable start value)") —
reads `BoundText` as an empty string, since there's nothing symbolic about its *bound* to print; what's
unknown is its *start* value (e.g. `for (int i = start; i < 8192; i++)` with `start` a parameter), and
`LoopInfo` never captured that expression's source text. Both `Profitability.cpp`'s symbolic branch
(pre-existing `GuardExpr`, and this commit's new `CpuGuardExpr`) built guard text as
`LI.BoundText + " >= " + T` with no check that `BoundText` was actually populated, producing
`if(target:  >= 8192)` or `if(parallel:  >= 512)` — text Clang correctly rejects with `error: expected
expression`, pointing at the empty left operand.

This defect predates Days 17-18 (the GPU `GuardExpr` path was already exposed to it), but had **zero
prior blast radius**: no existing benchmark or fixture has a symbolic-start loop, so it never fired.
Days 17-18's new code opened two *new* paths into it — `CpuGuardExpr` on a direct `CPU_PARALLEL`
verdict, and, more importantly, the new descending-loop degrade: every descending loop was previously
declined outright by `OmpRewriter` regardless of this defect, so a descending symbolic-start loop had
literally never reached codegen before; the new degrade path is what turned a latent, un-triggerable
bug into one that actually wrote a broken `.omp.c` file and reported success while doing it.

**Caught by:** the adversarial-review subagent this repo's working conventions call for after any
non-trivial implementation — it re-derived the crossover algebra by hand, then built a synthetic
descending/symbolic-start input specifically to probe the interaction between the new degrade path and
the pre-existing `BoundText` handling, compiled the tool's own output, and got a real compiler error.
Exactly the kind of thing a `-fsyntax-only` check on the *tool itself* can't catch, since the bug is in
what the tool writes, not in the tool's own source.

**Fix:** rather than reconstruct the missing trip-count expression textually (`(8192) - start`) — a
real fix, but one that requires capturing the start expression's source text in `LoopInfo` and handling
`CmpOp`/off-by-one correctly for a formula that mixes a symbolic start with a constant bound, which is
more surface than this bug warrants fixing under right now — `ProfitabilityAnalyzer::analyzeLoop` now
declines to price a loop any further once it's established there's no printable trip-count expression to
guard on (`!TripCount && Kind != VariableBound`, checked once, ahead of both branches that would
otherwise build guard text from it). Matches the tri-state philosophy already used elsewhere in this
codebase — `SafetyAnalyzer` returns `Unknown` rather than guess when it "cannot see this far"; this loop
returns `SEQUENTIAL` with a named reason rather than fabricate a guard neither branch can actually
render. The ops/byte facts already computed by that point (they don't depend on `Start`) stay in the
report; only the trip-count-dependent decision is declined.

**Verified:** the exact failing repro (`for (int i = start; i >= 0; i--)` calling a high-intensity
kernel, `start` a parameter) now reports `SEQUENTIAL` with the new reason and emits no pragma at all,
for both the descending/CPU-degrade path and the pre-existing ascending/GPU-guard path tried against the
same underlying defect. A permanent regression fixture,
`tests/profitability_cases.c`'s `unguardable_bound_case`, pins this. Full nine-input regression sweep
confirmed byte-identical classification to before the fix on every existing benchmark and fixture — the
defect had no prior exposure, so nothing else could have moved. `scripts/build_and_run.sh`'s full ladder
re-run clean after the fix.

### Day 19 — Exact per-element output comparison, replacing the checksum as the authoritative check

**Decision:** `scripts/build_and_run.sh`'s `tier1-diff` stage only ever diffed each benchmark's
printed stdout, which is a single scalar: `sum += arr[i]` over the whole output array, printed as
`printf("%.12e")`. That's a real check, but a weak one — a plain additive sum cannot distinguish a
correct run from one with a swapped element pair, a permutation, or a pair of compensating errors
(`+δ` at index `i`, `-δ` at index `j`); all three leave the sum unchanged. This matters most for the
two 65536-element benchmarks (`saxpy.c`, `compute_heavy.c`), where a subtle per-element bug is far
more plausible to hide behind an unchanged sum than in `small_update.c`'s 8-element case. Added a
genuine per-element comparison (`scripts/compare_outputs.py`) and a new `tier1-exact` stage that
runs it, kept `tier1-diff` alongside it (demoted to a coarse smoke check in the script's header
comment, not removed — it's cheap, exercises a different code path, and Days 15-18's NOTES.md
entries already cite "checksums matched" as part of the recorded evidence chain).

**How the benchmarks dump their output, and why this specific mechanism:** each benchmark's `main()`
now optionally writes its raw output array (`fwrite`, no formatting) to a path given as `argv[1]`.
Two constraints shaped this over the more obvious alternatives:

1. It must not perturb what the tool has already verified about these files. `LoopCollector`
   (`src/analysis/LoopAnalysis.h:24-35`) only overrides `VisitForStmt`, and never looks at a
   `CallExpr` outside a loop body — so a single `fwrite` call placed after every existing `for` loop
   in a benchmark is structurally invisible to the loop finder and everything downstream of it
   (safety, profitability). It cannot become a new candidate loop in the tool's report, which is a
   *stronger* inertness guarantee than Days 15-16's checksum loop, which did add a new (correctly
   `UNSAFE`) loop to every benchmark's report. A per-element `fprintf` dump was considered and
   rejected on ordinary engineering grounds — it needs either a new `for` loop (a direct violation)
   or one unrolled call per element, which is absurd at 65536 elements; raw `fwrite` of the array's
   own memory is the only "single call, no loop" mechanism that captures the whole array, and since
   both binaries run on the same machine there's no endianness/format concern to handle.
2. The trigger mechanism went through one real revision during implementation: an env var
   (`P05_DUMP_PATH`, read via `getenv`) was the original plan, gated behind a new
   `#include <stdlib.h>` next to the existing `<stdio.h>`. That fails the actual bar this change was
   held to — a before/after diff of the tool's own `--rewrite` report on each benchmark had to be
   *empty*, not "the same modulo shifted line numbers" — because inserting any new line above the
   analyzed loops shifts every subsequent loop's reported `line:col` by one, even though nothing about
   loop classification changed. Caught immediately by actually running that diff (not assumed) before
   moving on. Fixed by switching to a CLI argument instead: `fopen`/`fwrite`/`fclose` are already
   declared via each benchmark's existing `<stdio.h>` include, so the only change needed was editing
   `int main()` to `int main(int argc, char **argv)` **in place** on its existing line — no line
   insertion anywhere above the loops, hence a genuinely empty report diff. `getenv`/env-var-gating was
   also considered as a fix (via a local `extern char *getenv(const char *);` declaration to avoid the
   `<stdlib.h>` include) but rejected as needlessly hacky next to the argv approach, which is more
   idiomatic C and reads naturally as "pass a dump path as an optional argument."

**Why exact/bit-identical comparison, not a tolerance:** every rewritten loop in this benchmark set
is element-independent (a map, no reduction), and the pre-existing checksum-based `tier1-diff` had
already shown bit-identical results for every runnable benchmark. There's no known legitimate source
of floating-point nondeterminism between the `-O2` and `-O2 -fopenmp` builds here (no FMA-contraction
or reduction-ordering difference applies to a loop with no cross-iteration accumulation) to tolerate.
If a real mismatch ever shows up, that's new information to investigate, not something to
pre-emptively paper over with a tolerance chosen without evidence.

**Why Python (`compare_outputs.py`) over `cmp`:** `cmp -l` reports byte offsets in octal, not an
element index or the actual mismatched values — useless for debugging a real failure, which the task
explicitly needs (first differing index, both values). Python3 is already a `build_and_run.sh`
dependency via `scripts/check_maps.py` (Tier 3), so this adds no new toolchain dependency. Comparison
uses `struct.pack(...) != struct.pack(...)` rather than `==`, so `NaN`/`-0.0` compare bit-for-bit
rather than by IEEE-754 comparison semantics (`NaN != NaN`, `-0.0 == 0.0`), which would silently
under- or over-report a mismatch for either value if it ever occurred.

**Verified, not assumed:** before/after `p05tool` report diff on all four benchmark `.c` files
(`example`, `saxpy`, `small_update`, `compute_heavy`) confirmed byte-for-byte empty after the argv
fix, and a full regression run (no `--rewrite`) across every `benchmarks/`+`tests/` input confirmed
no verdict anywhere moved. `compare_outputs.py` was sanity-checked directly against a deliberately
corrupted dump (a single flipped double) before being wired into the script, to confirm it actually
reports FAIL with the correct index/values rather than passing everything by construction.

**Result:** `scripts/build_and_run.sh`'s full ladder, re-run end to end: `tier1-exact` PASSes for
`example` (1000/1000 doubles exact), `saxpy` (65536/65536), and `compute_heavy` (65536/65536) — the
two large benchmarks are exactly the ones this check adds genuinely new evidence for, since a
checksum collision was only ever plausible at that size. `small_update` still has no `.omp` binary
(unchanged fact from Days 17-18: its only `SAFE` loop is trip-count 8, correctly ruled `SEQUENTIAL`),
so `tier1-exact` SKIPs for it with the same reason `tier1-omp` already gave — brought into line with
the script's own stated philosophy ("every unavailable check prints an explicit SKIP with a reason"),
which `tier1-diff`/the new `tier1-exact` weren't actually following for that branch before this
change. No real correctness bug was found in the *analyzed pipeline* — expected, given the prior
bit-identical checksums and the element-independent loop shapes, but this had to be run for real to
say so, per CLAUDE.md's own "fix correctness bugs here, this is non-negotiable."

### Day 19 (cont.) — adversarial review of the validation-tooling commit found one real bug, in the harness itself

**Bug:** `scripts/build_and_run.sh`'s new `tier1-exact` block ran `"$seq_bin"`/`"$omp_bin"` with a dump
path as their sole argument but never checked either invocation's exit status, and — unlike `$omp_src`
a few lines above it (`rm -f "$omp_src"`, with a comment explaining exactly this class of problem for
that file) — never removed a pre-existing `.seq.dump`/`.omp.dump` before running them. So a binary that
crashes or otherwise fails to write its dump on a given run leaves the *previous* run's (valid) dump
file sitting at the same path, and `compare_outputs.py` would then silently compare that stale file
against the other binary's fresh output and report `PASS`, never noticing the current run produced
nothing at all.

**Caught by:** the adversarial-review subagent this repo's working conventions call for after any
non-trivial implementation (same practice as Day 14 and Days 17-18). It reproduced the failure
concretely rather than reasoning about it in the abstract: ran the full ladder once to populate a real
`compute_heavy.omp.dump`, then substituted a fake binary that exits 139 (simulating a crash) in place
of `omp_bin` and re-ran the script's exact `tier1-exact` logic — the stale dump from the earlier good
run was compared against the sequential output and reported `PASS: 65536 doubles match exactly`, even
though the "current" OpenMP run produced nothing.

**Why this had no prior analogue to warn from:** the exact `rm -f "$omp_src"` pattern this bug
recreates was already fixed once in this file, for a different file, during Days 15-16 (see that
entry above) — but the fix wasn't generalized into a rule ("always clear a stage's output path before
regenerating it, don't rely on it being absent") at the time, so the same shape of bug reappeared here
when a second stage was added that also writes to a path across runs.

**Fix:** `rm -f "$OUTDIR/$name.seq.dump" "$OUTDIR/$name.omp.dump"` immediately before both invocations
(mirroring the existing `$omp_src` pattern directly), plus capturing each binary's exit status
explicitly and recording a named `tier1-exact` `FAIL` ("dump run failed -- seq exit N, omp exit M")
ahead of ever invoking `compare_outputs.py` when either is nonzero, rather than only relying on
`compare_outputs.py`'s wrong-byte-length check to eventually notice a missing dump (that fallback also
works, from a clean `$OUTDIR`, but produces a confusing Python traceback instead of a clear message,
and doesn't fire at all against a stale file from a dirty `$OUTDIR` — which is exactly the failure mode
that made this bug possible).

**Verified:** re-ran the same reproduction (fake-crash `omp_bin` against a pre-existing valid dump)
against the fixed script logic directly — now correctly reports `tier1-exact FAIL (dump run failed --
seq exit 0, omp exit 139)` instead of a false `PASS`. Full ladder re-run clean afterward (all four
benchmarks, same PASS/SKIP pattern as before the fix — the fix only changes behavior on a failure path
that the normal run never exercises).

### Day 20 — Real wall-clock timing, sequential vs. gated-policy, measured against the model's own predictions

**What was added:** each benchmark's `main()` now brackets its one headline call — the call that
enters the loop crossing a function boundary (`process`/`saxpy`/`normalize`/`heavy_transform`) — with
`clock_gettime(CLOCK_MONOTONIC, ...)` and prints `TIMING <name> <us>` to stderr. `scripts/
build_and_run.sh` gained a `measure_timing_us()` helper that runs a built binary `TIMING_ITERS`
(default 7) times, discards stdout, parses the stderr TIMING line each time, and reports the **min**
across runs — the standard way to see past scheduler-jitter noise at microsecond scale without
touching the benchmark's own logic (each repeat is a fresh process, so there's no in-process
re-application of a non-idempotent transform like `clamp_unit` to worry about, unlike repeating the
call *within* one run would create). New `timing-seq`/`timing-omp`/`timing-speedup` stages record the
result per benchmark, `timing-omp` correctly `SKIP`s for `small_update` (no `.omp` binary exists for
it, same fact as every other Day-19-era `SKIP` there).

**Design decision, and a course-correction caught before it shipped (same practice as Day 19's
getenv→argv pivot):** the first approach tried was `-include time.h` as an extra clang arg (fed to
`p05tool`'s own parse and to every build in `build_and_run.sh`) rather than editing any benchmark's
`#include` list — this would have kept every analyzed loop's `line:col` in the report byte-for-byte
unchanged, the same bar Day 19 held itself to. It worked mechanically (verified: `p05tool --rewrite`,
the host `-O2`/`-O2 -fopenmp` builds, all succeeded with it). But it was rejected anyway, for a reason
the line-count bar doesn't capture: it makes the benchmark **not standalone-compilable** — running
`clang benchmarks/saxpy.c` directly, without the special flag, now fails with `undeclared identifier
'CLOCK_MONOTONIC'` (confirmed directly, and independently by the editor's own diagnostics flagging
exactly that on the instrumented file). Every benchmark this project claims to run on is supposed to
be "unmodified, ordinary sequential C" — a benchmark that only compiles with a project-specific flag
quietly contradicts that framing, and would confuse anyone (a judge included) who compiled it by hand.
Switched to a real `#include <time.h>` at the top of each file instead, accepting the consequence:
every loop's reported `line:col` shifts by a uniform **+1** in that file (the include is the first
new line, nothing else moves). Verified this is genuinely benign, not assumed: a before/after
`p05tool` report diff on all four benchmarks shows *only* the line-number lines changing (always by
exactly +1, always consistently) — every verdict, pragma, reason string, and byte of report text
otherwise identical. The bar this change is held to is therefore "verdicts unchanged," not "line
numbers unchanged" — a deliberate, narrower redefinition of Day 19's bar for this specific case,
not an abandonment of it.

**Mandatory fix alongside this, not optional polish:** `build_and_run.sh`'s existing `tier1-seq`/
`tier1-omp` run lines merged stdout+stderr (`2>&1`) into the files `tier1-diff` compares. Once the
binaries print a TIMING line to stderr on every invocation, that merge would make `tier1-diff` FAIL
permanently, on every run, regardless of correctness (the omp binary's measured microseconds always
differ from the seq binary's). Changed both to `2>/dev/null` — the checksum-comparison run was never
meant to carry timing data anyway; `measure_timing_us`'s own dedicated repeat-loop invocations are
where timing is actually captured, separately.

**Measured, not modelled — the actual numbers (median of 3 confirmation runs, each already a min of
7):**

| benchmark | measured seq | measured omp (gated policy) | speedup | modelled t_seq | modelled t_cpu | modelled t_gpu |
|---|---|---|---|---|---|---|
| example (n=1000, guarded) | ~0us | ~220us | n/a (see below) | guard-only | — | — |
| saxpy | ~12us | ~31us | **0.4x — slower** | 314.573us | 83.643us | 143.319us |
| small_update | ~0us | no `.omp` binary | n/a | 0.026us | 5.006us | 10.011us |
| compute_heavy | ~215us | ~82us | **2.6x — faster** | 1310.720us | 168.840us | 107.867us |

Three things the raw table doesn't say on its own, each checked against the actual report/build
output rather than assumed:

1. **`example`'s ~220us is not thread-dispatch cost — it's OpenMP runtime cold start.** `process`'s
   pragma is guarded (`if(parallel: n >= 4096)`), and the call site here passes `n=1000`, below the
   threshold: the guard correctly keeps this loop's execution serial at runtime, exactly as designed.
   The measured ~220us instead reflects that this is the *only* OpenMP construct anywhere in
   `example.omp.c` (1 CPU-threaded pragma, confirmed from the report) — so it's the first (and only)
   time this process ever touches libomp, paying that library's one-time thread-pool/runtime setup
   cost once, at that call, regardless of the guard. This is a genuine measurement of a real cost
   this project's cost model has no term for at all (`MachineModel::ThreadStartUs` prices *entering a
   parallel region*, not *initializing the runtime for the first time in the process*) — worth stating
   plainly rather than reading it as "the guard didn't help": it did exactly what it was supposed to
   (kept 1000 elements off a thread team), and this number would not reappear on a second call in the
   same process.

2. **`saxpy`'s CPU-threaded pragma measures genuinely slower than sequential, contradicting the
   model's own prediction that it should win (`t_cpu=83.643us < t_seq=314.573us`).** Unlike `example`,
   `saxpy.omp.c` has *two* pragmas (the array-init loop in `main()` and the bracketed `saxpy()` call),
   so by the time the bracketed call runs, libomp is already warm (the init loop's own pragma paid
   that cost moments earlier in the same process) — this is measuring steady-state per-region dispatch
   overhead, not cold start, and it's still ~2.5x slower than running the 65536-iteration loop
   sequentially. At 2 flops/iteration and only 24 bytes touched per iteration, the actual work is
   trivial enough that thread-team wake/distribute/join overhead dominates outright — real evidence
   that `MachineModel::ThreadStartUs = 5.0` us understates real per-region overhead on this machine by
   roughly an order of magnitude for a region this cheap, not just at the margin. This is the single
   most important finding of the day: the model's *decision* (CPU_PARALLEL) is not confirmed by
   measurement here — it's contradicted. Nothing in this pass changes the model (out of scope,
   confirmed with the user — recalibrating ~9 parameters off 3-4 data points is not defensible), but
   the disagreement itself is now real, checked evidence, not a guess, and belongs in the finale
   write-up as an honest known limitation rather than something to paper over.

3. **`compute_heavy`'s ~82us omp measurement is not a GPU number and must not be compared to the
   model's `t_gpu`.** `build_and_run.sh`'s Tier 1 builds `omp_bin` with plain `-fopenmp` (no
   `-fopenmp-targets=nvptx64-nvidia-cuda` — confirmed by reading that build line directly), so the
   `target teams distribute parallel for` region runs on "the host device" per the OpenMP spec:
   genuinely multi-threaded, but the `map()` clauses' data motion is a no-op on the host, so none of
   the modelled `GpuTransferUs` (~87 of the modelled 107.867us `t_gpu`) is actually paid here. The
   honest comparison is against the model's `t_cpu` (168.840us) — and the measured ~82us beats even
   that, meaning real vectorized/threaded execution of this compute-bound kernel outperforms the
   model's own CPU estimate by roughly 2x. Read together with finding 2, this says something coherent
   about the model as a whole: its *decisions* (which target wins) are not obviously wrong — the
   compute-bound loop really is the one that benefits from parallelism, exactly as `GPU_OFFLOAD`
   claims — but its *absolute magnitudes* are order-of-magnitude estimates exactly as
   `Profitability.h`'s own header comment already says ("not measurements of any particular
   machine"), and this is the first time that gap has actually been measured and quantified rather
   than just disclaimed.

**`small_update`'s ~0us seq measurement** is expected, not a harness bug: the model's own `t_seq`
estimate for this loop is 0.026us (26 nanoseconds) — below `clock_gettime`'s practically observable
resolution on this machine at the `%.3f`-microsecond precision printed here. This is itself the
correct data point: the cost model declined to parallelize an 8-element loop, and real measurement
confirms there's essentially nothing there to parallelize.

**Verified, not assumed:** full ladder (`scripts/build_and_run.sh`) re-run five times back to back
across this change — the *qualitative* result is stable every time (`saxpy`'s omp path is always
slower than seq, `compute_heavy`'s is always ~2.5-3x faster, `example`'s guard always keeps it near
`tier1-seq`'s own time floor), and `saxpy`/`compute_heavy` land within a few microseconds run to run
(the table above reports the median of three of those runs). `example`'s ~200-270us cold-start number
carries wider absolute variance (system-dependent OS-thread/runtime-init noise), which is itself
consistent with what finding 1 above claims it's actually measuring — a one-time setup cost, not a
steady-state one. Every pre-existing PASS/SKIP unchanged from before this change, no new FAILs
anywhere. Before/after `p05tool --rewrite` report diff on all four benchmarks confirmed the only
differences are the uniform `+1` line-number shift described above — no verdict, pragma, or reason
string moved.

**Adversarial review of this commit** (same practice as Days 14, 17-18, and 19) found one real bug in
`measure_timing_us`'s first version, in its exit-status check rather than in the benchmarks
themselves: it read `$bin`'s exit code back out of `${PIPESTATUS[0]:-$?}` after
`us=$("$bin" 2>&1 >/dev/null | grep ... | awk ...)` — but with `set -o pipefail` and three pipeline
stages, that only ever reports the *rightmost* non-zero exit code among them, not `$bin`'s specifically.
Reproduced concretely: a fake binary built to `exit(139)` with no stdout/stderr output at all (no
TIMING line) still correctly triggered the hard-fail (so this was never a silent-pass bug, unlike both
of Day 19's), but reported `"exited 1"` — that's `grep`'s own "no match found" exit code, not the
binary's real 139, because `grep` matching nothing was the rightmost non-zero stage once the crash
happened before any output was written. Fixed by running `$bin` directly (not through a pipe) with its
stderr captured to a temp file, checking `$?` straight from that invocation, then separately grepping
the temp file for the TIMING line — removes the pipefail ambiguity entirely, and each failure mode now
gets its own accurate message. Verified against the same fake-crash binary: now correctly reports
`"exited 139"`. The min-of-N tracking logic (a small `awk -v a=... -v b=... 'BEGIN{exit !(a<b)}'`
comparison per iteration) was checked separately against a fixed, non-noisy input sequence
(`11 10 12 9 15 → 9`) to confirm it actually tracks a minimum rather than trusting real (noisy) binary
timings to happen to exercise every branch.

**Explicitly out of scope for this pass (confirmed with the user before starting):** no change to
`ProfitabilityAnalyzer`/`MachineModel`'s constants or decision logic. This adds *measured evidence
alongside* the model, it does not recalibrate the model from it — three data points is not enough to
responsibly refit nine parameters, and `DAY_BY_DAY.md`'s Day 20 line asks to "measure timing... record
real numbers," not rebuild the cost model.

Next: Day 21 (if time allows, per `DAY_BY_DAY.md` — not started) — a naive "offload everything safe"
comparison, for a three-way story (baseline vs. naive vs. gated policy) rather than today's two-way
one. Not designed yet; would need its own decision about what "naive" means concretely for this tool
(e.g. GPU target for every SAFE loop regardless of the profitability verdict) before it could be
measured the same way today's numbers were.

---

### Day 21 — the naive "offload everything safe" comparison, three-way instead of two

**Decision: what "naive" means for this tool.** Every loop the *safety* pass cleared
(`SafetyVerdict::Safe`) is GPU-offloaded unconditionally — `#pragma omp target teams
distribute parallel for` + `map()` clauses, with the runtime `if(target:)`/
`if(parallel:)` guards dropped, because a guard is itself a profitability judgement
naive is defined to skip making. `ProfitabilityAnalyzer` gained a `Policy` enum
(`Gated`/`Naive`, `Profitability.h`) and a `-policy` flag; the analyzer's old
`analyzeLoop` body was renamed `priceLoop` (unchanged) and a new `analyzeLoop` runs
`priceLoop` then `applyPolicy`. Under `Naive`, `applyPolicy` overrides `V.Target` to
`GpuOffload` and clears `GuardExpr`/`CpuGuardExpr` — but only *after* `priceLoop` has
already computed the full gated cascade, so the report always shows both the
cost-model verdict it's overriding and the override itself, not just the naive
outcome. `Policy` defaults to `Gated`, threaded through the same
factory→action→consumer chain `MachineModel` already uses, so every call site
without `-policy` — every run before today — is unaffected.

Two things naive still respects, both correctness limits rather than profitability
opinions: the safety gate (`!V.Evaluated` returns immediately — an UNSAFE or UNKNOWN
loop is never forced) and loops with no printable `map()` extent (the
`ConstantBound`-with-unknown-start case documented in the Days 15-16 entry — nothing
valid to write, so naive declines exactly like gated does, with a named reason).
`OmpRewriter` needed zero changes: it consumes only a `ProfitabilityVerdict`, and a
naive verdict is shaped exactly like a gated one. `CpuBeatsSeq` is deliberately left
as `priceLoop` computed it — `OmpRewriter.cpp` consults it independently (e.g.
whether a descending GPU loop may degrade to a CPU pragma), and forcing it true under
naive would let this pass emit a pragma the cost model itself contradicts, exactly
the invariant the gated path already enforces.

**Harness:** `scripts/build_and_run.sh` gained a second loop over `BENCHMARKS`,
run only after the existing gated ladder finishes for every benchmark, so it cannot
shift a pre-existing gated PASS/SKIP line. New stages: `naive-regenerate`
(`p05tool --rewrite --policy=naive`), `naive-build` (`-O2 -fopenmp`, same flags as
the gated `tier1-omp` build), `naive-exact` (per-element vs. the sequential dump,
same rm-first/exit-status-checked-before-compare discipline Day 19's adversarial
review established for `tier1-exact`), `timing-naive`, and `policy-compare` (the
three-way `seq / naive / gated` line, with an explicit `n/a` when the gated policy
never built an `.omp` binary at all rather than reproducing `timing-speedup`'s silent
`0.00x` from a `0/0` divide).

**Adversarial review of this commit caught one real, deterministic bug.** The
existing gated loop only ever wrote `$name.seq.dump` inside its `total_pragmas != 0`
branch (as part of `tier1-exact`). `small_update` never enters that branch — the
gated policy correctly declines its only SAFE loop — so on a genuinely fresh
`build/bench` the naive lane's `naive-exact` stage FAILed with "no sequential dump,"
taking the whole script's exit code nonzero. Reproduced directly:
`rm -rf build/bench && ./scripts/build_and_run.sh` → `small_update naive-exact FAIL
(no sequential dump ...)`. A second, worse symptom hid behind the first: on a *dirty*
`build/bench` (the normal case — re-running the script twice), a stale
`$name.seq.dump` left over from some earlier run silently satisfied the `-f` check
and let `naive-exact` PASS against stale data — exactly the anti-pattern Day 19's own
`tier1-exact` fix was written to prevent, just reintroduced one level up by the new
lane trusting whatever the gated loop happened to leave behind instead of owning its
own dump. Fixed by adding an unconditional `seq-dump` stage right after `tier1-seq`
(before the `total_pragmas == 0` early-out), with its own `rm -f` + direct
exit-status check — every benchmark now gets a fresh sequential dump regardless of
what the gated policy decides to do with it; `tier1-exact` still does its own
independent `rm -f` + regenerate of the same file for benchmarks that reach it,
harmless duplicate work that keeps that stage's existing discipline untouched.
Verified fixed the same way it was reproduced: `rm -rf build/bench &&
./scripts/build_and_run.sh` now reports `small_update naive-exact PASS (8 doubles
match exactly)` and exits 0. Everything else the review checked — `applyPolicy`'s
UNSAFE/UNKNOWN passthrough, the `--policy` flag's default-Gated byte-identical
output, `--policy=bogus` failing loudly rather than silently defaulting, the
`gated_status`/`extract_us` shell helpers, no state leaking across the two separate
`for` loops — came back clean, verified by actually running the tool rather than
just reading the diff.

**Verified, not assumed:**
- Regression sweep: `p05tool` (no `-policy`, no `-rewrite`) against every
  `benchmarks/`+`tests/` input, diffed against the pre-Day-21 baseline captured
  before any code changed — byte-identical, all nine inputs.
- Discrimination, both directions: `--policy=naive` on `benchmarks/small_update.c`
  flips its trip-count-8 loop from `SEQUENTIAL` to `GPU_OFFLOAD` with the override
  named in `Reasons`; the same flag on `tests/safety_cases.c` leaves every
  `UNSAFE`/`UNKNOWN` loop exactly as `SEQUENTIAL`/"not evaluated" as under `Gated` —
  a policy that only ever says yes would prove nothing, same rule this project has
  applied to every prior pass.
- All four naive-rewritten benchmarks compile clean under `-O2 -fopenmp` and pass
  `naive-exact` (per-element bit match against the sequential dump) — naive is
  correct, not merely different, which is what lets the timing numbers below mean
  anything.
- Full ladder (`rm -rf build/bench && ./scripts/build_and_run.sh`) run 6 times
  across this change (including the pre-fix reproduction and its fix); every
  pre-existing gated PASS/SKIP unchanged, no new FAILs after the seq-dump fix.

**Measured, not modelled — median of 3 confirmation runs (each already a min of 7,
same discipline as Day 20):**

| benchmark | seq | naive | gated | result |
|---|---|---|---|---|
| example (n=1000) | ~0us | ~30us | ~228us | naive **~7.6x faster** than gated |
| saxpy | ~11us | ~29us | ~32us | tie (~1.1x, noise-level) |
| small_update | ~0us | ~346us | n/a (declined) | gated **correctly pays nothing** |
| compute_heavy | ~211us | ~83us | ~80us | tie (~1.0x, noise-level) |

Three things this table doesn't say on its own:

1. **`small_update` is the clean, intended case, and it lands exactly as designed.**
   An 8-element loop: naive pays ~346us to offload it for no benefit, gated correctly
   recognizes there's nothing to gain and emits no pragma at all, costing ~0us. This
   is the one benchmark built specifically to be "safe but not profitable"
   (`benchmarks/small_update.c`'s own header comment), and it's the one where the
   three-way comparison says exactly what the brief wants gating to prove.

2. **`saxpy` and `compute_heavy` tie because this machine has no real GPU, not
   because the policies agree.** Naive forces both benchmarks' loops to
   `GPU_OFFLOAD`; gated already chose `GPU_OFFLOAD` for `compute_heavy`'s headline
   loop (compute-bound, clears the break-even intensity) and `CPU_PARALLEL` for
   `saxpy`'s (memory-bound, declined for GPU — see Days 11-13). But Tier 1's `.omp`
   binary is built with plain `-fopenmp`, no `-fopenmp-targets` (same fact Day 20's
   finding 3 already established): a `target teams distribute parallel for` region
   runs on "the host device" per the OpenMP spec, genuinely threaded but with no real
   PCIe transfer to pay. On this host-fallback build, `GPU_OFFLOAD` and
   `CPU_PARALLEL` pragmas dispatch through the same libomp fork-join path, so their
   measured cost is nearly indistinguishable — confirmed directly: `compute_heavy`'s
   headline-loop pragma text is byte-identical between `compute_heavy.omp.c` and
   `compute_heavy.naive.c` (it was already unconditional `GPU_OFFLOAD` under gated),
   and the two runs' timings track within noise. This is a real limitation of what
   this evidence can show, not a wash for the policy design — a real GPU would make
   naive's `saxpy` decision (offload a memory-bound loop with 2 flops/24 bytes) pay
   real PCIe transfer cost the model already prices at 143.319us (`t_gpu`, Day 20's
   table), which this host-fallback measurement structurally cannot reproduce.

3. **`example` is the day's genuinely surprising, checked result, and it needs to be
   read carefully, not at a glance.** Naive measures *faster* than gated here — by a
   wide, reproducible margin (6.5x-14x across 6 runs) — which looks backwards for a
   comparison meant to vindicate gating. The explanation is not that gating made a
   bad call: `example.c`'s call site passes `n=1000`, below the gated pragma's own
   `if(parallel: n >= 4096)` guard, so the guard is doing exactly its job (keeping
   1000 elements off a thread team). The explanation is Day 20 finding 1, now shown
   to have a sharper and more costly consequence than that entry described. Under
   gated, `process()`'s pragma is the *only* OpenMP construct anywhere in
   `example.omp.c` (confirmed: `grep pragma example.omp.c` shows one line) — so the
   guard evaluating false still pays libomp's one-time runtime cold-start cost,
   because that cost is a property of *touching* an OpenMP construct at all, not of
   the guard's outcome. Under naive, `example.naive.c` has *two* target pragmas (the
   array-init loop and the bracketed `process()` call, confirmed: `grep pragma
   example.naive.c`) — the init loop pays the cold start first, so by the time the
   bracketed, timed call runs, libomp is already warm and the measurement is just
   per-region dispatch (~30us, the same order as `saxpy`'s warm-dispatch number from
   Day 20). The guard did not fail; the *file shape* did — a single guarded
   OpenMP construct is the worst case for this cost, because there is no second
   construct anywhere to absorb the one-time setup cost the guard's own branch still
   triggers. `MachineModel::ThreadStartUs` has no term for this at all (same gap Day
   20 identified), and this result is the sharpest demonstration of it yet: gating a
   program's *only* OpenMP construct can make real wall-clock time strictly worse
   than never gating, on a machine where cold start dominates. This belongs in the
   finale write-up as an honest, measured limitation, in the same spirit as Day 20's
   `saxpy` finding — not something to paper over because it complicates the headline
   "gating helps" story. `small_update`, above, is the cleaner demonstration of that
   headline story; `example` is the honest asterisk on it.

**Explicitly out of scope for this pass (same line as Day 20):** no change to
`MachineModel`'s constants or `ProfitabilityAnalyzer`'s cost-model arithmetic — this
adds a second, measured decision procedure alongside the existing one, it does not
recalibrate either from three benchmarks' worth of data.

Next: writeup and demo-prep, per `CLAUDE_CODE_WORKFLOW.md` and the remaining
`DAY_BY_DAY.md` days (23-24, and Block B) — consolidate this running `NOTES.md` log
into the finale write-up, rehearse the walkthrough (call graph → safety → gated
profitability → naive contrast → codegen → measured result) cold, and record a demo
recording as backup.

---

### Days 22-24 — the narrated demo, a real writeup, and closing the small blemishes

**Where this sits on the calendar.** Day 21 landed Sept 12. Block B (Sept 15-18,
post-midsem) starts tomorrow and evaluation is Sept 19-20. `DAY_BY_DAY.md`'s Days
22-24 are buffer + writeup; Day 23's deliverable (this file) was already well ahead
of schedule. Day 24's was not started at all: a repo-wide search for
`demo*`/`present*`/`slides*`/`*.gif`/`*.cast` turned up nothing, and
`DAY_BY_DAY.md:51,59` both call for a recorded demo backup before evaluation.

**Three things done, in priority order:**

1. **`scripts/demo.sh`** — a new script running the exact five-stage walkthrough
   `DAY_BY_DAY.md:60` names for the finale (call graph → safety → profitability →
   codegen → measured result), narrated between stages, real `p05tool` invocations
   rather than canned output. `DEMO_PAUSE=0` runs it straight through for a recorded
   backup capture; default mode waits on Enter between acts for a live, rehearsed
   walkthrough. Act 2 is deliberately `tests/safety_cases.c`, not another SAFE
   benchmark — it is the only place in the whole repo that shows the safety check
   saying no, and until this script existed nothing ever ran it in front of anyone.
   Verified both modes end to end, and against a deliberately cold `build/bench/`
   (Act 5 prints a clear "run build_and_run.sh first" instead of silently having
   nothing to show, rather than failing). `DEMO_PAUSE=0` runs in well under a second
   of actual execution time — pacing in a live demo is entirely narration, not
   waiting on the tool.

2. **`README.md` restructured from a changelog into a writeup.** The prior version
   put 140 of 169 lines under one `## Status` heading as append-only day-range
   entries — ordered by when things were built, not how the pipeline runs, and
   internally out of order (a "Days 17-18" banner sat above content actually
   describing Days 2-13, then Day 14, then 15-16, then a *second* Days 17-18 entry).
   Replaced with: what this is, the five-pass pipeline in execution order (one
   paragraph each, naming the implementing file), quick start including the new
   demo script, a Results section with real tables (correctness: exact per-element
   match across every benchmark and both policies; timing: the three-way
   seq/naive/gated numbers with the two counterintuitive findings called out by
   name, not buried mid-paragraph), a consolidated "What it doesn't do" section
   (the aliasing assumption, 2D always-UNSAFE, static op counts as a lower bound,
   no cache-reuse modelling, map extents always from index 0, no real GPU in the
   ladder — six items that were previously scattered across four different
   Status paragraphs), and "How it's verified" naming the three tiers and the five
   discrimination fixtures explicitly. `NOTES.md` (this file) is unchanged in
   spirit — the raw chronological log — and README now points at it instead of
   half-duplicating it.

3. **Small, deliberate blemishes closed** rather than left for an evaluator to find
   first:
   - `scripts/build_and_run.sh`'s `timing-speedup` stage divided `seq_us / omp_us`
     with no zero-numerator guard, so `example` (sequential baseline below
     `clock_gettime`'s practical resolution) printed `0.00x (seq 0.000us / omp
     243.000us)` — reading as "the tool made it infinitely slower," and sitting
     *first* in the summary table, above `saxpy`'s real `0.39x` and
     `compute_heavy`'s real `2.54x`. The correct guard already existed 170 lines
     below it, in Day 21's `policy-compare` stage, whose own comment named
     `timing-speedup` as producing this exact misleading output without fixing it
     there too. Fixed with the same guard shape `policy-compare` uses: an explicit
     `n/a -- sequential baseline (...) is below clock_gettime's practical
     resolution at this scale` line instead of a bare `0.00x`.
   - `.DS_Store` (both root and `src/`) and seven `.idea/*` files were tracked in a
     repo whose commit history is being evaluated. Untracked with `git rm --cached`
     (files remain on disk) and added to `.gitignore` alongside `cmake-build-debug/`
     (an untracked CLion build directory that was one accidental `git add .` away
     from being tracked too).
   - Checked whether the 2D-access limitation (`m[i][j]` always `UNSAFE`) was
     documented anywhere other than README — it already is, in detail, in
     `SafetyAnalysis.h`'s own over-approximation list (added during the Days 8-10
     adversarial review). No change needed; confirmed rather than assumed.

**Verified, not assumed:**
- Regression sweep across every `benchmarks/`+`tests/` input, no `-rewrite`, no
  `-policy` — byte-identical to the pre-change baseline. None of this touched
  analysis or codegen logic.
- Full ladder (`rm -rf build/bench && ./scripts/build_and_run.sh`) — no FAILs,
  `timing-speedup` now reads correctly for `example` with `saxpy`'s and
  `compute_heavy`'s real numbers unchanged.
- `scripts/demo.sh` run in both modes (paced, with piped `Enter` presses consumed
  correctly at each of the five pause points; `DEMO_PAUSE=0` straight through) and
  against a cold `build/bench/`, confirming the documented degrade path.

**Adversarial review of this commit** (same practice as Days 14, 17-18, 19, 20, 21)
found two real issues, both fixed:

1. **A real crash, in `scripts/demo.sh` itself.** Every `p05tool` invocation expanded
   `"${SYSROOT_ARGS[@]}"` under `set -u`. When `xcrun`/an SDK isn't found (any
   non-macOS machine, or macOS without Xcode's command-line tools), `SYSROOT_ARGS`
   is a genuinely empty array — and macOS's own default `/bin/bash` (3.2.57, the
   interpreter `#!/usr/bin/env bash` actually resolves to here, and the one this
   whole repo's scripts already target) treats expanding an empty array under
   `set -u` as an unbound-variable reference, not an empty expansion. Reproduced
   directly: forcing `SDK=""` crashed the script mid-Act-1 with `SYSROOT_ARGS[@]:
   unbound variable`, exit 1, live on stage — exactly the failure mode a demo script
   cannot afford. This same pattern already exists, unfixed, in
   `scripts/build_and_run.sh` (`SYSROOT_ARGS` there, lines 66-67 and every
   `"${SYSROOT_ARGS[@]}"` after) — latent there too, just never triggered on this
   development machine, where an SDK is always found. Out of scope to fix
   `build_and_run.sh`'s pre-existing instance in this pass (not touched by this
   commit otherwise, and it isn't the file being newly shipped as a live-demo
   script), but worth a `NOTES.md` flag rather than leaving it undiscovered. Fixed
   in `demo.sh` with the portable bash idiom for this exact case —
   `"${SYSROOT_ARGS[@]+"${SYSROOT_ARGS[@]}"}"` — verified with a fixed-input repro
   (`arr=(); f(){ :; }; f "${arr[@]}"` crashes under `set -u` in bash 3.2; the
   `${arr[@]+"${arr[@]}"}` form does not) and by re-running the script with `SDK`
   forced empty end to end: exits 0, no crash, every act runs (just without
   `-isysroot`, which is the whole point on a machine that doesn't need one).
2. **An internal inconsistency in the new README table.** The correctness table's
   `gated` column claimed "exact match" for `small_update` — but the gated policy
   correctly declines that loop entirely (trip count 8, ruled `SEQUENTIAL`), so no
   `.omp` binary exists for it and no comparison ever ran. The claim wasn't
   overstated evidence so much as evidence that was never gathered, stated as if it
   had been — caught by cross-checking the correctness table against the timing
   table two sections below, which already correctly said `gated n/a (declined)`
   for the same row. Fixed to `n/a — gated declines, no .omp binary to compare`,
   matching the timing table's own treatment. Also added an explicit run-to-run
   noise caveat to the timing table's intro after the review reran the full ladder
   fresh and got `compute_heavy`'s naive/gated ordering to flip relative to the
   numbers first written down (both are within ~10% of each other — genuinely
   noise-dominated, not a fixed fact, and the table now says so rather than
   presenting one run's ordering as settled).

Everything else the review checked — every file/path reference in the new README,
the `SafetyAnalysis.h` claims in "What it doesn't do" against the actual header
text, the `timing-speedup` guard's fire/no-fire behavior, `src/` being genuinely
untouched — came back clean, verified by actually running things rather than only
reading the diff.

Next: Block B (Sept 15-18) — re-familiarize with the pipeline cold, live-rehearse
`scripts/demo.sh`, and do a final dry run of the walkthrough without notes before
Sept 19-20 evaluation. `scripts/build_and_run.sh`'s own latent `SYSROOT_ARGS`
unbound-variable risk (found above, not fixed there) is a candidate for Block B's
Day 2 ("fix anything left rough") if there's real time to spare — it has never
actually fired on this development machine and isn't blocking anything today.

---

# Research phase (from 2026-10-01)

The goal is an ISC 2027 Research Poster (deadline 2027-01-20). The plan is in RESEARCH_PLAN.md
(local). The entries below follow the same Decision/Reasoning format.

### 2026-10-01 — Verdict regression suite: lit + FileCheck, CHECK lines next to each loop

**Decision:** Every fixture's expected verdicts (kind, trip count, UNRECOGNIZED reason, safety,
profitability) are now FileCheck lines directly above the loop they describe. They run under lit
(`tests/lit.cfg.py`) and in CI. Every loop across the 5 fixture files is covered. The expected
values were taken from the tool's current output, then checked against each fixture's prose comment.
**Correction (2026-10-02):** this entry first claimed "all 44 agreed". That was false. The adversarial
review below found `for (;;)` pinned to "no init clause" while its comment said "no condition clause".
The first check was by eye; the redone check printed each spec beside each snapshot.
**Reasoning:** The Phase 1 rewrite replaces the safety pass wholesale. Until now "both directions"
was checked by hand. It must become automatic before the code it protects is rewritten. Guard
thresholds are matched as `{{[0-9]+}}` rather than literals: Phase 2 recalibrates the cost model,
which legitimately moves every threshold, while a guarded↔unguarded flip still fails. The suite was
mutation-checked against fed-in tool output. A flipped verdict, a dropped loop and a dropped guard
each fail it. `CHECK-LABEL` can't use `[[@LINE]]`, so loop locations use plain `CHECK`. Sequential
matching still pins each field to its own loop: a field missing from loop k would match in loop
k+1's block, and loop k+1's location check would then fail.
**Alternative considered:** a custom Python checker that parses the prose comments. Rejected because
lit/FileCheck is the LLVM-standard harness that reviewers recognise, and prose is too irregular to
parse reliably.

### 2026-10-02 — GPU offload spike: real T4 offload works via NVIDIA HPC SDK, not apt.llvm.org clang

**Decision:** GPU evaluation runs on Colab/Kaggle T4, compiling P05's output with NVIDIA HPC SDK
`nvc -mp=gpu`. Results: `eval/colab/results/spike_t4_2026-10-02.json`, notebook
`eval/colab/offload_spike.ipynb`.
**Reasoning:** Under `OMP_TARGET_OFFLOAD=MANDATORY`, a probe confirmed the target region executed
on a non-host device. Then `benchmarks/compute_heavy.omp.c`, the tool's unmodified output, ran on
the T4.
- Output against the sequential baseline: max relative error 6.6e-16, with 45505/65536 elements
  bitwise equal. The remainder is the expected FMA-contraction rounding difference (`r*x + c`
  fused on device), not a correctness bug.
- Correctness for GPU results is therefore an ε-comparison with the tolerance stated, not bitwise.
  This revises the hackathon's bit-for-bit bar, which only held because the "device" was the host.
- The measured 158 ms (vs 3.55 ms sequential on Colab's CPU) is dominated by one-time CUDA context
  creation in a single-kernel program. It is the same class of cold-start cost Day 20/21 found for
  libomp, much larger, and still absent from the cost model. Phase 2 calibration must measure it as
  its own term and time steady-state kernels after a warm-up.
**Alternative considered:** apt.llvm.org clang with libomptarget (Path A). Its probe failed. The
cause is not yet diagnosed and is worth a single follow-up cell. A working clang offload path would
give a second compiler for cross-checking. It is not blocking, since P05 emits standard OpenMP and
`nvc` is a production OpenMP-offload compiler.

### 2026-10-02 — Adversarial review of Phase 0: suite tightened, one tool bug found

**Decision:** Phase 0 got a fresh-context adversarial review before committing, per the project's
review-after-implement convention. Every finding inside Phase 0's scope was fixed. The one tool bug
it found is recorded and scheduled, not fixed here.

**Reasoning (what it found → what changed):**
- **Spec mismatch baked into a snapshot.** `for (;;)` hits the no-init reject first, so the
  "no condition clause" path (`LoopAnalysis.cpp`) had no coverage. Kept `for (;;)` as the no-init
  case with a corrected comment, and added `no_condition` (`for (int i = 0; ; i++)`) so the
  no-condition path is really exercised. `loop_unrecognized.c` now has 9 loops. The generator now
  prints every loop's prose spec beside the snapshotted values; all rows were compared, and agree.
- **Unanchored fields.** Trip counts 10→100, 8→8192, 65536→655360, `SAFE`→`SAFEX`, a reason or
  guard with a suffix: all were *accepted*. Every field is now anchored with `{{$}}`.
- **Only the verdict was checked, never the reason.** A 3-level chain collapsed to depth 1, or an
  UNSAFE verdict reached for an unrelated reason, passed. The suite now also pins every
  `reaches … max depth K` line and the first reason line under each UNSAFE/UNKNOWN verdict. This
  matters most for Phase 1: a rewritten safety pass must reach the same verdicts *for the same
  reasons*. All 13 of the review's accepted mutations were re-run and are now rejected.
- **lit wrote `Output/` and timing files into `tests/`.** `test_exec_root` is now `build/tests`.
- **CI would likely have failed.** Ubuntu 24.04's Python is externally managed (PEP 668), so a bare
  `pip install lit` fails; it's now `pipx install lit`. Also added the optional
  `clang-tools`/`libpolly`/`libclang-cpp` packages that Debian's ClangConfig.cmake checks exist.
  Still unverified until the first push.
- **Spike notebook.**
  - It now records *which stage* Path A failed at, with stderr.
  - It no longer hides the `libomp` install output.
  - It installs `clang-tools` and lists the NVPTX device-runtime dir (the review's top hypothesis
    for the Path A failure).
  - Output goes to a log instead of `| head`, which could SIGPIPE the run before its dump is
    written.
  - Every rerun starts fresh.
  - Two caveats are now explicit: the probe proves "a non-host device", and only NOTIFY/INFO output
    proves "GPU". And `seq_us` (gcc) vs the nvc GPU time is cold-start data, not a speedup.
- **`docs/related_work.md` overclaimed.** The P05 row described Phase 1/2 targets (call-site-aware
  summaries, calibration) as present-tense facts. It also omitted the no-alias assumption. It now
  states current status, with targets labelled as targets. Unverified claims about Cetus/OpenMPC,
  Polly-ACC, COMPOFF, Cerberus and DiscoPoP are now tagged [verify].

**Tool bug found, deliberately not fixed in Phase 0.** `gpu_offload_descending_case` maps
`out[0:0]`/`in[0:0]`, because a descending loop's region can't be sized. Its transfer is therefore
priced at 0 µs (t_gpu 20.5 µs) against 87.4 µs for the identical ascending loop (t_gpu 107.9 µs).
The verdict is the same either way, which is why no verdict check could see it. It is the same root
cause as the README's "mapped regions always start at index 0" limitation. So it is fixed with Phase
2's map-extent rework (RESEARCH_PLAN.md Phase 2.1): an unsizeable region must be priced
conservatively or declined, never priced at zero. The fixture's comment now says so.

### 2026-10-02 — Phase 1.1: the loop-nest model

**Decision:** Every `LoopInfo` now knows where it sits among the other loops:
- `Parent`, `Children` and `Depth` (indices into the collector's flat vector).
- `NestIVs`, the trusted induction variables down to this loop.
- `EnclosedByUnrecognized`, `PerfectlyNested`, `BoundsDependOnOuterIV` and `InsideWhileOrDo` (renamed
  `InsideRepeatingContext` after the review, below).

`LoopCollector` overrides `TraverseForStmt` so that only a loop's *body* is inside it. The report
gained two lines per loop, `nest` and `nest ivs`. No verdict, report line or rewrite output changed.

**Reasoning:**
- **Why indices, not pointers:** the vector reallocates while it is being filled, so pointers would
  dangle.
- **Why the flat vector stays:** the driver, codegen, the report and every existing CHECK block keep
  working untouched.
- **Why only the body counts:** `TraverseForStmt` records the loop, traverses init/cond/inc with the
  stack unchanged, then pushes the loop for the body only. So a loop in an init clause (possible via a
  GNU statement expression) gets the *enclosing* loop as its parent.
- **Why the order is unchanged:** recording happens before any child is visited, so the order is
  exactly what `VisitForStmt` produced: pre-order, parents before children.
- **Why the queue is dropped:** the `while`/`do` overrides pass a null `DataRecursionQueue` to the base
  traversal. That makes the whole subtree finish before the counter is decremented. Forwarding the
  queue would let children be visited after the decrement.
- **Unrecognized enclosing loops:** their variables are deliberately left out of `NestIVs` and the
  triangular check, and `EnclosedByUnrecognized` is set instead, so later phases treat those
  variables as unknown symbols.
- **"Purely additive" was verified directly, not just inferred from tests:** the pre-change tool was
  built from `HEAD` in a scratch worktree. Its full report and `-rewrite` output were diffed against
  the new tool's, with the two new lines deleted, for every C file in the repo (9 files, 56 loops).
  All were byte-identical.

**Test tooling:**
- New fixture `tests/nests.c`: both directions per fact. It had 27 loops, not the 26 this entry
  first said (the review caught that); it has 43 after the review additions below.
- The CHECK generator is now committed as `scripts/gen_filecheck.py`, and prints each loop's prose spec
  beside the snapshot.
- **A flaw it hit:** the child's `parent L:C` was first pinned as a literal line, but inserting the
  CHECK lines moves the parent loop. Each loop's location check now captures its line into a FileCheck
  numeric variable (`[[#LOOP3:@LINE+8]]`), and the child checks `parent [[#LOOP3]]:5`. Confirmed that a
  wrong parent and a wrong line are both rejected.
- All fixtures were regenerated in this format. The diff was verified to only rewrite location lines
  and add the nest lines.
- Eight nest mutations (wrong parent, depth, perfect/triangular/unrecognized/while flags, child
  count, IV order) are all rejected.

**Requirements this hands to Phase 1.3, which the fixture already exposes:**
- **`PerfectlyNested` alone must not license `collapse(2)`.** In `loop_in_init_clause` the outer loop
  is "perfect" yet has 2 children, because a loop hides in the inner loop's init clause. `collapse`
  also needs both loops recognized, a rectangular nest (`!BoundsDependOnOuterIV`, unless the OpenMP 5.0
  non-rectangular forms are targeted on purpose), and inner bounds invariant in the outer loop.
- **`caller` in `nests.c` is a pinned false UNSAFE.** `callee_with_loop(&a[i*n], n)` writes a distinct
  row per iteration. This is the Phase 1.5 call-site-aware-summaries target. When 1.5 lands, this
  CHECK is allowed to flip to SAFE, and only in that direction.

### 2026-10-02 — Phase 1.1 adversarial review: generator hardened, nest facts sharpened, two older bugs fixed

**Decision:** A fresh-context review found no bug in the nest model's C++. It re-verified "purely
additive" on the 56 tracked loops plus 303 throwaway loops of tricky shapes. Every finding was then
fixed. Two of the fixes correct bugs that **predate** Phase 1.1; the new fixture is what exposed them.

**Reasoning (finding → fix):**
- **The generator silently dropped a loop's checks when two loops share a line.** Blocks were keyed by
  line alone. It now exits with an error instead.
- **The generator wiped a fixture's CHECK lines if the tool failed.** It wrote the stripped file before
  running the tool. It now runs the tool on a stripped temp copy and rewrites the fixture only on
  success. Verified: 340 CHECK lines survive a missing tool, and no temp file is left behind.
- **The generator mishandled loops from `#include`d files.** It keyed by line only, so it could hit a
  KeyError or bind the wrong parent. Locations are now keyed by (file, line), loops from other files
  aren't pinned, and the report prints `parent FILE:L:C` when the parent is in another file. The RUN
  line is now decided by the directory name, so regenerating outside the repo still adds it.
- **"Triangular" false positive:** `j < sizeof(a[i])` mentions `i` but folds to a constant. A start or
  bound that folds to a constant is no longer checked. This is sound, since a constant can't depend on
  `i`.
- **"Perfect" misses, in the safe direction:**
  - Now perfect: `#pragma clang loop` (an `AttributedStmt` wrapper) and `{ { for } }`.
  - Still imperfect, deliberately: a label in front of the inner loop, because a `goto` could enter
    it.
- **`InsideWhileOrDo` was incomplete, and is renamed `InsideRepeatingContext`:** a loop in a `for`'s
  condition or increment clause re-runs every iteration but was reported as depth 0 and not
  repeated. Those clauses now count. The init clause runs once, so it doesn't.
- **Block literals:** a loop inside `^{ ... }` in a loop body was counted as a child. It runs when the
  block is invoked, like a called function, so it now starts a fresh nest.
- **Pre-existing bug 1, soundness:** a statement expression in a bound (`j < ({ ...; s + n; })`) was
  accepted, and the loop was marked SAFE. Like a call, a statement expression can run arbitrary code
  every iteration. It is now rejected: UNRECOGNIZED, "bound expression contains a statement
  expression". This is a verdict change in the conservative direction only, and it reaches no
  previously existing fixture.
- **Pre-existing bug 2, codegen produced uncompilable output:** a bound spanning two source lines was
  pasted raw into the one-line `#pragma omp parallel for if(parallel: n\n - 1 >= 2048)`. Reproduced
  with the pre-change tool: clang rejected the rewritten file ("expected ')'"). Bound text that spans
  lines is now taken from Clang's single-line pretty-printer. Fixture `multiline_bound_case` pins the
  guard as `n - 1 >= T`, and the rewritten file compiles.
- **Re-verified:** after all the fixes, every tracked C file at `HEAD` still produces byte-identical
  report and `-rewrite` output, with the nest lines removed.

**Carried into Phase 1.2/1.3 (recorded, not built):**
- **A reused induction variable** (`int i; for (i…) for (i…)`) gives `nest ivs : i, i` over the
  *same* variable. That is distinct from shadowing, which is two different `i`s and is pinned in
  `nests.c` as correct. Phase 1.2 must reject a nest whose inner loop rewrites an outer loop's
  variable.
- **`collapse(k)`** needs more than `PerfectlyNested`; see the 1.1 entry above.

### 2026-10-02 — Phase 1.2: affine subscript extraction

**Decision:** New `src/analysis/AffineAccess.{h,cpp}`. For every loop, it lists every array/pointer
access in the body, inner loops included. For each access it records:
- its base;
- its kind: R, W, RW (compound assignment or `++`), or `&` (address taken);
- one affine subscript per dimension, `Σ c·IV + Σ d·symbol + const`, *or* "non-affine" plus a reason.

It makes no verdict. Phase 1.3's dependence tests consume it, and the report only gains access lines.
Re-verified against the pre-change tool: all 11 C files (136 loops) produce byte-identical report and
`-rewrite` output apart from the new access lines.

**Reasoning, design choices that keep it sound:**
- **A symbol must be provably invariant.** A non-induction variable counts as a symbol only if
  nothing in the loop (body, condition or increment) can write it:
  - It must not be written by name or address-taken in the loop.
  - If it's a global, or a local whose address escapes anywhere in the function, there must be no
    call in the loop and no write through a pointer of an aliasing type (same type modulo
    signedness, or a character type).
  - Volatile and non-integer variables are never symbols.
- **Inner loops' header updates are not "body writes".** The first build had a real bug here: for
  the *outer* loop of every nest, `m[i][j]` came out non-affine, because the inner loop's own `j++`
  sits inside the outer body. Writes from a recognized inner loop's own init/increment to its
  induction variable are now excluded. Any *other* write to it still makes it non-affine at every
  level (fixture `inner_iv_modified`).
- **Forward substitution** of `int k = 2*i + 1; a[k]`. The initializer is evaluated with the
  induction variables that were valid where `k` was *declared*, not where it's used. Otherwise a
  variable declared before an inner loop could pick up that loop's IV.
- **True multi-dimensional arrays** (static, VLA, `double (*)[4]`) are detected by following
  array-to-pointer decays down the subscript chain. `double **a; a[i][j]` loads a pointer, so it's
  opaque. The inner `a[i]` is reported as its own read.
- **Delinearization** of `X*N + J` (any operand order, recursive in X): `a[i*n + j]` becomes
  `[i][j]`, and `a[(i*n + j)*n + k]` becomes `[i][j][k]`. Applied **only** when J is the induction
  variable of an enclosing loop running exactly `0..N-1` by 1, so `0 ≤ J < N` is proven, and only
  when N is a genuine invariant symbol, never an IV. Otherwise the access stays non-affine. Fixtures
  `wrong_bound` and `wrong_start` cover the cases that must not delinearize.
- **Every non-affine shape gives a specific reason**, so 1.3 can say *why* a loop is UNKNOWN:
  - `idx[i]` in a subscript, `i*i`, `/`, `%`, calls
  - a moving base pointer
  - struct-member bases
  - symbols changed by writes, calls or aliasing

**Test-suite hardening found while building it:**
- **Extra lines slipped through.** A mutation adding a spurious access line was *accepted*, because
  plain `CHECK` skips lines. The access block, and the `safety` line right after it, now use
  `CHECK-NEXT`, so the block is pinned exactly. Re-checked: a spurious line and a dropped line both
  fail, along with the 9 other access mutations, including a non-affine access reported as affine.
- **My first escaping helper was wrong.** Source text containing `[[`/`{{` must be escaped for
  FileCheck, and the first version re-escaped its own output. It is now single-pass, and was tested
  through FileCheck itself.

**For Phase 1.3:**
- An access whose base was delinearized must not be compared dimension-by-dimension with a
  non-delinearized access to the same base (different shapes). Compare those conservatively.
- Overflow in subscript arithmetic is assumed not to happen, the same assumption the trip counts
  make.

### 2026-10-02 — Phase 1.2 adversarial review: six soundness bugs, fixed at the root

**Decision:** The fresh-context review of Phase 1.2 found **six HIGH-severity soundness bugs**. In each,
an access was reported with a *wrong* affine form, or never reported at all. Phase 1.3 will use these
forms to prove loops safe, so each one would have become a false SAFE. Rather than patching six
symptoms, the core rule was rebuilt:
- **Every write to a variable is recorded with its exact statement.** An induction variable is
  "clean" at an access only if a recognized loop enclosing *that access* binds it and nothing else
  writes it. A symbol is a variable that *nothing* in the loop writes.
- **If the analyzed loop's own variable (or an enclosing one) is written inside it, every access is
  non-affine**, because the iteration space itself is unknown.

**Reasoning (bug → fix), each with a fixture in `tests/affine.c` ([R1a]…[R6''']):**
- **R1: an inner loop's header write was invisible everywhere in the outer loop.** The first fix for
  "outer `m[i][j]` non-affine" dropped those writes globally. As a result:
  - `j` used *after* its loop became a "symbol";
  - a reused `for (i…) for (i…)` went unnoticed;
  - a parameter reused as an inner counter became a symbol;
  - forward substitution and delinearization inherited the problem.

  Now a header write is legitimate only for accesses lexically inside that loop. An enclosing binding
  shadowed by the same variable is skipped, so the inner loop of a reused-IV pair stays an ordinary
  loop. The outer one is poisoned.
- **R2: delinearization never checked that J's body leaves J alone**, so `if (j == n-1) j = n;` still
  gave `[i][j]`. It also checked N only within the analyzed loop, even when J's loop encloses it. It
  now requires J clean and N fixed over J's whole loop. Facts for an enclosing loop are computed on
  demand.
- **R3: narrowing casts passed through as identity** (`a[(unsigned char)i]`, the ring-buffer idiom).
  Integral casts are now accepted only when they preserve every value: widening that doesn't turn
  signed into unsigned, or same width and same signedness.
- **R4: `s[i].x = …` was recorded as a READ of `s[i]`.** Kinds now propagate through `.` members, and
  through array members (`s[i].v[k]`, `p->v[k]`), to the element that holds them.
- **R5: `->` accesses were never recorded** (`s->y += i` was invisible). `p->f` and `(p + e)->f` are
  now pointer accesses to `p[0]` and `p[e]`.
- **R6: a pointer declared in the body was treated as fixed.** `int *q = a + n - i; q[i] += 1` was
  reported as distinct per iteration, but it is always `a[n]`. Such pointers are now substituted when
  provable (`q[i]` → `[n] of 'a'`, via a recursive split of `P ± e ± …` and `&P[e]`) and opaque
  otherwise. Pointer bases get the same escape/call/alias checks as symbols. That catches
  `int **pp = &p; *pp = *pp - 1` and a global pointer base with a call in the loop.
  - **This bug predates Phase 1.2 and is a live false SAFE today.** The hackathon `SafetyAnalysis`
    says SAFE for the `r6_body_pointer` loop, both on `HEAD` and now, and would emit a pragma for a
    race. Phase 1.3 replaces that rule; until then it's recorded here.
- **Medium:**
  - `sizeof(b[i+7])` is no longer recorded as an access, since `sizeof` doesn't evaluate its operand.
  - `*(arr + i)` on a named array is now affine.
  - The strict-aliasing assumption and "pointers passed to calls are Phase 1.5" are now stated in
    the header.

**Process notes:**
- The reviewer accidentally ran `-rewrite` on the repo's own fixtures, and said so. The tracked
  `.omp.c` files came out byte-identical. The stray untracked files were deleted. But
  `tests/*.omp.c` (gitignored) carry a copy of the fixture's RUN line, so lit started running them as
  tests (11 instead of 7). `tests/lit.cfg.py` now excludes every `*.omp.c` it finds.
- The header previously claimed "never a wrong affine form". That was false, and the review proved
  it. The header now lists the two assumptions that *can* make a form wrong if violated (no signed
  overflow; strict aliasing), separately from limits that only lose precision.
- **Re-verified after the fixes:**
  - all 11 C files (164 loops) still give byte-identical report and `-rewrite` output apart from
    access lines;
  - every R-fixture's result was compared by hand with its prose spec;
  - all 7 lit tests pass.

### 2026-10-02 — Phase 1.2, second review round: two more wrong-form bugs fixed

**Decision:** The rebuilt core got its own fresh-context review. The core rule held: variants of all six
first-round bugs, three-level IV reuse, IVs written through pointers or calls, and more all came back
correct. Two more wrong-form bugs and three small gaps were found and fixed, each with a fixture
([R7]–[R11] in `tests/affine.c`).

**Reasoning (bug → fix):**
- **HIGH: a `void *` round-trip changed the element size unnoticed.** `void *v = a; char *c = v;
  c[i]` was reported as `[i] of 'a'` (byte i vs int i). The cause was `IgnoreParenImpCasts`, which
  also strips implicit pointer bitcasts. Pointer splitting now looks through only no-op,
  lvalue-to-rvalue and array-decay casts. A substituted pointer must step over the same element type
  as its base, and GNU `void *` arithmetic is rejected.
- **MEDIUM: unsigned constants that wrap.** `a[u + -1]` gave `[u + 4294967295]`, which a dependence
  test would read as a distance of about 4e9, so it would miss the real distance-1 dependence. In
  unsigned arithmetic narrower than 64 bits, an operand constant ≥ 2^(w-1) is now non-affine, and so
  is negating an unsigned value. A bare constant subscript like `a[4294967295u]` is still taken at
  face value, because there it means exactly that.
- **LOW:**
  - Delinearization now requires `j` and `n` to have the same type. An unsigned `j` against an `int
    n` compares as unsigned, and a narrower `j` can wrap.
  - Inline asm counts as writing its outputs and as a call (clobbers).
  - `sizeof` on a VLA-typed operand *is* evaluated, so it is now traversed. Each expression is
    recorded once, since VLA sizes are reachable twice.
  - A self-referencing initializer (`int k = k + 1;`) is no longer substituted.
- **Not acted on, with reasons:**
  - `mayAlias` ignores aggregates that contain an `int`. A struct assignment through a pointer can
    only overwrite a standalone `int` variable by violating strict aliasing, which is already an
    assumption.
  - Poison-reason wording differs slightly between accesses (cosmetic).
  - `*m` in `(*m)[i]` is recorded as a read (it's non-affine, so harmless).

**Re-verified:**
- 172 loops across all 11 C files give byte-identical report and `-rewrite` output apart from access
  lines.
- The round-2 fixes changed no pinned value in any other fixture.
- All 7 lit tests pass.

### 2026-10-02 — Phase 1.3: dependence tests replace "every subscript must be exactly i"

**Decision:** New `src/analysis/DependenceTest.{h,cpp}`. For every pair of accesses to the same base
where at least one writes (each writer is also paired with itself), the subscripts are equated per
dimension:
- the analyzed loop's variable becomes two distinct unknowns, i1 ≠ i2;
- each inner loop's variable becomes two independent unknowns;
- symbols and enclosing loops' variables are shared.

Tests run cheapest first: ZIV, then GCD (symbols included), then strong SIV (exact distance; must be a
nonzero multiple of the step and fit in the iteration span), then Banerjee per iteration order. The
Banerjee ranges are affine in symbols (`AffineAccess` now records each loop variable's range).

The sign of a symbolic extreme is decided with the facts "the analyzed loop runs ≥ 2 iterations" and
"an inner loop that hosts the access runs ≥ 1", via a single-fact λ-multiplier argument. That proves,
for example, `a[i]` vs `a[i+n]` with `i < n` independent.

Outcome per pair:
- independent;
- **dependent**, proven: an exact distance, or "the same element on every iteration". This gives
  UNSAFE.
- **not disproved**: UNKNOWN.

`SafetyAnalysis` drops its array/deref/arrow "exactly i" checks in favor of this. It keeps the scalar
rules (Phase 1.4) and the callee-effect rules (Phase 1.5).

**Reasoning, and how each verdict change was justified:**
- **Every flip was listed and read against its code before being accepted**, not just regenerated.
  - **About 40 loops went UNSAFE → SAFE.** They include every 2-D/3-D nest level with distinct
    rows/elements (`m[i][j]`, `a[i*n + j]`, column-major, VLA, `double (*)[4]`), shifted
    reads of other arrays, `a[n-i-1]`, `a[2i+1]`, and `a[4i + j]` with `j < 4`. Each was
    confirmed parallel.
  - **Fixes in the conservative direction:**
    - `r6_body_pointer` (`q = a + n - i; q[i] += 1`) went **SAFE → UNSAFE**: "every iteration
      touches the same element". This closes the live false SAFE found in the Phase 1.2 review.
    - The `void*` views and the `asm` case went SAFE → UNKNOWN.
    - Indirect writes like `a[idx[i]]` were reclassified UNSAFE → UNKNOWN. No race is proven; both
      verdicts block parallelization.
- **The map interlock** (found while designing, before any SAFE flip could reach codegen):
  - **The problem:** every `map()` clause is `base[0:bound]`. That was only correct because "SAFE"
    used to imply every subscript is exactly `i`. Offloading the newly-SAFE `a[i] = b[i+1]` or
    `m[i][j]` would leave touched memory unmapped on the device.
  - **The fix:** `LoopSafety::GpuMappable`. GPU offload is declined unless every access is exactly
    `base[i]` on a base declared outside the loop, under every policy. Such loops degrade to CPU
    `parallel for` if the cost model says threading beats sequential, else to sequential.
  - **Verified:** the four demo benchmarks' rewrites are byte-identical to their tracked `.omp.c`
    files. Phase 2.1 lifts the interlock by sizing maps from the affine ranges.
- **Delinearization generalized**, because the fixture exposed the gap. `a[i*n + j - 1]` (row
  prefix) and `a[(i-1)*n + j + 1]` (wavefront) were UNKNOWN. Now `X*N + j + c` is accepted when j's
  actual range shifted by c provably stays in `[0, N-1]`:
  - j counts up from a constant s to `j < N + e` (or `<=`), with s + c ≥ 0 and top + c ≤ N - 1;
  - constants peeled from the outside are folded into c;
  - unsigned arithmetic is never peeled.
- **Honest UNKNOWN over claimed UNSAFE.** The wavefront's outer loop (`a[i][j]` vs `a[i-1][j+1]`) is
  only dependent when the inner loop has room for the +1 shift (n ≥ 3). With a symbolic n that can't
  be proven, so it is UNKNOWN, and the fixture's spec was corrected to say why.

**Runtime evidence, not just verdicts:**
- `tests/dependence.c`'s value-dependent functions are *run* by `scripts/check_parallel.sh`:
  - the fixture is rewritten with every SAFE loop forced to `parallel for` (new testing policy
    `-policy all-cpu`);
  - it and the original are built against `eval/runtime/dependence_main.c` (pseudo-random inputs,
    every output dumped);
  - the outputs must be bit-identical over 20 runs at 8 threads.
- 12 forced pragmas pass.
- **The check discriminates:** injecting a `parallel for` on the UNSAFE `prefix_sum` produced a
  mismatch on the first runs.
- It now runs in CI (Linux needs `libomp-dev`).

**Remaining gaps, honest:**
- Triangular rows (`a[i*n + j]` with `j < i`) are not delinearized, so they come out UNKNOWN.
- Reductions and scalar temporaries declared outside the body are UNSAFE (Phase 1.4).
- The no-alias assumption between distinct pointer parameters stands (Phase 1.6).
- The cost model's per-iteration bytes/ops still ignore inner loops' trip counts (Phase 2), so
  CPU_PARALLEL guards for nests are rough.

### 2026-10-02 — Phase 1.3 adversarial review: four new false SAFE verdicts, all fixed and run

**Decision:** The fresh-context review produced **runtime evidence**, not just verdicts.
- **What it found:** four loops that Phase 1.3 newly marked SAFE gave different results in parallel
  (`scripts/check_parallel.sh`, mismatches mostly on run 1). A random-loop fuzzer, brute-forced over
  small n and m, found the first one independently.
- **Also found:** five older false-SAFE / bad-map paths through function calls, and three overclaimed
  UNSAFE verdicts.
- **Status:** all are fixed. Each is a fixture in `tests/dependence.c` ([D1]–[D7], [L1]), and the
  value-dependent ones are added to the runtime driver. That driver now forces 16 pragmas and passes
  30/30 runs.

**Reasoning (bug → fix):**
- **D1, HIGH: facts about unrelated inner loops.** "An inner loop runs" was used as a fact for every
  pair. It is only true when one of the accesses is inside that loop: with `m = 0` a sibling loop is
  empty, and `a[i]` vs `a[-m]` collide. Each access now records its enclosing inner loops
  (`ArrayAccess::InnerIVs`), and only those loops' facts are used for a pair. The root's "≥ 2
  iterations" fact is always valid.
- **D2, HIGH: different row lengths compared dimension-wise.** `a[i*n + j]` and `a[i*m + k]` were
  both treated as `[i][·]`. Each delinearized access now records its row-length variables
  (`RowLengths`), and different ones mean different shapes, so the result is UNKNOWN.
- **D3, HIGH: `static`/`extern` in the body treated as private.** They are one object shared by all
  iterations. Only `hasLocalStorage()` variables are private now: in `DeclaredInLoop`, and in the
  scalar rule's `LocalVars`. The scalar half of this predates Phase 1.3.
- **D4, MEDIUM: local pointer aliases.** `double *q = a;` then `q[i+1]` vs `a[i]`. The hackathon "exactly
  i" rule used to hide this. A local pointer set outside the loop is now resolved to what it points
  into when it is initialized once, never reassigned in the function, and has a constant offset.
  Otherwise it is `BaseMayAlias`, and pairs against any other base are UNKNOWN. Parameters and
  globals keep the documented no-alias assumption.
- **D5–D7, older, false SAFE through calls:**
  - a callee writing through a pointer *derived* from its parameter (`q = p + 1; *q = …`) now
    counts as possibly writing caller memory (UNKNOWN);
  - a callee *reading* a global the loop writes is UNKNOWN;
  - a callee reading or writing through a pointer argument into an array the loop writes is UNKNOWN.
  This is coarse, conservative, and call-site independent. Phase 1.5 refines it.
- **GPU maps:**
  - The interlock now also declines offload when any call passes a pointer, when a callee uses a
    global, when the loop's start is negative or unknown, or when a base may alias.
  - The new `tests/interlock.c` runs under `-policy naive` and pins this: only the exactly-`a[i]`
    loop reaches the GPU.
  - The generator now keeps a fixture's own RUN flags.
- **LOW, overclaimed UNSAFE:**
  - A loop with at most one iteration has no carried dependence. Its summary is now "at most one
    iteration".
  - "Same element every iteration" through an inner loop is now only claimed when that inner
    loop's range doesn't depend on the analyzed loop's variable (a triangular range can be empty).
  - Accesses through `.field` are never a *proven* dependence, because the analysis is
    field-insensitive.
- **Stated assumption added:** subscripts stay within the declared bounds of the object. `m[i][j+1]`
  past a row's end is ISO-C undefined behaviour and is treated as unable to reach the next row.

**Re-verified:**
- all 9 lit tests pass;
- `check_parallel.sh` gives 30/30;
- the four demo benchmarks' rewrites are byte-identical to their tracked `.omp.c` files.

The reviewer's checks of the Banerjee formulas, the λ argument, strong SIV with negative steps, GCD,
ranges and delinearization offsets all came back clean, plus ~9,000 fuzzed loops with only D1 as a
false SAFE.

### 2026-10-02 — Phase 1.3, second review round: the edges of what the analysis sees

**Decision:** The second fresh-context review used two kinds of evidence. One was runtime: every
false SAFE was confirmed by `check_parallel.sh` with a mismatch on the first run. The other was a new
fuzzer that logs actual addresses per iteration. It brute-forces small parameter values and flags a
SAFE verdict whenever two iterations touch the same address with a write.

The core math held: **6,000 fuzzed loops gave 0 false SAFE** from the dependence tests, ranges,
delinearization and facts. It found nine families of false SAFE *at the edges of what the analysis
sees*, plus three bad GPU `map()` clauses under the **default** policy. All are fixed with broad
conservative rules rather than per-case patches. Each has a fixture ([E1]–[E9] in
`tests/dependence.c`; three map cases in `tests/interlock.c`). The value-dependent ones are in the
runtime driver.

**Reasoning (family → rule):**
- **Pointers into callees by any route** (E1, E2):
  - a local alias `q = a` passed to a reader;
  - a pointer inside a struct passed by value;
  - a pointer cast to `long`;
  - `qs[0]` / `s.p` loaded from memory.

  **Rule:** if a callee (transitively) touches memory through any pointer, every argument that is
  not a plain number (`carriesNoPointer`: arithmetic type, no pointer-to-integer cast inside) is
  checked. A named object counts: a named array, or a pointer parameter its function never reassigns
  or lets escape. That conflicts only if the loop writes it. Anything else may point anywhere, so it
  conflicts with *any* loop write. `pointerRoot` now crosses a subscript or member only under `&`
  (address arithmetic), never through a load.
- **Callee writes through a local that holds a pointer** (E3: struct, pointer array, integer). This
  is now an unknown write unless the local is a plain array.
- **Invisible effects in callees** (E4, E5): calls through function pointers, atomic builtins and
  inline asm inside a callee now count as unknown writes.
- **Invisible effects and early exits in the loop body** (E5, E9): atomics, asm, `break` (not inside a
  nested loop/switch), `return` and `goto` make the loop UNKNOWN. For the exits, the pragma clang
  would have been given doesn't even compile.
- **No-alias assumption narrowed** (E6, E6'):
  - A pointer parameter keeps it only while it still holds the caller's value. A parameter the
    function reassigns or lets escape may alias.
  - **Every global pointer may alias**, since it can be set anywhere. This costs some precision on
    code that uses global pointers, in exchange for soundness.
  - A callee using a global *pointer* conflicts with any loop write.
  - A callee using a global conflicts with may-alias writes too (E7).
- **The single-iteration shortcut** (E8) is skipped when the loop's variable is modified inside it.
  The header range is then not the iteration space.
- **GPU maps under the default policy:**
  - `a[i]++` and `s[i].x = …` are now writes in `RegionVisitor`. A member store maps the element
    `tofrom`, since the rest of the element must survive.
  - Offload requires subscript syntax, so `*(b + i)` never gets an unmapped `b`.
  - Any callee that touches memory through a pointer blocks offload.
  - The generator now pins the `map()` line for every GPU verdict.

**Re-verified:**
- all 9 lit tests pass;
- `check_parallel.sh` forces 16 pragmas and passes 30/30;
- the demo benchmarks' rewrites are byte-identical to their tracked `.omp.c` files;
- no existing fixture changed verdict, only reason wording.

**Open, recorded:** the reviewer's address-logging fuzzer was the most effective tool this project
has had, and it lived only in `/tmp`. It should become a committed tool (`eval/fuzz/`) and run in CI
before Phase 1.4, so every later phase is fuzzed, not just reviewed.

### 2026-10-02 — Address-logging fuzzer committed (`eval/fuzz/`), in CI

**Decision:** the reviewer's `/tmp` fuzzer was gone, so `eval/fuzz/` was written fresh to the same
idea and now runs in CI (`fuzz.py --seed 1 --files 15`, about 45 s). It has two oracles:

- **Address oracle (primary).** An instrumented copy of each generated function routes every access
  through `fuzzrt.h`, which records the iteration of every enclosing loop. A loop instance carries a
  dependence iff two of its iterations touch one address and one of them writes. A SAFE verdict on
  such a loop fails the run, and the failure names a witness (`iterations 0 and 1 both touch A+2`
  at `(n, m, k)`). It does not depend on thread timing.
- **Differential run.** The `-policy all-cpu` rewrite is built with `-fopenmp` and run against the
  sequential build at 8 threads. The output hashes must match. This also catches emitted pragmas
  that don't compile.

**Respecting the stated assumptions, not testing them:**
- Distinct pointer parameters get disjoint buffers.
- A loop instance during which any access leaves its object (an out-of-range declared dimension,
  or a pointer leaving its buffer) is discarded. This is per instance, not per run: a bad subscript
  elsewhere in the function does not throw away a clean loop's evidence.
- The differential run executes only runs that never left an object, so it never runs UB.

**The generator:**
- Two thirds of the functions are "clean": one layout per array, and reads are small shifts of
  the writes. This puts many loops right at the SAFE/UNSAFE boundary.
- Boundary shapes target the dependence tests: shifts up to ±4 next to constant bounds 3–5,
  symbolic terms with coefficient 2 (`2*i + n` vs `2*i`), ZIV reads (`A[n]`, `A[k]`), step 2 with
  odd distances, triangular nests, descending loops, linearized rows, a local alias `q`, and
  helpers called with `&A[i]`.
- The rest of the functions are unconstrained, to probe the edges.

**Evidence that it discriminates:**
- **A tool that flips UNSAFE to SAFE:** caught, and the witnesses were checked by hand.
- **Pragmas forced onto every loop:** caught by the differential run.
- **The review's five p05tool mutants** (SIV span `<`→`<=`, GCD ignoring symbolic terms, ZIV, Banerjee
  bound −1, `Dist % Step`):
  - four are caught within 40 seeds, and SIV, GCD and Banerjee are caught within CI's 15;
  - the ZIV mutant changes no verdict on the generated loops;
  - before the coverage fixes below, three of these passed a CI-sized run.

**Adversarial review of the fuzzer (fresh context):** no soundness bug in the oracle.
- Plain and instrumented builds were hashed identically over 100 seeds.
- The conflict test was unit-tested.
- The `lvl` (declaration level) rule for privates is right.

Fixed:
- **HIGH:** a file with no SAFE loop has no rewrite, which was reported as a compile failure. A stale
  `prog.omp.c` from a `--keep` directory could also be compiled silently.
- **MEDIUM (a run could pass while checking nothing):**
  - The run now fails if fewer than half the runs are valid or no SAFE loop ran ≥ 2 iterations.
  - The sequential run's exit status and line count are now checked.
- **MEDIUM (coverage):** two changes.
  - Per-instance validity replaced whole-run invalidation; the reviewer's prototype of it found
    84 more real conflict witnesses over 60 seeds.
  - Declared-dimension subscripts are now non-negative.
  - About 45% of loops used to die on calls or scalar writes before reaching the dependence test.
    Unconstrained functions now emit fewer of those, and the boundary shapes above were added.
- **LOW, kept as is:** the differential run is weak at 2 threads (1 of 10 injected races seen) and
  strong at 8, so CI stays at 8. The address oracle is the primary check anyway.

**Results:** three campaigns of 150 files each found **0 false SAFE, with every parallel output
identical**:
- before the coverage fixes: 3,341 loops, 866 SAFE;
- the reviewer's run: 3,356 loops, 821 SAFE;
- after the fixes (seeds 2000–2149): 3,269 loops, 839 SAFE, of which 805 ran ≥ 2 iterations
  in a clean instance; 95% of runs stayed inside their objects.

**Found while designing Phase 1.4 (open, runtime-confirmed):** `int i; for (i = 0; …) …; return i;`
is SAFE and gets `parallel for`. OpenMP makes `i` private, so `ivout` returned garbage (1829037980)
instead of 100. `lastprivate(i)` does not fix it: on a zero-trip loop it leaves `i` unchanged, where
sequential code has run `i = 0`. The generator only writes `for (int i …)`, which is why it was
missed. Phase 1.4 fixes the bug and teaches the generator this shape.

**Information only:** UNSAFE loops that ran but never conflicted are mostly `h_set(&A[i], …)` /
`h_add(A, i, …)`. Those are UNSAFE through the call-site-independent "writes through pointer
parameter" rule, an overclaim Phase 1.5 removes. A few need `m ≥ 5`, which is outside the
brute-forced range.

### 2026-10-12 — Phase 1.4: scalar privatization and reductions

**Decision:** New `src/analysis/ScalarAnalysis.{h,cpp}` classifies every scalar a loop writes by name,
using **liveness computed over Clang's CFG of the enclosing function**:
- **private:** dead at the start of the body (written before read in every iteration) and dead
  after the loop.
- **lastprivate:** private, but read after the loop, and written unconditionally at the body's top
  level with no `continue` that could skip it.
- **reduction:** every mention in the loop is one associative update with a single operator: `+`
  (`-=` combines with `+`), `* & | ^`, or min/max, either `x = x < e ? e : x` or
  `if (e > x) x = e;`.
- **otherwise UNSAFE**, a genuine loop-carried scalar.

Never privatized: globals and statics, address-taken variables, variables the loop's own
condition/increment uses, and non-arithmetic variables. `-fp-reductions` (off by default, the user's
decision on 2026-10-12) gates floating-point reductions.

The loop's own counter, declared outside and read after the loop, gets `lastprivate(i)` only when a
constant trip count ≥ 1 proves the loop runs. On a zero-trip loop `lastprivate` leaves `i` untouched,
where the sequential code ran `i = start`, so otherwise the loop is UNKNOWN. **This fixes the open
bug** from the fuzzer entry: `ivout` and two existing fixtures (`r1a`, `r1c`) got a plain `parallel
for` and an undefined counter afterwards.

**Reasoning:**
- **Why Clang's CFG, not `LiveVariables`:** `LiveVariables` answers "live at the end of a block".
  What's needed is liveness at the start of the loop body and right after the loop, which are two
  different successors of the same condition block. A small backward dataflow, over only the
  function's automatic, non-address-taken scalar variables, answers exactly those two points.
  Building the CFG with `setAllAlwaysAdd()` makes every read (`LValueToRValue` of a `DeclRefExpr`)
  and every plain assignment visible.
- **Why this shape matters:** PolyBench-style C declares `int i, j; double t;` at the top. Under the
  hackathon rule, every loop using an inner counter or temporary was UNSAFE. Now the outer loop of
  such a nest gets `private(j, t)`.
- **GPU:** loops with lastprivate or reduction clauses stay CPU-only (`GpuMappable` false). On a
  device, a reduction variable needs its own `map(tofrom:)`, which is Phase 2.1. `private` is fine on
  `target`.
- **Codegen:** the clauses are appended to both the CPU and GPU pragmas. The report gains
  `scalars : private(j, t) reduction(+: s)` for SAFE loops.
- **Existing fixtures:** six pinned verdicts changed, each read against its code:
  - three `for (k…) s += k;` loops inside statement expressions are now SAFE (`reduction`);
  - `r1a` and `r1c` inner loops went SAFE → UNKNOWN (the counter-after-loop bug, live in old
    fixtures);
  - the `r1a` outer loop went UNSAFE → UNKNOWN (its `j` is now correctly private; what remains is
    the uncomparable `a[j]` vs `a[j+1]`).

**Evidence:**
- **New fixtures:**
  - `tests/scalars.c`: 26 loops covering every clause and each refusal, among them a conditional
    write read after the loop, `continue`, mixed operators, a running value read elsewhere,
    `e - s`, an FP sum, a global, an address-taken variable, a written bound, and a zero-trip
    counter;
  - `tests/fp_reductions.c`, run with `-fp-reductions`.
- **Runtime:**
  - `scripts/check_parallel.sh tests/scalars.c eval/runtime/scalars_main.c` forces 12 pragmas, all
    with clauses, and their outputs and every return value match;
  - it discriminates: dropping all `reduction` or all `lastprivate` clauses fails on run 1;
  - **dropping `private` was invisible at `-O2`**, because the compiler keeps the shared scalar in a
    register. `check_parallel.sh` now builds and runs at **both `-O2` and `-O0`**, and at `-O0` the
    missing `private` fails on run 1;
  - both runtime checks are in CI.
- **Fuzzer:**
  - Generator: a third of the loops now use a counter declared at the top of the function
    (`int i, j, l;`), half of those read it after the loop. A new statement shape writes `s0`/`s1`
    and then uses them in the same iteration. Reductions are more frequent.
  - Oracle (`fuzzrt.h`): it reads each loop's clauses from the report (`clauses.h`). A private or
    lastprivate `s0`/`s1` is **checked**: the first touch in every iteration must be a write.
    Reductions are verified by the exact differential run (u64).
  - CI's 15 seeds: 24 SAFE loops with clauses (20 on `s0`/`s1`), 0 false SAFE.
  - **Four tool mutants are all caught within CI's 15 seeds:**
    1. privatize even when read first: caught by the per-iteration check ("iteration 0 reads
       private s1 before writing it");
    2. lastprivate emitted as private;
    3. every reduction as `+`;
    4. no zero-trip check on the counter.

    Mutants 2–4 are caught by the differential run.

### 2026-10-12 — Phase 1.4 adversarial review: five wrong-clause bugs, fixed

**Decision:** The fresh-context review confirmed five ways to get a SAFE loop with a wrong clause,
each by running sequential vs parallel. All are fixed, with fixtures [S1]–[S4] in
`tests/scalars.c` (also in the runtime driver):
1. **CRITICAL, a reduction whose running value is used:** `a[i] = (s += b[i])`, or
   `if ((s += x) > 100)`. That is a prefix sum, not a reduction. An update now counts as a
   reduction step only in a **discarded-value position**: a statement, an if/else branch, a for
   init/increment, a loop body, or the left side of a comma.
2. **min/max with mismatched types:** compared in `unsigned`, stored in `int`, or narrowed. Now the
   comparison's operands and the stored value must all have V's own type.
3. **An integer accumulator with a floating-point operand** (`s += b[i] * 0.5`): it truncates every
   step, and it also slipped past the `-fp-reductions` gate. Now rejected.
4. **`_Bool`:** every step normalizes to 0/1, so `-=`/`^=` aren't the reductions they look like.
   Now excluded.
5. **`_Complex` floating point** slipped past the FP gate. Complex types are now excluded, and the
   gate uses `isFloatingType()`.

Also fixed: a variable with a `cleanup` attribute is read invisibly at scope exit, so it is never
privatized.

**Test gap closed:** no lit test pinned the emitted clauses. The generator now pins the
`scalars :` line.

**Evidence:**
- The reviewer's repo-fuzzer campaign (`--seed 5000 --files 150`): 3,357 loops, 238 with clauses,
  0 false SAFE.
- Their scalar-focused fuzzer (290 files, mixed types, `_Bool`, value-used updates) found bugs 1, 2
  and 4 independently.
- After the fixes: 11 lit tests pass, both runtime checks pass at -O2 and -O0, and the CI-size fuzz
  run is clean.

**Caveat recorded:** in 2 of the reviewer's seeds, the *unmodified sequential* program gave
different output under Homebrew clang 22.1.8 at -O2 than at -O0. No undefined behaviour was found,
though it wasn't ruled out either, so this is a possible miscompile. `check_parallel.sh`'s -O2
comparison could therefore raise a false alarm under this compiler. The -O0 comparison is
unaffected.

### 2026-10-12 — Phase 1.5: call-site-aware interprocedural summaries

**Decision:** New `src/analysis/Summaries.{h,cpp}` replaces the call-site-independent callee rule
("a callee that writes through *some* pointer parameter rejects every loop that calls it"). Each
function gets a summary: the list of accesses its body makes, including those of everything it calls,
in AffineAccess's form but in the function's own terms:
- the base is a pointer parameter, a global/static object (globals are implicit parameters), or unknown;
- subscripts and loop ranges are affine in the function's integer parameters and its own loop
  variables.

At each call the arguments are substituted for the parameters. The resulting accesses are appended
to the loop's own, and **the unchanged Phase 1.3 dependence tests decide**. `helper(&a[i])` writing
`p[0]` becomes `W a[i]`. `row_fill(&a[i*m], m)` looping `row[j]`, `0 <= j < m`, becomes `W a[i][j]`
of rows of length m.

- **AffineAccess changes:**
  - It gained `analyzeFunction()`: a whole body with no root loop, where every loop is an inner loop
    and loop-variable cleanliness is checked per loop.
  - It records every call's arguments (`CallSite`/`CallArg`) in the same affine terms. A pointer
    argument may be a named pointer or 1-D array plus an offset, a row start `&a[X*N]`, or `&v` for a
    whole non-array, non-pointer `v`.
- **Construction:** summaries are built bottom-up on demand and memoized. A call back into a summary
  in progress (recursion), or a reachable function with no visible body, makes a summary
  *incomplete*. The existing call-chain walk then reports it, and the loop is UNKNOWN.
- **What is dropped:** only a callee's own automatic objects, which are fresh on every call. `&a[..]`
  accesses that are passed directly as an argument are also dropped, because the composed accesses
  replace them. Static locals stay, as shared objects.
- **What stays name-level:** writes to globals by name (UNSAFE, as before), atomics and asm
  (UNKNOWN), and calls through a function pointer (UNKNOWN).
- **Ablation:** `-ipa=coarse` keeps the old rule. On all 15 fixtures and benchmarks its output is
  byte-identical to the pre-1.5 binary, which was checked by building HEAD in a worktree.

**Limits, all in the conservative direction:**
- A callee subscript or loop range that mentions a global is non-affine at the loop, because the
  loop could change the global between calls.
- A pointer parameter the callee reassigns or lets escape, a global pointer, or an unresolved local
  pointer is an unknown base.
- A row-start argument composes only with a 1-D callee subscript `j + c`, where j is a callee loop
  variable or one of the caller's inner loop variables whose range provably stays inside the row.
- An *integer* argument like `h_add(C, i*n + j)` is not delinearized. That is a possible follow-up.
- A reduction through a call (`accumulate(total, x)`) stays UNSAFE.
- Distinct pointer parameters are still assumed not to alias; that is Phase 1.6.

**Fixture changes**, under the 2026-10-12 extension of the CHECK-change rule: false-UNSAFE → SAFE,
proven UNKNOWN → UNSAFE, and new reason text on loops that stay rejected.
- `nests.c` `caller`: UNSAFE → **SAFE**. This was the false UNSAFE pinned in Phase 1.1
  (`callee_with_loop(&a[i*n], n)`); it is now `W a[i][j]`.
- `dependence.c` D5, D6, D7 and E1: UNKNOWN → **UNSAFE**. Each callee reads `x[i+1]` (D5 also writes
  it) while the loop writes `x[i]`. The distance-1 dependence is real, and the summary now proves it.
- `safety_cases.c` `accumulate`: still UNSAFE. The reason is now "RW `total[0]`: every iteration
  touches the same element" instead of "writes through pointer parameter".
- `dependence.c` e_rds, e_rdl, e_wr_struct: still UNKNOWN, with the reason now naming the unnamable
  access.
- `interlock.c`: one composed read line was added. The verdict is unchanged.

**New fixture `tests/summaries.c`:** 23 labelled loops in matched pairs:
- `p[0]` vs `p[1]` through a pointer to one element;
- `p[k]` vs `p[k+1]` through an index argument;
- two calls, disjoint vs colliding;
- rows vs a row overrun (UNKNOWN, since the row model can't express the overrun);
- a transitive chain without and with a back-read;
- a global element vs `g_tab[0]` vs a global scalar;
- `&t` with t private vs shared;
- a callee-local scratch array;
- UNKNOWN for recursion, an indirect subscript, a reassigned parameter, a global offset and an opaque
  argument.

All 23 match their labels. The fixture runs under `check_parallel.sh` with
`eval/runtime/summaries_main.c`, in CI too.

**Evidence:**
- 12 lit tests pass.
- `check_parallel.sh` reports bit-identical output at -O2 and -O0 for summaries.c (30 runs),
  dependence.c (30) and scalars.c (20).
- Oracle mutation: dropping the composed accesses forces 24 pragmas instead of 13, and the runtime
  check fails on run 1.
- Fuzzer, seeds 1–15, before → after: SAFE 76 → 87; UNSAFE loops that never conflicted 12 → 3; still
  no false SAFE.
  - Ten loops went UNSAFE → UNKNOWN. In each, the coarse rule was the only evidence for UNSAFE, and
    the real subscripts (`i*n + j`, `j <= n`) are non-affine. Both verdicts block parallelization.
- A fresh fuzz run (seeds 100–159, 1,356 loops, 319 SAFE) has no false SAFE.

### 2026-10-12 — Phase 1.5 adversarial review: two false SAFE through K&R calls, fixed

**Decision:** A fresh-context review found two false SAFE verdicts, each confirmed at runtime with
`check_parallel.sh`. Both are calls to unprototyped (K&R) functions. With no prototype, nothing is
converted at the call site, so the argument's value is not the parameter's value:
- `kr(p, k) long *p; signed char k;` called as `kr(a, i)`. Here `k` is really `(signed char)i`, which
  repeats every 256 iterations, but the summary composed `a[i + 128]`.
- `kr3(p) char *p; { p[8] = 1; }` called as `kr3(&a[2*i])`. The callee steps over bytes, but the
  offset was composed in `long` elements as `a[2i + 8]`.

Both loops were UNSAFE under `-ipa=coarse`, so Phase 1.5 introduced them.

**Fix:** `usableArg()` in Summaries.cpp is now the only place a parameter's argument is looked up.
An argument is substituted only when both hold:
- the callee is prototyped, both at the definition and at the call;
- the argument's type equals the parameter's type, up to qualifiers.

Otherwise every access through that parameter, and every subscript or row length using it, is
non-affine (UNKNOWN). Both reproducers are pinned in `tests/summaries.c` (`k_kr_narrow`, `k_kr_bytes`)
and run in its runtime driver.

**Also from the review:**
- Precision losses, recorded for later:
  - One callee reached at two sites with different loop lengths loses its loop variable's range
    (`mergeRange`). Renaming callee variables per site would fix it.
  - A callee range bounded by the caller's inner loop variable is UNKNOWN.
  - `&s[i].x` arguments are rejected.
  - Some overlapping `<=`, `!=` and descending callee loops are UNKNOWN rather than UNSAFE, which
    still blocks.
- Code quality: the "indexes with global" reason now says "not one of its parameters", because the
  symbol may also be a callee's static. The recursion stub is set once, in the constructor.
- Checked correct by the reviewer: static locals are never privatized; global arrays; a reassigned
  pointer parameter; `&scalar` and `&struct` arguments; returned or loaded pointers; `_Bool`, enum and
  unsigned row lengths; mixed 1-D/2-D shapes; transitive remapping; overlapping same-callee sites;
  triangular ranges; mutual recursion.

**Evidence after the fix:**
- 12 lit tests pass.
- `check_parallel.sh` passes for summaries.c (30 runs), dependence.c (30) and scalars.c, at -O2
  and -O0.
- Both reproducers are UNKNOWN.
- Fuzz seeds 1–15 and 300–339: no false SAFE.

### 2026-10-13 — Phase 1.6: aliasing made explicit instead of assumed

**Decision:** New `src/analysis/AliasAnalysis.{h,cpp}` removes the soundness hole documented in
`SafetyAnalysis.h` since Week 2. Accesses through two differently named bases used to be assumed
disjoint. `f(long *a, const long *b)` writing `a[i] = b[i + 1]` was SAFE, yet with `b == a` it is
`a[i] = a[i + 1]`. Now DependenceTest asks an oracle about every pair of differently named bases
where one is written:
- **Distinct:** two named objects; a pointer parameter against this call's own automatic objects; a
  `const` object; or a static/global object whose address never escapes, meaning every use reads,
  writes or directly subscripts it by name. This counts only when all uses are visible: a static
  local, a `static` global, or any global under `-whole-program`.
- **Types:** element types that C's strict-aliasing rule keeps apart (never char, void or records).
  This is the same assumption AffineAccess already makes.
- **Restrict:** either base is a `restrict` pointer parameter.
- **Callers:** every call of the function passes disjoint objects. Callers' own parameters are
  proven the same way, up to 3 levels. This needs all calls visible: the function is `static` (or
  `-whole-program` is given), its address is never taken, and the calls are prototyped.
- **Unproven:** the tool builds a run-time check that the byte ranges the loop touches through the
  two bases don't overlap.
  - Each subscript's extremes come from the loop's and inner loops' ranges (`subscriptBounds`, the
    same arithmetic as Banerjee). Multi-dimensional and delinearized accesses are linearized with
    their row lengths.
  - The test is integer arithmetic on `__INTPTR_TYPE__`, so it forms no out-of-bounds pointer and
    compares no pointers across objects.
  - It is conjoined into `if(parallel: ...)` under every policy. A false check runs the loop on one
    thread.
  - If no range can be computed, the loop is UNKNOWN.

A pointer parameter can also point at a global the loop reads by name, so non-array, non-const
globals read in the loop or in a reachable callee join the accesses as one-element reads.

**User decisions (2026-10-13):**
- GPU offload needs a static proof. A runtime-checked loop stays on the host: a false `if(target:)`
  still runs teams/parallel on the host, and overlapping arrays can't be mapped as separate regions.
- The caller proof covers only `static` functions, unless `-whole-program` says no other TU calls
  this file's functions.
  - `scripts/build_and_run.sh` passes `-whole-program`, because the benchmarks are complete programs.
  - So do the RUN lines of `profitability_cases.c` and `interlock.c`, to keep their GPU coverage.
- `-alias=assume` keeps the old assumption as the ablation baseline. It is byte-identical to `70764bd`
  on all 16 fixtures and benchmarks.

**Fixture changes:**
- Lines added only. The generator now pins `alias :` and `alias guard:` (the field regex needed
  `\s*`).
- Across the old fixtures: 35 pairs checked at run time, 14 proven by callers, 11 by element types.
- With `-whole-program`, every verdict in the benchmarks and GPU fixtures equals HEAD's.
- One loop was briefly SAFE → UNKNOWN (`dependence.c`, a `static double t[64]` declared in the loop
  body). It is SAFE again through the escape rule, because `t` is only ever subscripted.

**New fixture `tests/alias.c`:** run-time checked (two parameters, delinearized rows, a parameter
vs a global array, a parameter vs a global scalar, a static function with one overlapping call);
proven (restrict, element types, callers); UNKNOWN (prefix sum: the inner range depends on `i`).
`eval/runtime/alias_main.c` calls every checked loop with **overlapping** arguments too: `b == a`,
rows shifted by one, `p == g_arr`.

**Evidence:**
- 13 lit tests pass.
- `check_parallel.sh` passes on alias.c, dependence.c, summaries.c (30 runs each) and scalars.c, at
  -O2 and -O0.
- Mutation checks: with `-alias=assume` (no guards), alias.c mismatches on run 1, and the fuzzer
  finds 8 mismatches in seeds 1–15.
- The fuzzer now repeats its differential run with `B == A`, `B == A + 1` and `C == B - 1`. Seeds
  1–15 and 100–159 are clean.

**Precision cost:** fuzz seeds 1–15 go from SAFE 87 to 79. The lost loops read a non-affine subscript
(`B[i % 3]`, `A[i * n + j]`, `h_get(p, o)`) of a pointer that could be the written one. No range
means no check, and UNKNOWN is the honest answer. Possible follow-ups: bound non-affine subscripts
by the array's known size; check triangular ranges at their outer extremes.

### 2026-10-13 — Phase 1.6 adversarial review: four wrong guards, one contract hole, fixed

**Decision:** A fresh-context review found these, confirmed by runtime mismatch or compile error:
1. **A shadowed parameter.** A base reached through a resolved local pointer (`long *x = a;` then a
   block with its own `long *a`) was named `a` in the guard, which meant the inner local at the
   pragma. Runtime mismatch.
2. **A global reached only through a callee:**
   - declared after the loop, the emitted pragma didn't compile (`use of undeclared identifier`);
   - shadowed by an enumerator, the guard silently compared against 0. Runtime mismatch.
3. **A global pointer read by name was sized as its pointee** (1 byte for a `char *`), not as the
   8-byte variable. `c` legally pointing into it raced. Runtime mismatch.
4. **`-whole-program` also made external globals "never escaping".** That is stronger than the flag's
   contract: another TU can take `&g`.
5. **Types proof:** `void *` against `long *`, and `const long *` against `long *`, were called
   incompatible element types. Compilers' TBAA treats these as aliasing. Runtime mismatch.
   `long` against `long long` overlapping is ISO undefined, but the overlap is real in practice.

**Fixes:**
- Every name a guard writes must mean its declaration just before the loop. That covers bases, the
  symbols and enclosing-loop variables in their subscripts, row lengths, and the symbols in the used
  ranges. Nothing else in the function (a variable, enumerator, typedef or function, in any block)
  may share the name, and a global must have a declaration before the loop. Otherwise there is no
  check and the loop is UNKNOWN.
- A by-name access (no expression) is sized by the variable's own type.
- The never-escapes proof is limited to static locals and internal-linkage globals.
- Any two pointer element types, and integers of the same width, may alias.
- Quality: identical non-affine guard pieces are deduplicated, and `+1` is applied after the cast to
  `__INTPTR_TYPE__`.

All review cases are pinned in `tests/alias.c` (`k_shadowed_param`, `k_late_global`,
`k_enum_shadow`, `rt_global_ptr`, `rt_void_ptrs`, `rt_same_width`). The driver calls the
checked ones with overlapping arguments.

**Fuzzer harness bug found on the way:** the aliased differential variants reused the disjoint run's
valid parameter combos. But aliasing changes control flow: seed 531, `C == B - 1`, took a branch
that wrote `H[10][0]` past `H`, and that UB differed at -O2. The instrumented build now also runs
each variant, with the aliased parameter's region set to the buffer it points into, and each variant
is differential-tested only on its own valid runs.

**Evidence:**
- 13 lit tests pass.
- `check_parallel.sh` passes on alias.c, dependence.c, summaries.c (30 runs) and scalars.c.
- Without guards (`-alias=assume`), alias.c and fuzz seeds 1–15 still mismatch, so the mutation
  checks still bite.
- Fuzz seeds 1–15 and 500–539 are clean.
- `-alias=assume` is byte-identical to `70764bd` on all 17 fixtures and benchmarks.

**Precision losses the review noted, not fixed:**
- A parameter reassigned before the loop is BaseMayAlias.
- A static-local buffer can't be named in a guard.
- `long (*a)[m]` VLA rows aren't linearized.
- A callee loop bound by a global is unbounded.

### 2026-10-16 — Phase 2.1: map() sections from the subscripts' ranges, collapse(2), scalar maps

**Decision:** New `src/analysis/DataRegions.{h,cpp}` (`RegionPlanner`) sizes every GPU `map()` from
the index ranges the loop's accesses actually reach. The Phase 1.3 interlock (GPU only for loops
whose accesses are all `base[i]`) is lifted: a loop goes to the GPU when every base gets a section
and no callee reaches memory a `map()` can't name. `src/analysis/SourceText.{h,cpp}` holds the
expression printing and the "can this name be written before the loop" check, moved out of
AliasAnalysis (byte-identical refactor).

**A latent bug this fixes.** The old regions mapped a never-read array `from` even when the loop
writes only some of its elements (`if (c[i]) y[i] = v`). On a device with its own memory that
copies uninitialized device memory over every element the loop left alone. It never showed because
every run so far was host-only. Confirmed: hand-editing the new `tofrom` back to `from` in
`tests/maps.c` (`cond_write_g`) gives a mismatch on the host-offload device. The descending-loop bug
from the Phase 0 review is fixed too: `benchmarks/loop_shapes.c`'s countdown maps `out[0:65536]`,
not `out[0:0]`, and the degrade-to-CPU path only remains under `-maps=bound`.

**How a section is built** (header comment of `DataRegions.h` has the full rule):
- Each subscript's smallest and largest value over the loop's and inner loops' ranges
  (`subscriptBounds`, as for the Phase 1.6 overlap checks), on the outermost dimension.
- **Object** (array with constant extents): clamped to `[0, extent)`, no further conditions.
- **Pointer** (`p[lo:len]`, a linear `a[lo:len]` for delinearized `a[i*n + j]`, or `m[lo:len][0:M]`
  for a pointer to rows): mapping copies every element of the section, so both ends must be
  elements the program surely touches. Only *exact* accesses define them: on every iteration (no
  `if`, `?:`, `&&`/`||`, `switch` on the way; callees without early exits) with every loop variable
  stepping ±1 over its whole range (`IVRange::Exact`). Every other access must lie inside, by a
  constant offset. The ends are reached only if the loops run, and the lowest index must be >= 0:
  those conditions are the **map guard**, conjoined into `if(target:)` under every policy (false
  runs the region on the host, where nothing is copied).
- **Direction:** `to` if never written; `from` only if never read and one exact plain write spans
  the whole section; otherwise `tofrom`.
- Reduction and lastprivate scalars get `map(tofrom: s)`, so reductions can now go to the GPU.

**collapse(2)** (`markCollapsible`, GPU pragma only): a perfect two-level nest, both loops
recognized and SAFE on their own (the outer verdict excludes dependences between outer iterations,
the inner one those within one), the inner range exact and rectangular with bounds fixed during the
nest (AffineAccess's symbols), no inner run-time alias check, and the inner variable not
lastprivate. The CPU pragma doesn't collapse: it can cost the inner loop its vectorization, and the
model has no term for parallel width. The driver now computes every loop's safety before reporting
any, since the outer loop's decision needs the inner verdict.

**Cost model:** constant-trip inner loops' operations are multiplied by their trip count, and
callees are counted at their call sites (memoized, recursion-guarded); `compute_heavy`-style helpers
are no longer 4 ops. Bytes per iteration and transfer size come from the section sizes when they are
constant (fixes the descending pricing). Per-iteration units are no longer floored at one: an inner
loop over `g[i][j]` touches one row per run, not per iteration (that floor briefly flipped
`dependence.c`'s inner `grid2` loop to CPU_PARALLEL for the wrong reason).

**Fixture changes** (all of the allowed Phase 2 kinds; safety verdicts unchanged):
- `collapse :` lines and `map guard:` lines added (the generator now pins both).
- Loops the interlock declined now show their section and go GPU where the model says so
  (`interlock.c` shifted/delinearized/2-D cases), or a sharper decline reason (`a[i * 8]` passed on,
  a VLA row, a conditional access, index -4 below the pointer, a callee reaching a global).
- `dependence.c` `scale_grid` outer loop: SEQUENTIAL → CPU_PARALLEL, from the inner-trip costing
  (192 ops per row, not 3).
- `loop_shapes.c` countdown: `out[0:0]`/`in[0:0]` → `[0:65536]`.

**New fixture `tests/maps.c`** + `eval/runtime/maps_main.c`: conditional writes (pointer: no GPU;
global: `tofrom`), full / strided / shifted writes, a conditional shifted read (declined), a
countdown, a clamped global part, rows, delinearized, inner dependence / triangle / `j` read after
(no collapse), one column of each row (`tofrom`), integer reduction, lastprivate, and a callee
writing a row through `&a[i*m]`. The driver fills every output with random values first and runs
each symbolic loop with n = 5000, 1 and 0 (guard false).

**Separate-memory runtime check:** `OFFLOAD=1 scripts/check_parallel.sh` rewrites with `-policy
naive` and builds with `-fopenmp-targets=<host>-unknown-linux-gnu`, run with
`OMP_TARGET_OFFLOAD=MANDATORY`. LLVM's host plugin gives target regions memory of their own, so a
short section or a wrong `from` changes the output (confirmed by hand mutations: `from` for
`tofrom` mismatches; a section one short corrupts the heap). Linux only (`liboffload-22-dev`); CI
runs it on all five runtime fixtures, and `eval/docker/Dockerfile` runs it on a Mac.

**Bug found on the way:** a loop whose whole body is one call without braces (`for (...) f(...);`)
never counted the call as unconditional (the parent walk started above its stop node), so every
callee access was declined. Fixed in `Unconditional`.

**Evidence:**
- 14 lit tests pass; `check_parallel.sh` passes on all five runtime fixtures (CPU, 10 runs, -O2
  and -O0) and with `OFFLOAD=1` (47 target regions on the host device, 18 of them in maps.c).
- Fuzz seeds 1–15 clean.
- NVPTX device compile (`--offload-device-only -S`) of every fixture and benchmark rewritten with
  `-policy naive`: about 100 target regions, all compile.
- `-maps=bound` is identical to `eeb8734` on 22 files under four flag sets, except for where the
  casts sit in run-time check text (the review fix below changes Phase 1.6's guards too).
- GPU-eligible loops across fixtures and benchmarks (`-policy naive`): 36 → 122.

**Precision limits, not fixed:**
- A pointer written or read only under a condition gets no section (common: `if (x[i] > 0) y[i] =`).
  Declared array sizes (Phase 2.5 item 3) would bound it.
- Strides other than ±1 are not exact, so `a[2*i]` written with `i += 2` is declined.
- An inner loop's per-iteration bytes, when its section isn't constant, are charged a whole row.
- Object sections with symbolic ends carry `?:` clamps; correct, but long.

### 2026-10-16 — Phase 2.1 adversarial review: four wrong sections, fixed

**Decision:** A fresh-context review wrote about 30 adversarial probes and ran them on the host-offload
device (Docker, `OMP_TARGET_OFFLOAD=MANDATORY`) against sequential builds. It found four bugs, each
a wrong result or a crash:
1. **`from` over an Object when the covering write's inner loop runs zero times.** In
   `for (i < n) for (j < m) g[i] = ...`, the section `g[0:n]` doesn't depend on j, so `m = 0`
   copied device garbage over `g[0..n)`. The planner only required the loops around an end-defining
   access to run for *pointer* layouts. Now a write that proves `from` puts the analyzed loop and
   every loop around it into the map guard (`n >= 1 && m >= 1`), for every layout. A loop with a
   constant empty range now declines instead of being skipped.
2. **Unsigned arithmetic in sections and guards.** `asIntPtr` cast the finished expression,
   `(intptr)(n - k)`, so the subtraction happened in `unsigned` and wrapped for `n < k`: the guard
   came out true and the section was ~2^32 elements (abort). Now each variable is cast before any
   arithmetic, `((intptr)n - (intptr)k)`. The same function prints Phase 1.6's overlap checks, so
   they change text too (fixture lines changed only in cast placement).
3. **Unsigned clamps on an Object.** `(lo < 0 ? 0 : lo)` and `hi - lo + 1` stayed unsigned: a
   zero-trip loop over an unsigned `n` mapped all of `G` `from`. A bare variable is now written as
   itself only when it is a signed integer; otherwise it is cast.
4. **`_Generic`'s controlling expression counted as evaluated.** `b[i + 1000]` inside it widened
   `b`'s section past the object (SIGSEGV against a guard page). `Unconditional` now accepts only the
   selected association of a `_Generic` and the chosen side of `__builtin_choose_expr`.

Also: the `map guard:` report line is now printed only for SAFE loops.

All four are pinned in `tests/maps.c` (`cover_inner`, `unsigned_ptr`, `unsigned_obj`, `generic`), and
the driver runs them with the failing arguments (`m = 0`, `n < k`, `n = 0`). Dropping `m >= 1` from
`cover_inner`'s guard by hand gives a mismatch. All 22 runnable review probes now match the sequential
build.

**Not fixed (noted):**
- A descending loop with a symbolic bound is still priced with the bound as its trip count. That is
  the Phase 0 issue; it now reaches the GPU path, where the map guard keeps it correct. The cost
  guard (`lo >= 256`) is meaningless there. This belongs to the Phase 2.3 calibration work.
- Guards can be redundant (`lo >= 0 && lo >= -1`), and with unsigned symbols some are constant.
- Object and Rows sections rely on C's rule that a subscript stays inside its own dimension, as
  the dependence test does.


### 2026-10-16 — Phase 2.1 fix: overlapping read-only bases can't both be mapped

**Bug (found while designing 2.2, after 2.1 was pushed):** a GPU loop that only reads two pointers
mapped each with its own section: `c[i] = a[i] + b[i]` gave `map(to: a[0:n]) map(to: b[0:n])`.
Called with `b == a + 1`, the two sections partly overlap, and libomptarget refuses to extend a
mapping: "failure of target construct while offloading is mandatory", the program aborts. This
happens even with every parameter `restrict`: restrict keeps memory apart only when it is modified.
Phase 1.6 only asked about pairs with a write, and Phase 2.1 required a static proof only for those.

**Fix:** RegionPlanner now asks AliasAnalyzer about every pair of read-only bases. Without a proof
that holds for reads (distinct objects, element types, every caller), the loop gets no map() and
stays on the host. `restrict` alone doesn't count. Under `-alias=assume` the check is skipped, as
for the other pairs.

**Evidence:** no existing fixture or benchmark verdict changed. `tests/maps.c` `read_pair` is called
with `b == a + 1` by the driver, and the separate-memory check (`OFFLOAD=1`) passes on all five
fixtures.

### 2026-10-16 — Phase 2.2: data regions kept on the device (`target data` hoisting)

**Decision:** New `src/analysis/Hoisting.{h,cpp}` (`HoistPlanner`). Without it, every GPU loop copied
its sections in and out each time it ran. A loop inside a time-step loop paid the transfer every
step, and two kernels in a row shipped the same array back and forth. A region R now gets one
`#pragma omp target data` holding the hull of the sections its GPU loops map. R is either an
enclosing loop the tool leaves sequential (for/while/do) or a run of statements in one block, which
is wrapped in `{ }`. The loops keep their own `map()` clauses; with the data present they copy
nothing, and the region stays correct even if it never activates.

**User decisions (2026-10-16):**
- Host code that touches mapped data gets `target update` (not refusal).
- Both region shapes (enclosing loops and statement runs).

**One condition for everything.** C is the conjunction of the loops' map guards and their cost
guards repriced without transfer (`ProfitabilityAnalyzer::priceResident`). It is the region's
`if(C)`, every GPU loop's `if(target: C)` (their own cost guards are dropped), and every update's
`if(C)`. Every name in C is unchanged in R, so C has one value per region entry:
- C true: every loop runs on the device with resident data.
- C false: nothing is mapped and every loop runs on the host, on host data.

So no loop can run on the host while the device holds the current copy.

**When R is refused** (each refusal is reported on the loops, even if a smaller region inside then
succeeds):
- A name in a section or in C changes in R. That covers assignment, `++`, address taken anywhere in
  the function, a global a call in R may write, and a local declared inside R or out of scope. Bases
  count too, so a pointer swap is refused.
- Two mapped bases may overlap (static proof needed; `restrict` only for a pair with a write).
- Host code uses a mapped base other than to subscript it, reaches memory through a loaded pointer,
  calls something that accesses memory through a pointer, or calls a function without a body while a
  mapped base is global.
- Host code touches another pointer not proven apart from the mapped ones.
- A loop/branch condition around the GPU loops touches mapped data.
- Host code touching mapped data sits outside a `{ }` block, or can jump out of itself.
- R has a return/goto; a run has break/continue leaving it, or declares something used after it.
- The function has any goto.
- The GPU loops run only once per entry, or map no arrays.

**Which loops join:**
- Loops already GPU, and loops whose resident pricing picks the GPU (under `-policy naive`, any loop
  that can be offloaded).
- Then, to a fixpoint, every loop that can be offloaded and touches the mapped arrays. A host loop
  on resident data would read stale values.
- Under `-policy all-cpu` nothing is hoisted.

**Region maps:**
- `to` for read-only bases, `tofrom` for written ones.
- Never `from`: a loop that would have written the whole section may not run on this entry (see
  the review entry below).
- Hulls (`hullSection` in DataRegions): an array object maps whole. A pointer maps from the lowest
  first unit to the highest last one, merging ends that differ by a constant.

**A Clang 22 bug worked around:** a `?:` inside an array section of `target data` produces invalid
IR ("Instruction does not dominate all uses" / "Invalid instruction with no BB"). The same section
on `target teams` and inside `target update` compiles. A hull with a `?:` now has its ends declared
as `const __INTPTR_TYPE__ p05_loN, p05_lenN` in an extra `{ }` before the region, with names unused
in the translation unit. Found when `dependence.c`'s `d2_two_row_lengths` hoisted two sibling
loops with different row lengths.

**Two bugs found while building it:**
- Under `-policy all-cpu` the planner forced loops onto the GPU: hoisting now runs only for gated
  and naive.
- A region whose loops map no arrays emitted a `target data` with no `map()`, which is invalid.

**Fixture changes:**
- New `data region` lines, with wildcarded line numbers: the generator's line numbers are the
  stripped copy's.
- `nests.c`: `inside_while`, `inside_do` and `shadowing` loops go CPU_PARALLEL → GPU_OFFLOAD inside
  a region, because their data now stays resident across the enclosing loop. The approved Phase 2
  causes for a target change on a SAFE loop list map extents, the interlock, inner-trip costing and
  calibration. Hoisting is a new cause, flagged to the user.
- `dependence.c` `d2_two_row_lengths`: the sibling inner loops share a region per outer iteration.
- No safety verdict changed.

**New fixture `tests/hoist.c`** + `eval/runtime/hoist_main.c`:
- **Hoisted:** jacobi time steps, a two-kernel pipeline, a host residual read (`update from`), a
  host boundary write (`from` + `to`), globals under a while loop.
- **Refused at the outer level:** `n` changing (`shrink`), an array passed to a host function
  (`escape`), a while condition reading mapped data (`cond_reads`). In each the kernels inside still
  share a smaller region.
- **Refused outright:** maybe-aliased bases (`maybe_alias`); a pointer swap, already refused by
  Phase 1.6.
- **No region:** a single GPU loop run once.
- The driver runs each at n = 20000, 9000, 3, 1 and 0.

**Evidence:**
- 15 lit tests pass; CPU `check_parallel.sh` passes on all six runtime fixtures (10 runs, -O2/-O0).
- `OFFLOAD=1` (separate device memory) passes on all six.
- Hand mutations on the host device all mismatch: dropping the `update from` before the residual
  read, dropping the `update to` after the boundary write, and forcing one jacobi loop to the host
  (`if(target: 0)`) inside an active region.
- NVPTX device compile of every fixture and benchmark under gated and naive passes.
- `-hoist=off` is byte-identical to `76ec4c7` on 23 files under four flag sets.
- Fuzz seeds 1–15 clean; benchmark outputs unchanged.

**Limits, not fixed:**
- Restrict counts for a read-only pair only with a write in the same loop (`pipeline` originally
  read `a` and `b` in its second loop and lost GPU offload). A loop elsewhere in the function
  writing every overlapping element would also make restrict hold.
- Host code that passes a mapped array to any function refuses the region. The callee's accesses
  are known (Phase 1.5 summaries), so a precise update set is possible.
- No amortization pricing yet: a region is hoisted when its loops run at least twice and one of
  them prefers the GPU with resident data. The transfer saved is not compared with the update
  traffic added (Phase 2.3).
- A `while` time-step loop around loops over pointer parameters is refused: whether it runs can't
  be tested before the region. Over arrays with constant extents it is fine.
- A local or global pointer as a mapped base (`double *u = malloc(...)` in `main`) refuses the
  region. AliasAnalyzer's proofs cover parameters and objects, not what such a pointer holds.

### 2026-10-16 — Phase 2.2 adversarial review: ten bugs, seven of them stale data, fixed

**Decision:** A fresh-context review ran about 25 probes on the host-offload device against
sequential builds. Every runtime difference was checked with `-hoist=off` (correct there), so all
were caused by 2.2. Fixes:
1. **A host-called function that offloads loops of its own** found the mapped data present and used
   the device's copy while the host changed its own. Host code calling a function (or anything it
   reaches) with a GPU-capable loop now refuses the region.
2. **Pointers loaded from memory** (`s.d[3]`, `ptrs[0][4]`) were taken for the storage of `s` or
   `ptrs`. The walk stripped `LValueToRValue` casts. `rootOf` now follows only an array decaying
   to a pointer or a pointer variable read by name; anything loaded or computed refuses.
3. **Local and global pointer variables** (`double *p = a + 1`) were "distinct" from the mapped
   parameters, because AliasAnalyzer classes every non-parameter as an object. Host code using
   such a pointer refuses; so does a mapped base that is one.
4. **A name in C changed through a pointer** (`*np = 4` with `np = &n` set in another function):
   the address check looked only inside the function. A global whose address is taken anywhere in
   the translation unit, or anything volatile, can't be in C.
5. **`longjmp` / `exit`** inside the region skipped its end, so the host never got the device's
   results. A call (or anything it reaches) that is `noreturn` or in the exit/longjmp family refuses.
6. **Region-level `from`** copied device garbage back when the writing loop didn't run on that entry
   (`steps = 0`, or the writer under an `if`). Dropped: written bases are `tofrom`.
7. **A hull over memory the program doesn't own:**
   - A GPU loop under an `if` that wasn't taken (`m = 1 << 28`) segfaulted.
   - A zero-step time loop with NULL arrays mapped NULL.
   - Fix: every GPU loop must run on each entry. On the way to the region there may be only blocks
     and loop bodies.
   - For pointer bases, each `for` loop around also adds its first test to C, e.g.
     `(int)(0) < (steps)`; a `while` loop around refuses. Arrays with constant extents are always
     owned, so they need neither.
8. **`#pragma clang loop` / `#pragma unroll`:** a pragma inserted between the hint and its loop
   doesn't compile. The rewriter now declines such loops, and the planner never makes a hinted loop
   a region. The loop-pragma half predates 2.2 (Phase 0 rewriter).
9. **A `typedef` (or tag) in a wrapped run** was hidden from code after the new `{ }`. Runs that
   declare anything but variables refuse.
10. **Functions without a visible body:** one in another file read the mapped array through a
    pointer stashed in a global, so the host read stale data. Host code may call a function without
    a body only if it is declared in a system header (a library function reaches memory only
    through its arguments, which are checked like any host code) and gets no function pointer. As a
    side effect, `printf` with global arrays no longer refuses a region.

Also: the planner's model of which loops the rewriter annotates now mirrors `rewriteLoop` exactly
(a CPU verdict with `!CpuBeatsSeq` is declined there).

**Pinned in `tests/hoist.c`:** `calls_offloader`, `loaded_ptr`, `local_ptr`, `escaped_bound`,
`zero_steps` (also called with NULL arrays and no steps), `under_if` (with the never-taken branch's
`m = 1 << 28`), `typedef_run`, `hinted`. The driver runs them at every size. All review probes now
match the sequential build. The earlier hand mutations (missing `from`, missing `to`, a loop forced
to the host) still mismatch.

**Noted, not fixed:** when a region can't be placed because a location is in a macro, its loops
keep `if(target: C)` and their forced GPU target. They stay correct (their own maps), but the
report then describes a region that wasn't emitted.


### 2026-10-16 — Phase 2.3: measured machine model, transfer amortization, startup costs

**Decision:** The cost model's machine parameters can now be measured, and two missing terms
are priced. There are three parts:
- `-machine=<file.json>`, written by `eval/calibrate/`.
- A data region's transfer is shared across its kernel runs, replacing Phase 2.2's "no transfer
  at all".
- The once-per-process startup costs of the OpenMP runtime and the device.

Without `-machine` the startup costs are 0, so default output only changes where hoisting
changed (below).

**User decisions (2026-10-16):**
- **Startup costs:** priced only when the file defines `main` (the whole program is visible), split
  evenly across the constructs that pay them. In other files they are reported, not priced.
- **No GPU:** a machine file without a `"gpu"` section disables GPU offload (the M4).
- **Region transfer:** charged as an equal share per kernel run. A trip count unknown at compile
  time counts as 1 run.

**Machine files** (`Profitability.cpp`, `machineModelFromFlags`):
- Values resolve as defaults, then the file, then any machine flag given explicitly.
- Every field of a section is required. An unknown key, a negative or non-finite value, or a
  non-integer `cores` is an error, not a silent default.
- The report names the file (`machine: m4 (machine/m4.json)`).
- Format and method: `eval/calibrate/README.md`.

**Calibration** (`eval/calibrate/calibrate.{c,py}`, `eval/colab/calibrate.ipynb`):
- **What's measured:**
  - triad bandwidth, 1 thread and all threads;
  - an arithmetic kernel, 1 thread and all;
  - an empty `parallel for`;
  - the first `parallel` in a fresh process;
  - on the device: an empty kernel, the first `target`, `target data map(to|from)` from 1 KiB
    to 256 MiB (fitted as latency + bytes/bandwidth), triad, and the arithmetic kernel.
- **Counted like the model:** bytes and ops follow `Profitability.cpp`. The triad touches 24 B per
  element.
- **A methodology bug, caught:** the first arithmetic kernel was a counted loop. The model counts
  its `k++` as an op, but it costs almost nothing, so the measured rate came out about 1.5×
  higher than for plain arithmetic. It is now 64 multiply-adds written out, 128 ops, which
  `p05tool` itself reports for that loop. This was a choice of method, not tuning:
  `compute_heavy`'s measured time was looked at only afterwards.
- **The Colab notebook:** the repo is private, so the notebook can't clone it. It is generated by
  `make_notebook.py` and carries both files. Its `--gpu` path was exercised on LLVM's host-offload
  device in Docker; whether it runs under `nvc` is still open.

**M4 (`machine/m4.json`) against the built-in defaults:**

| Parameter | Default | Measured |
|---|---|---|
| Per-thread throughput | 4 | 31.7 G ops/s |
| Cores | 8 | 4 |
| DRAM | 20 GB/s | 96 GB/s |
| Single-core share | 0.25 | 0.905 |
| Thread start | 5 µs | 23.7 µs |
| Runtime start | none | 48 µs |

- **Cores:** 10 threads are worth about 4 single threads. `schedule(static)` hands the six
  efficiency cores equal chunks, and they finish last.
- **Decisions on the benchmarks:**
  - `saxpy` becomes SEQUENTIAL. This agrees with Day 20's measurement that the threaded version
    was slower.
  - `compute_heavy` stays CPU_PARALLEL. The model gives 165 µs sequential and 113 µs threaded.
    Measured today: 212 µs and 97 µs (min of 7). The ordering is right; the sequential estimate is
    about 22% low.

**A false guard and startup:** a first `parallel if(c)` with c false at run time costs about 1 µs on
the M4. On Linux libomp in Docker it costs about 70 µs of the 400 µs startup. So whether a false
guard avoids the runtime's start depends on the platform. The startup split assumes it doesn't
(an upper bound).

**Transfer amortization** (`Hoisting.cpp`; the contract is in `Hoisting.h`):
- **What a region copies:** per entry, each base once in and once out if written, plus each
  `target update` section each time it runs. Its loops run so many times per entry.
- **Run counts:** a run count multiplies the constant trip counts between a statement and the
  region. A symbolic trip count is a t, and a ratio is taken at whichever of t = 1 and t → ∞
  costs more.
- **Loop K's price:** its own transfer times (copies per kernel run) / (its own map sections).
  This assumes the sections are about the same size.
- **Refused when any of these holds:**
  - the region copies more than the loops' own maps would;
  - a loop that chose the GPU on its own stops doing so at its share;
  - no loop chooses the GPU at its share.

  Candidates are still found with no transfer at all, the optimistic bound, so none is missed.
- The cost guards in C now come from these prices.

**Consequences:**
- **`nests.c`:** the loops that hoisting moved CPU → GPU in Phase 2.2 are back on the CPU. There
  were two, not the three the 2.2 entry names; a CHECK diff against `76ec4c7` shows two
  profitability lines. Apart from line offsets, the file now matches `76ec4c7`. This settles the
  question flagged in Phase 2.2 without a rule exception.
- **`dependence.c`:** the region at line 545 stays, with 0.5× transfer per run. Its guards rise
  from 8192 to 65536.
- **A time loop over a `steps` parameter is no longer hoisted under the gated policy** (it may run
  once, and then the region saves nothing). That was every gated region in `tests/hoist.c`. The
  file now RUNs with `-policy naive`, so the shapes of its regions are still pinned, and it gained
  one pin: the refusal when host code calls a function that offloads loops of its own. Whether a
  region pays for itself is now `tests/amortize.c`:
  - constant steps: hoisted;
  - parameter steps: not hoisted;
  - a host read every step: hoisted at 0.26×;
  - host reads and writes every step: refused at 604 copies against 200;
  - two kernels in a row: refused, since neither loop wins at its share (written bases map
    `tofrom`, so the region would copy 5 sections where the loops copy 4);
  - nested constant steps: hoisted.
- **Gated runtime check:** `eval/runtime/amortize_main.c` runs the gated rewrite on the
  separate-memory device (`POLICY=gated OFFLOAD=1`). It fails when the update before a host read
  is removed, or when a loop in a region is forced to the host. Both runs are now in CI.

**Startup costs** (`chargeStartup`, called before hoisting):
- **Constructs:** each outermost annotated loop: GPU, or CPU the model endorses.
- **The split:** each cost is split evenly across the constructs that would pay it, the loop
  itself counted in. That is divided by the loop's runs (constant trip counts around it), and the
  result is added to thread start or kernel launch, in the concrete and symbolic (guard) branches
  alike. Every loop is repriced until no target changes.
- **Tested in `tests/startup.c`** (`Inputs/startup.json`, 400 µs runtime and 100 ms device):
  - a lone CPU loop becomes SEQUENTIAL;
  - the same loop run 1000 times stays parallel;
  - a guarded GPU loop's guard rises to 2^21;
  - a 2^24-element GPU loop pays for the device even alone.

**Fixture changes:**
- `nests.c` and `dependence.c` changed because of amortization, a cost term (Phase 2 rule: target
  and guard changes on SAFE loops caused by calibration).
- `hoist.c` switched to `-policy naive`. It is a Phase 2.2 fixture, and its region lines now carry
  no cost guards.
- New: `amortize.c`, `startup.c`, `machine.test` (no GPU, no main, flag beats file, four bad
  files, `machine/m4.json` loads).
- `gen_filecheck.py` pins the `machine:` and `startup costs` header lines and each loop's
  `- startup (` line, and expands `%S` in RUN flags.

**Known limits:**
- **Symbolic step counts:** they count as 1, so a time loop over a parameter is never hoisted
  under the gated policy. A guard on the step count (`steps >= T`) would fix it, but needs a
  two-variable crossover.
- **Section sizes:** a region's sections are assumed alike in size, and a `target update` is priced
  as whole sections.
- **Construct counts:** they are taken before hoisting, so a loop hoisting moves to the GPU, and
  the region itself, aren't counted.
- **Startup charge per run:** an estimate, not a bound. Runs from calls inside other loops, and
  symbolic trips, aren't seen (too high). A guarded construct is counted although a false guard
  may skip the start (too low).
- **Ops weighted equally**, and the arithmetic rate comes from one kernel shape.
  `compute_heavy`'s sequential time is underestimated by about 22%.
- **No per-map latency term:** the fit keeps it in `raw`.
- **Still to do:** model-predicted vs measured choice accuracy, which is the evaluation's job.

**Colab T4 (`machine/colab-t4.json`, run by the user 2026-10-16 from the notebook):**
- **Host:** 2 vCPUs worth 1.27 threads (`cores` 1), 13.5 G ops/s and 13.4 GB/s.
- **Device:**
  - startup 159 ms;
  - empty kernel 8.8 µs;
  - host↔device 4.7 GB/s both ways (pageable host memory; PCIe 3 x16 nominal is 16);
  - 261 GB/s;
  - 194 G ops/s.
- **On the benchmarks:** every one comes out SEQUENTIAL, and `example` is threaded only above
  2^20. The 159 ms device startup is more than any of them saves in a run. That agrees with the
  Phase 0 spike: GPU 158 ms against 3.5 ms sequential, for the same reason.
- **The notebook ran unchanged under `nvc`:** it accepts the struct-member sections, and the
  device's startup shows inside `main`. `nvc --version` prints a blank first line, so the
  `compiler` field came out empty. `calibrate.py` now takes the first non-empty line, and the
  committed file says where the version came from.

### 2026-10-16 — Phase 2.3 adversarial review: one crash (from 2.1), four wrong decisions, test gaps, fixed

The reviewer found no wrong output caused by Phase 2.3 code. Every gated separate-memory run of
its own cases matched the sequential build.

**Crash, from Phase 2.1:** a target construct reached through a call from another construct.
- `maps.c` `callee_rows` was `target teams ... if(target: n >= ...)` and calls `scale_row`, which
  has its own `target teams`.
- When the outer guard is false, the inner `teams` runs inside a host `parallel`, which is
  non-conforming. libomp aborts (`th_set_nproc >= 1`), and the plain CPU build on the Mac
  segfaulted.
- The new `POLICY=gated OFFLOAD=1` run exposed it, because it is the first runtime check of the
  gated rewrite of `maps.c`.
- **Fix, `declineNestedConstructs` (Profitability.cpp):** a loop the rewriter would annotate,
  while a function it calls has a GPU loop of its own, is declined (SEQUENTIAL, with the reason
  pinned). The callee keeps its pragma, which serves every caller. A CPU `parallel for` reached
  from another construct is legal nesting and is left alone, so `-policy all-cpu` is unchanged.
- **Ordering:** it runs before and after the startup split. Declines are kept in the analyzer
  across repricing and never undone.
- **Hoisting:** it no longer moves a loop onto the GPU if it calls into a candidate loop's
  function or sits in one.
- `maps.c` `callee_rows` is GPU_OFFLOAD → SEQUENTIAL, a correctness fix. Gated `maps.c` now runs
  in CI.

**Wrong decisions, fixed and pinned in `tests/amortize.c`:**
- **Copy comparison:** it counted every site's own maps, including loops that would stay on the
  host and copy nothing.
  - This let a cheap loop be dragged onto the GPU in a region that copies 4 sections against 2.
  - Now only sites that pick the GPU at their share count, and they are priced first. Case:
    `drag`.
- **`break`:** a constant-trip loop with a `break` out of it was counted at its full trip, so a
  convergence loop's 1000 steps were assumed. Now it counts as unknown. Case: `converge`.
- **The ratio:** "monotone, so between t=1 and t→∞" was false. (2t+2)/(t²+100) peaks near t=10
  at 2.8× the ends. It is now the maximum over t = 2^0..2^30 and the limit. Case: `peak`, priced
  at 0.0549×.
- **Startup:** loops in functions `main` never reaches counted as constructs and lowered every
  share. Now only loops `main` can reach count.

**Not fixed, documented:**
- Startup counts are taken before hoisting. A loop hoisting moves to the GPU leaves the host
  constructs' shares stale.
- Only host constructs share the runtime's start, though a target construct starts libomp too.

**Test gaps closed:**
- **No GPU:** `machine.test` checks for any `GPU_OFFLOAD` with `--implicit-check-not`, over
  `profitability_cases.c`, `startup.c` (a symbolic GPU-worthy loop) and `amortize.c`
  (hoisting). Before, only the span up to the first match was checked.
- **Values come from the file:** `nogpu.json` thread start 7 µs.
- **A startup charge moves a symbolic guard:** `cpu_n` goes from 4096 to 65536.
- **The "chose the GPU on its own, not at its share" refusal:** `own_gpu`.
- **New loader errors:** a rate of 0 (it made every loop "GPU_OFFLOAD unconditionally") and a
  single-core share outside (0, 1].
- **Duplicate JSON keys:** still accepted (`llvm::json` keeps one).

**Calibration notes from the review:**
- `kernel_launch_us` comes from kernels with no `map` clauses. A hoisted loop's present-table
  lookups aren't priced.
- The README's ops command needed `-- -fopenmp`.

**Checks after the fixes:**
- lit 18/18.
- CPU runtime checks on all 7 fixture pairs.
- `OFFLOAD=1` in Docker under both naive and gated for all 7 (14 runs).
- The gated `maps.c` CPU build on the Mac.
- Amortize mutants (a deleted update, a loop forced to the host) both caught.
- Fuzz clean.
- NVPTX device compile of the new fixtures' rewrites.

### 2026-10-16 — Phase 2.3 follow-up: a step-count test lets time loops over a parameter hoist

**Decision:** the user asked to make a time loop over a `steps` parameter hoistable under the
gated policy.

**How it works:**
- When a region fails to pay at one step, every loop of unknown trip count around its kernels is
  a for loop stepping by one, with no `break` and with bounds writable before the region, then
  the region is priced again at t >= T for T = 2, 4, …, 2^20.
- The ratios are sampled over t = T·2^k and the limit.
- At the first T that pays, each such loop's `trip >= T` joins the region's condition C, for
  example `(__INTPTR_TYPE__)(steps) - (__INTPTR_TYPE__)(0) >= 2`.
- Below T, C is false and everything runs on the host, as for any false C.
- The names in the test go through the same invariance check as the rest of C.
- `while` loops, and loops with a `break`, still can't be tested, so they stay at one step.

**Choosing T:** the smallest T that pays is taken. A larger T would lower the size guard on `n`
(at T=2, the jacobi regions need n >= 65536). This is a choice, recorded here.

**Fixtures:**
- `amortize.c` `param_steps`: hoisted with `steps - 0 >= 2`.
- New `while_steps`: not hoisted.
- `converge` (a `break`): still not hoisted.
- `nests.c` `shadowing`'s inner loop: CPU_PARALLEL → GPU_OFFLOAD inside a region over the
  `n`-trip outer loop, with `n - 0 >= 4`. This is a target change on a SAFE loop caused by
  amortization pricing, allowed under the Phase 2 rule.
- Under gated, `hoist.c` now has 8 target regions (0 before), and its gated runtime check is in CI.

**Runtime coverage:**
- `amortize_main.c` gained n = 70000, so `param_steps`'s region, which needs n > 65536, actually
  activates. It also gained a `steps = 1` call.
- A mutant that drops the step test from the region's `if` only fails the gated runtime check:
  the region maps and copies back while the loops run on the host.

**Adversarial review of the step test (2026-10-16), one wrong output and one gap, both fixed:**
- **The step count read memory.** A count like `*s`, `p->steps` or `s[0]` passed the invariance
  check, which sees only the base name, so a write inside the region (`*s = 1`) flipped C midway.
  Later kernels then ran on the host over stale data, and the region's end copied the device's
  copy back. The runtime check showed the mismatch.
  - **Fix:** `exprText`, which builds every loop text in C (the first-test and the step test),
    now refuses member access, subscripts, `*`, assignments and `++`/`--`. Names only.
  - The first-test path had the same hole before; it was unreachable until now.
  - Case: `amortize.c` `deref_steps`, not hoisted.
- **The gap:** only ascending `<` step tests were pinned, so an off-by-one in the inclusive or
  descending text passed lit. The runtime check can't see it either, because C stays consistent
  and only the cost changes.
  - New cases: `incl_steps` (`steps - 1 >= 1`) and `down_steps` (`steps - 0 >= 2`). The driver
    calls each at 1–3 steps.
- **Not fixed:** one t still stands for every loop of unknown trip count (a pricing
  approximation; no failing shape found).

### 2026-10-19 — Phase 2.5 item 1: rejection taxonomy and verified hints

**Decision:** Every reason a rejected loop records now carries a fixed category
(`src/analysis/Rejection.h`, 18 categories). Where the analysis can guarantee that a source
change (or a flag) removes the reason, the reason also carries a hint with machine-readable
edits. The report gains `rejected :` and `hint :` lines under the existing reason lines. Reason
texts, their order and every verdict are byte-identical to before: a full-report diff over all
fixtures and benchmarks, under the default, `-ipa=coarse`, `-alias=assume` and
`-fp-reductions`, shows only the added lines.

**Categories are set where a reason is produced, not parsed from its text.** One exception: a
non-affine access's category comes from the reason AffineAccess wrote for it
(`nonAffineCategory`, next to the code that writes those strings). An unnamed base is
`unknown-base`. `indirect-subscript` means a subscript built from a loaded value that can change
between iterations (the load names an induction variable or a variable declared in the loop).
`AffineBuilder` records this as `ArrayAccess::Load`. It covers `a[idx[i]]`,
`k = idx[i]; a[k]` and `a[idx[i] & 7]`, but not `a[i * m->stride]`, which is an invariant load
and so `non-affine-subscript`. Two cases fall back to approximations:
- An access composed from a callee keeps only its reason text, so any "subscript reads memory"
  in it counts as indirect.
- A local assigned an index as a statement inside the loop (not as its initializer) counts as
  `non-affine-subscript`. The tool reports "k is modified inside the loop", not the load, so
  this undercounts indirect subscripts.

**Only two kinds of fixing hint, because only these are guaranteed:**
- `restrict` on a pointer parameter, for an alias pair that is Unproven with no run-time check.
  `AliasAnalyzer::proofAt` checks restrict only after Distinct and Types. Those look at the
  pointee and at objects, never at the pointer's own qualifiers. So once neither base is `Other`
  (reassigned or escaped), restrict on either one turns the pair into a Restrict proof.
  `restrictHint` picks the first base of the pair that is a pointer parameter. The edit goes
  in one of three places:
  - after the outermost `*` (`double *restrict b`, `long *restrict const b`,
    `long *restrict (b)`);
  - after `[` for array syntax (`b[restrict n]`);
  - before the name for a typedef'd pointer (`lp restrict b`).

  Under C89 it inserts `__restrict`. There is no hint for a declarator from a macro, an array
  typedef, or a typedef'd pointer whose name is in parentheses.

  The hint's wording states the real promise: "if no call lets what 'b' points to overlap
  anything else f accesses". Restrict holds for the whole function, so it also settles f's
  other pairs and drops their run-time checks.
- `-fp-reductions` for a refused floating-point reduction. That check is the only one the flag
  changes.

**One "enables analysis" hint:** for a callee with no visible body, "make the definition
visible". This is marked `[enables analysis]`, not `[fixes]`, because what the body does is
unknown. `tests/hints.c` shows the twin with a pure body becoming SAFE, but that is an example,
not a guarantee.

**No hint for real hazards:** carried scalars, proven array dependences, a scalar read after the
loop. Considered and rejected: "initialize `t` inside the loop" for a scalar read before it is
written. When liveness says it is read first, the value really is carried (or read after the
loop), so that edit would change the program's meaning.

**Verification:** `scripts/check_hints.py` runs the tool with `-reasons`. For every loop whose
reasons all have fixing hints (`hints : applying every hint above makes this loop SAFE`), it
applies the edits to a copy and re-runs the tool with the hinted flags. The loop must then be
SAFE. Results:
- Fixtures and benchmarks, before `tests/hints.c` was added: 21 fixable loops, 21 verified
  (`-ipa=coarse` too).
- `tests/hints.c`: 11 of 11 after the review fixes.
- Fuzzer programs, seeds 1–15: 12 of 12.
- Mutation checks, both caught by `tests/hints.test`: a wrong flag in the fp hint, and the
  restrict insertion at the declaration's start.
- Not caught, and unreachable: dropping the `Other`-role guard in `restrictHint`. AffineAccess
  already marks a reassigned parameter `BaseMayAlias`, so it never reaches an alias pair. The
  guard stays as a defensive check.

**Output:** `-reasons=<file>` appends one JSON object per loop: file, line, column, function,
safety, target, `fixable`, and reasons with category, text and hint/edits. It appends so that
several inputs share one file. `check_hints.py --json` writes per-category counts of rejected
loops, which is Phase 3's rejection breakdown. `-hints=off` drops the hint lines and keeps the
categories. `gen_filecheck.py` now pins the `rejected`/`hint` lines. Existing fixtures were not
regenerated, so they don't pin them yet; only `tests/hints.c` does.

**First look (fuzzer, seeds 1–15, `prog.c` only):** reasons by category are 519
unproven-dependence, 391 non-affine-subscript, 372 pointer-overlap, 234 array-dependence, 85
scalar-dependence, 40 live-out-scalar. Most pointer-overlap reasons do get a restrict hint, but
those loops usually have a second, unhintable blocker (often the non-affine access that left the
range unknown). So few loops are fixable outright.

**Adversarial review (2026-10-19):** 5 confirmed bugs, all fixed. None was a false "makes this
loop SAFE" line. The reviewer checked every `escalate` site and found that each pushes a
reason. Verdicts and reason texts matched HEAD.
1. `long *(b)`: inserting before the name gave `*(restrict b)`, which is invalid C. The edit
   now goes after the star.
2. `-std=c89`: `restrict` is not a keyword there. The hint now inserts `__restrict`.
3. The hint promised too little. It said "if a and b never overlap", but restrict promises
   more and also drops other loops' run-time guards in the same function (a caller
   `f(x, y, y+1)` met the stated condition but became UB). The wording now states the full
   promise.
4. A `#line` directive made `-reasons` name the presumed file, so `check_hints.py` silently
   skipped the loop. Records now give the real file, line and column.
5. `a[i * m->stride]` was counted as `indirect-subscript`. It now uses
   `ArrayAccess::Load` (above).

Also fixed: `check_hints.py` reports a FAIL instead of aborting when the hinted copy doesn't
compile, and writes that copy under a unique temporary name. Regression inputs:
- `tests/hints.c`: `r_paren_name`, `c_invariant_load`, `c_indirect_masked`, `c_modulo`.
- `tests/Inputs/hints_c89.c` and `tests/Inputs/hints_line.c`, run by `tests/hints.test`.
- `Inputs/` is now excluded from lit discovery.

After the review fixes: no report or verdict drift against HEAD, and every fixing hint verified
on fixtures, benchmarks and fuzzer programs. On the fuzzer programs, 18 rejected loops are now
`indirect-subscript`; before the `&`/`%` fix they were counted as `non-affine-subscript`.

**Finding for Phase 3 (not acted on):** no fixture or benchmark calls a libm function. `sqrt`,
`exp` and friends have no visible body, so a loop calling them is UNKNOWN (opaque-callee). In
PolyBench, `correlation`, `gramschmidt` and others call `sqrt`. A list of known side-effect-free
library functions (ignoring errno, which needs a stated assumption) is a separate decision.

### 2026-10-20 — Phase 2.5 item 3: bounds for non-affine accesses (values and declared sizes)

**Decision (user, 2026-10-20): both parts, each with its own ablation flag.** The plan said the
declared-size bound would recover the fuzz loops like `B[i % 3]`. It recovers none of them: every
such base is a pointer parameter of an externally visible function, so no size is known. What
recovers some of them is a bound on the subscript's value. The size bound is kept for real code
(PolyBench-style `static` kernels with `A[N][N]` parameters called with global arrays).

**(a) Value bounds** (`ValueBound` in `AffineAccess.h`, built by `AffineBuilder::bound`,
evaluated by `valueBounds` in `DependenceTest.cpp`; `-value-bounds=off`). A non-affine subscript
gets an inclusive [Lo, Hi] in loop-range terms, by C99 semantics in the operation's own type:
- `x % c`: |result| <= |c| - 1, and [0, |c| - 1] when x is unsigned or provably >= 0; x need
  not be bounded (`idx[i] % 8`).
- `x & c`, c >= 0: [0, c] whatever x is.
- `x / c` (c > 0) and `x >> c` (x >= 0 only): from x's range; `[0 or lo / c, hi]` when hi is
  symbolic.
- `x * y` with both ranges constant: the corner products.
- `+`, `-`, `c * x`, `-x`: interval arithmetic, but never in an unsigned type (it wraps).
- Narrowing or sign-changing casts pass only a `%` or `&` bound that fits the target type.
- Poisoned loops (an induction variable written in the body) drop the bounds. Accesses composed
  from a callee drop them too (they are in the callee's terms).

**(b) Size bounds** (`AliasAnalyzer::assignExtents` / `callerExtent`; `-size-bounds=off`).
`ArrayAccess::Extents` holds each dimension's declared extent: constant array types, and for a
pointer parameter's first dimension the size of the array *variable* every visible call passes
(same visibility rule as the Callers alias proof: `static` or `-whole-program`, never address
taken, prototyped calls; the caller's own parameter recursively). All calls must pass the same
size: a bound needs the largest, a map() section the smallest. [0, extent - 1] is used only when
no other bound exists, never for `&a[k]` (one past the end is legal) or a delinearized access.

**Consumers** (`accessBounds`, `accessRank`):
1. Alias run-time guards (`runtimeCheck`) for bounded non-affine accesses, e.g. `a[i] = b[i % 3]`
   checks `b + 24 <= a || ...`.
2. The dependence test: a pair with a non-affine access is independent when the two ranges
   provably don't meet in some dimension (`a[i + 8] = a[i % 8]`; the deps line counts "range").
3. map() sections: bounded non-affine accesses are mappable (clamped for an Object), and a
   pointer base the pointer rule can't map (a non-exact access, or an end that needs an inner
   loop to run that no test can show, the triangular case) is planned again as an Object of its
   extent (the Try loop in `RegionPlanner::plan`, which restores the plan state first).

**Report:** a non-affine access line ends with `; in [lo, hi]...` when every dimension is
bounded. That is the only change to existing fixtures (four lines in `affine.c`, `hints.c`).
With both flags off, every fixture and benchmark is byte-identical to `42fb959`, also combined
with `-ipa=coarse`, `-alias=assume`, `-maps=bound`, `-hoist=off`.

**New fixture** `tests/bounds.c` (+ `tests/bounds.test`, `eval/runtime/bounds_main.c`): each case
with a twin that must stay UNKNOWN or unmapped (`% k` with symbolic k, a negative mask, unsigned
`% 4u - 1u`, writes from 7 against `i % 8`, a pointer of unknown size, a static function called
with an unknown pointer or with arrays of different sizes, an extern triangular kernel). The
driver calls every guarded loop with overlapping arguments, including partial overlaps that only
the full bound guards against. `bounds.test` pins the sections and each flag's flips.

**Evidence:**
- lit 22/22 (macOS and Linux). `check_parallel.sh` on all eight runtime fixtures, 30 runs, -O2
  and -O0. Docker `OFFLOAD=1` (naive and gated) on bounds, maps, hoist, amortize, alias: 4 target
  regions in bounds.c run on separate device memory.
- Mutations, each caught by a runtime mismatch: `%` bound narrowed by one, `&` halved, `/` upper
  end set to 1, `*` halved, an affine leaf collapsed, the extent halved (alias guard), the map
  extent halved (OFFLOAD: crash), and the min-of-sizes caller rule (OFFLOAD: mismatch). The
  range test off by one is caught by the fuzzer's address oracle and by the pinned UNKNOWN twin.
- Fuzzer: no false SAFE. Seeds 1–15: SAFE 75 → 77. Seeds 100–159: SAFE 272 → 279 (UNKNOWN
  396 → 389). The `i * n + j` shapes would also need the sign of n; not attempted.

**Adversarial review (2026-10-20):** value bounds, flags and retry state held; one confirmed
class of bug, fixed:
1. `callerExtent` took the size of any array-typed argument, including subobjects: a row `A[0]`
   indexed as the whole matrix (BLAS style), a trailing `d[1]` struct-hack member, `*pa`. The
   extent was far too small: a gather `b[i + N] = b[idx[i]]` over `R[0]` was SAFE by range and
   raced; a conditional scale over `A[0]` mapped 512 of N*N elements and crashed on the device.
   Now only an array variable, a string or a compound literal counts as the passed object.
   Consequence: PolyBench's `*A` heap arrays give no extent (a deliberate precision cost: the
   pointer may point into a larger allocation).
2. Defence in depth: an extent that an affine access provably contradicts (a constant end below
   0 or past it, e.g. `p[i + 100]` of a 100-element array) is dropped for that base.
Regression inputs: `sz_row`, `sz_member`, `sz_past` in `tests/bounds.c`, pinned by
`bounds.test` section 5. The reviewer's reproducers now give UNKNOWN; seeds 5000–5149 were clean.

**Limits noted, not fixed:** `Bounds` is all-or-nothing across dimensions (`pa[2][idx[i]]` loses
the affine first dimension); value bounds are not carried through callee arguments
(`h_get(p, i % 3)`).

### 2026-10-20 — Phase 2.5: bases reached through struct fields (field paths)

**Decision (user, 2026-10-20): field-pointer bases before inspectors (item 2).** The plan put
item 2 (inspector/executor for indirect subscripts) next, "once a first look at PolyBench + one
application shows how many loops are UNKNOWN from indirect subscripts". The first look
(PolyBench/C 4.2.1, 333 loops; XSBench openmp-threading, 32; CoMD src-mpi, 111; `-reasons`
categories) found **one** loop held back by an indirect subscript (XSBench `Simulation.c:773`, a
histogram an inspector would reject anyway). The dominant application blocker was
`unknown-base`: arrays reached through struct fields (`SD.nuclide_grid[i]`, `s->atoms->r[i]`),
a reason on 16 of 18 UNKNOWN XSBench loops and 46 of 61 CoMD loops (PolyBench has none). An
indirect subscript behind such a base is never even reached. User's choices: field bases first,
CPU only (no map() sections for paths yet), then re-survey before deciding on item 2.

**Design** (`FieldPath` in `AffineAccess.h`; `-field-bases=off`):
- A path is a root variable (parameter, global, or local struct) and one or more `.f` / `->f`
  links, ending in a pointer field or an array member. Each distinct path is one synthetic
  `VarDecl` (named by the spelling, typed by the last field), so every consumer still compares
  bases by pointer; `fieldPath()` tells them apart. Never through a subscript, a union, an
  anonymous member, a bitfield, a volatile or atomic field.
- A local declared in the loop from a path (`int *num_nucs = SD.num_nucs;`, XSBench) stands for
  the path, as `q = a + k` stands for `a`. A local set *outside* the loop is not substituted
  (the field may change between the two).
- Invariance: the root is not written in the loop (`otherWrites`), and no write in it may change
  a pointer field the path loads. Writes are judged by type, the strict-aliasing assumption
  already made everywhere: a char/void/union write may change anything, a record or array write
  any field inside it, two pointer types always may. The loop's own writes are checked when the
  path is made; after Summaries composes the callees, `invalidateFieldPaths` checks every write
  access again (a callee doing `s->atoms = o`). Under `-ipa=coarse` a call drops every path.
- Aliasing: `Role::Path`. Only the Types proof, or Distinct for two array members of one object
  (`dd->localMin` vs `dd->localMax`); otherwise a run-time overlap check spelling the path.
  **No restrict proof**: a field can hold a pointer *based on* the restrict parameter
  (`struct holder s = {a};` in `tests/hoist.c`: this fixture caught it during development).
  `restrictHint` never fires for a path pair.
- The check reads the path before the loop, so it dereferences every pointer before a `->`.
  It is emitted only when the loop dereferences those anyway once it runs (`eagerDerefs`: the
  loop condition, and the first iteration up to the first statement that may jump or call;
  branches, short-circuit and `?:` operands don't count; a statement that is one call counts its
  arguments), and only behind `Hi >= Lo` of the loop's range. Otherwise UNKNOWN.
- Field types: a pair where one access reads or writes one field (`p->n`) and the two accessed
  types can't alias (`scalarTypesMayAlias`: integers of different sizes, different floating
  types, integer vs floating vs pointer; never char, records, unions) is independent ("type" in
  the deps line). This is what keeps `s->atoms` (a pointer) apart from the doubles of
  `s->atoms->p[i][k]`; it also settles `a[i * m->stride]` against `m` (`hints.c`).
- GPU: DataRegions refuses a section for a path ("is reached through struct fields"),
  `GpuMappable` is false (the `-maps=bound` path). Summaries drop a callee's own paths.
- Profitability: a plan that stops at a path (`RegionPlan::HasPath`) has no regions, so the
  loop's bytes are counted from its own subscripts, as before 2.1. Without this a path loop
  priced at "0 B, intensity inf" and got a 16x higher CPU guard than the same loop over
  pointer parameters (`n >= 32768` vs `2048`).

**Fixture changes** (CHECK lines edited by hand; regenerating would also add the `rejected:`
lines item 1 introduced to every loop):
- `affine.c` `member_base`: UNSAFE → SAFE. `s->v[i] = 22.0` with `double v[16]` was UNSAFE
  because the write counted as one to all of `*s` on every iteration. A documented false UNSAFE.
- `hints.c` `c_invariant_load`: still UNKNOWN (non-affine subscript); the pointer-overlap reason
  and its restrict hint are gone (the int field `m->stride` can't overlap the doubles of `a`).
- `hoist.c` `loaded_ptr`: still UNSAFE; `s.d[3]` is now a path, pinned as "may overlap" with the
  restrict `a` (the regression above).

**Evidence.** `-field-bases=off` is byte-identical to b149c90 (report and rewrite) on all 24
fixtures and benchmarks under 8 flag sets (default, `-ipa=coarse`, `-alias=assume`,
`-maps=bound`, `-hoist=off`, `-policy naive`, both bounds off, `-whole-program`). lit 24/24 (Mac
and the Linux container). `check_parallel.sh` OK on all nine runtime drivers, host and `OFFLOAD=1`
(naive and gated) in the container. `check_hints.py` OK (default and `-ipa=coarse`). Mutations
caught by `eval/runtime/fields_main.c`: dropping the overlap check (MISMATCH), dropping the
`Hi >= Lo` test (segfault on `f_ptr(NULL, 0)`), treating every path as eager (segfault).

**Survey after** (`-field-bases` on vs off; PolyBench unchanged, it has no struct bases):
- XSBench: SAFE 3 → 4 (`Simulation.c:736`, CPU_PARALLEL), `unknown-base` 16 → 6. Remaining
  blockers on the 28 others: pointer-overlap 13, opaque-callee 8, scalar-dependence 7,
  non-affine 6, unknown-base 6; indirect-subscript now 2 (a path exposed a second one).
- CoMD: SAFE 12 → 16, `unknown-base` 46 → 17, CPU_PARALLEL 8 → 9. `decomposition.c:34/42` and
  `linkCells.c:88` UNSAFE → SAFE (the array-member pseudo-write); `eam.c:467` UNKNOWN → SAFE;
  `haloExchange.c:168/171/229` UNSAFE → UNKNOWN (the real blocker is an opaque callee);
  `CoMD.c:330` UNKNOWN → UNSAFE. Remaining: opaque-callee 51, pointer-overlap 35, non-affine 29,
  scalar-dependence 19, loop-shape 18.
- So indirect subscripts are still rare (2 XSBench loops, 0 CoMD): item 2 (inspectors) stays
  behind pointer-overlap and opaque callees (libm, MPI wrappers) in what limits these codes.

**Adversarial review** (separate agent): 2 false SAFEs, 1 wrong check, 1 harness bug, 1 precision
bug; all fixed, each with a fixture in `tests/fields.c` (now 22 loops):
1. Type rule across union members (`q->i` written, `q->f` read): C allows the pun. MISMATCH at -O2.
   `strictlyTyped()` refuses any access reached through a union member.
2. Type rule across adjacent bit-fields (`unsigned short lo:4; unsigned hi:4`): one memory
   location, different declared sizes. MISMATCH. Bit-fields refused too, and a `may_alias`
   typedef (lost by canonical types) now may alias anything in `scalarTypesMayAlias`.
3. `eagerDerefs` counted `s->v->lo` (an array member, which loads nothing) as dereferencing `s->v`,
   so the check read `s->v->a` with `s->v == NULL`: the parallel build segfaulted where the
   sequential one ran. Now only an lvalue that is read (`LValueToRValue`), assigned or
   incremented counts, through the chain of `.`, `->`, `*` and subscripts that reaches it
   (`g_decay`, called with a null `s->v` in the runtime driver).
4. The fuzzer's address oracle assumed distinct names are disjoint buffers, but the struct variant
   names A as both `A` and `ps.a`: 10 "false SAFEs" on seeds 100-159 (and 2-5 per 20 files on
   seeds 1000/5000/9000), every one a loop whose run-time check fails when it runs. Not tool
   bugs (the differential runs matched). The log build now evaluates each loop's
   `if(parallel: C)` from the rewrite (`FG<id>` in clauses.h); an instance where C is false
   runs sequentially and its conflicts don't count.
5. The profitability byte count (above).
Held up: root and field writes in the loop, callees, `memcpy`, by-value struct copies, char
writes; in-loop locals (reassigned, address-taken, cast); odd C (flexible arrays, anonymous
members, `_Atomic`, packed, VLA structs); 3-link self-referencing paths at run time; descending
and unknown-start ranges; IPA composition.

**Fuzz** (struct-of-pointers variant on 35% of functions): seeds 1-15, 100-159, 1000-1019,
5000-5019, 9000-9019 all "no false SAFE, parallel output identical". Seeds 100-159: SAFE 273 of
1356 loops (236 with the flag off).

**Limits noted, not fixed:**
- No map() sections for paths (GPU declined). OpenMP 5 attaches pointer members
  (`map(s->a[0:n])`), but that needs its own offload testing.
- Other unmappable SAFE loops (not paths) still price at `data/iteration: 0 B` (pre-existing
  since 2.1); changing that would move fixtures, so it is left for the cost-model work.
- Field paths dereferenced only inside an inner loop's body never count as eager, so 2-D nests
  through `s->a` get no check; any pointer-typed write invalidates every path that loads a
  pointer field (two pointer types always may alias).
- CoMD's force and update loops also need two induction variables in one header
  (`for (iOff = ..., ii = 0; ii < n; ii++, iOff++)`, 17 loops `loop-shape`), and its outer
  per-box loops dereference `s->atoms` only inside the inner loop, so the eager rule refuses
  their checks.

### 2026-10-20 — Phase 2.5: known functions and calls into other files

**Decision (user, 2026-10-20): known functions + cross-file calls before inspectors (item 2).** The
re-survey after field paths found indirect subscripts on 2 XSBench loops and none in CoMD, while
`opaque-callee` was the largest remaining category: 51 CoMD loops, 8 XSBench, 66 PolyBench (61 of
them `fprintf` in print loops, correctly sequential). The opaque callees were of three kinds:
libm (`sqrt`, `floor`), `assert` (`__assert_rtn`, `__builtin_expect`), and the program's own
functions defined in another `.c` file (`getBoxFromTuple`, `getNRanks`). User's choices: assert's
failure path is ignored (as if `-DNDEBUG`), and errno is assumed thread-local (stated, not
required via `-fno-math-errno`).

**Known functions** (`isKnownFunction` in `CallResolver.h`; `-known-functions=off`):
- Clang's own builtin table decides, not a name list: a callee with no body whose
  `getBuiltinID()` is const (`isConst`, or const but for errno/FP exceptions), not variadic, with
  no pointer or array parameter. `frexp` (writes `*exp`), `strlen` (reads memory), `rand` and a
  user's `fast_sqrt` stay opaque; a user *definition* has a body and is analysed as usual. A
  builtin returning a pointer is not known either (`__builtin_thread_pointer` is "const" but
  differs per thread).
- Plus the assert-failure function a system `<assert.h>` calls (`__assert_rtn`, `__assert_fail`,
  `__assert`, `_assert`): it only runs when the program is already failing.
- Such calls are left out of the callee list (reported as `known calls: ... (no memory effects)`),
  out of call resolution and summaries, and don't count as "a call that could change a global".
  Priced as one operation (a library function) or none (`__builtin_expect`, assert).
- Assumptions, stated: errno has thread storage duration (C11), so calls on different threads
  don't race on it; a program that reads errno after a parallelized loop could tell. A failing
  assert in a parallel loop may report a different iteration than the sequential run.

**Cross-file calls** (`CrossTU.{h,cpp}`; `-cross-tu=off`): `p05tool a.c b.c c.c --`.
- Every input is parsed once up front (`CrossTUIndex::build`, diagnostics suppressed) and its
  externally visible function definitions are indexed by name (C has no overloading; a name
  defined in two inputs is ambiguous and never imported; definitions in headers are ignored).
- Before a file is analysed, each external callee without a body that one other input defines is
  copied in with `clang::ASTImporter` (shared lookup state, what the static analyzer's CTU mode
  does), repeated until nothing new is called. The callee then has a body; summaries, safety,
  alias analysis and pricing are unchanged.
- Foreign code: a location in a source-manager entry the import created (the importer gives every
  file it copies from a new entry). Foreign loops are collected (a callee's own loops are needed
  for its summary, `x_sum4` in the fixture) but not analysed, reported or rewritten here.
- Proofs that need every caller or use visible: no caller-based proofs for a foreign function; a
  foreign static is a distinct object only when its own file never lets its address out (the
  escape scan runs on that file's AST, mapped back through `GetAlreadyImportedOrNull`).
- Emitted code: `NameScope::nameable` refuses a global only declared in another file, so no
  run-time check or map() section names it (found while building the fixture: a check named the
  other file's `static double hidden[8]` in a file whose own `hidden` is an `int`).
- GPU declined for a loop reaching foreign code (`ForeignCallee`): its device build would need
  `declare target` in a file the tool does not rewrite.
- Identity: every external object or function, at any scope (block-scope `extern` too), must be
  one declaration per symbol name (`ASTNameGenerator`, so an asm label counts), and imported tags
  and typedefs must merge with this file's of the same name. Otherwise two declarations would
  stand for one object or type, and the distinct-objects or types proofs would lie.
  `validate()` checks it whenever the import added anything (also when a failed import brought
  declarations along); on failure the driver analyses that file again without imports and says
  why (`cross-file : nothing imported: ...`).
- Nesting and hoisting: another input's loops are decided in its own run, so any of them may get
  a target region there. A loop that reaches one is declined ("whose loops may get a target
  region there", `declineNestedConstructs`), and host code inside a `target data` region may not
  call one (Hoisting). Cost: `c_rows` in the fixture (SAFE, calls `x_sum4`, which has a loop)
  is SEQUENTIAL.
- `-whole-program` with several inputs: a function some other input names (calls, or takes the
  address of) has callers this file can't see, so no caller-based proofs for it
  (`referencedInAnotherInput`; the index is built for this flag even with `-cross-tu=off`).
- An input with compile errors is not imported from (error recovery drops statements).
  A struct whose layouts differ makes the import itself fail (clang warns `-Wodr`): the callee
  stays opaque.
- Bug found while testing: the parsed inputs' diagnostic consumer was a local of `build()`; the
  importer reports a layout mismatch on both sides, and the second report crashed. Now a member.

**Tooling:** `scripts/check_parallel.sh` takes `EXTRA=` inputs (passed to the tool after the
fixture, linked into both builds unchanged); `scripts/gen_filecheck.py` passes inputs written after
`%s` in a RUN line. New fixtures `tests/known.{c,test}`, `tests/crosstu.{c,test}` (+
`tests/Inputs/crosstu_other.c`, `crosstu_dup.c`), runtime drivers `eval/runtime/known_main.c`,
`crosstu_main.c` (overlapping calls, including the other file's global and a leaked static), in CI
(host and OFFLOAD).

**Verification:** lit 28/28 (Mac and the Linux container). Both flags off: reports and rewrites
byte-identical to ea056e9 on all fixtures and benchmarks under 9 flag sets (the one difference
is the known path-artifact line in `summaries` under `-alias=assume`). Flags on: of the 24 older
files, none changes. `check_parallel` OK on every fixture (Mac; container host, `OFFLOAD=1`
naive, and gated for amortize/dependence/maps/hoist/fields/known/crosstu); `check_hints` exit 0;
fuzz seeds 1-15 and 100-139 clean. Mutations caught: `-alias=assume` on crosstu (MISMATCH) and
`isNonEscapingForeignStatic` forced true (`g_static` SAFE, MISMATCH).

**Survey** (apps as whole programs: all of a program's files in one run; PolyBench with
`utilities/polybench.c` as the second input; base = both flags off):

| | SAFE base → on | opaque-callee base → on |
|---|---|---|
| PolyBench (333 loops) | 161 → 164 (correlation `sqrt`) | 66 → 61 (61 left are `fprintf`) |
| XSBench (32) | 4 → 4 | 8 → 3 |
| CoMD (111) | 16 → 19 (performanceTimers.c) | 51 → 21 |

CoMD: known functions alone 51 → 43, cross-file alone 51 → 48, both 51 → 21 (most callees need
both: a helper in another file that calls `sqrt`). Some loops go UNKNOWN → UNSAFE, all real
dependences the callees now show (XSBench's RNG seed in GridInit.c:39 and Materials.c:104/105,
CoMD's `atoms->nLocal` count in initAtoms.c and haloExchange.c). CoMD still opaque: `fscanf`,
`malloc`, `fprintf` (6, 6, 5), `__builtin_object_size` 4, `free` 4, `gettimeofday` 4,
`__builtin___memcpy_chk` 3, `qsort` 2. The review fixes changed no survey verdict.

**Adversarial review** (separate agent): 3 false SAFEs and 1 wrong rewrite, all confirmed at run
time, plus 3 minor; all fixed, each pinned in `tests/crosstu.test` or `tests/known.c`:
1. Block-scope `extern double G[]` in this file, `G` defined with the imported callee: the
   importer made a second file-scope `G`, and `validate()` only looked at top-level
   declarations. MISMATCH. Now every external declaration at any scope, by symbol name.
2. The mirror case (the block-scope `extern` inside the imported function). Same fix.
3. Hoisting around host code that calls another file's function whose loop that file's run
   offloads: the kernel updated the device copy, then `target update to` overwrote it with the
   stale host one (separate-memory run in the container: checksum 212499 vs 899995). Before
   cross-file such a callee was opaque, and hoisting refused it. Now refused again (above), and
   the same rule declines nested constructs. The offload build now prints 899995.
4. `-whole-program` with several inputs trusted callers here while another input called the
   function with overlapping arguments. MISMATCH. Fixed (above).
5. `__builtin_thread_pointer` was known (const). MISMATCH. Pointer-returning builtins excluded.
6. An asm label giving `G` a second name (`extern double A[] __asm__("_G")`), also in one file:
   a pre-existing false SAFE. Objects with an asm label or alias attribute are no longer
   provably distinct (`renamed()`), and callers of such functions prove nothing.
7. Importing from an input with errors (above), and validation after a partial import.
Held up: `-fno-builtin`/`-ffreestanding` make libm opaque again; ODR layout mismatches fail the
import cleanly; statics vs externs of one name across files; escapes through getters; recursion
across three files; K&R declarations; the GPU decline under `-policy naive` and hoisting; all 29
fixtures and benchmarks as one program (no crash). Splitting each fixture's static callees into a
second file and running `check_parallel` on the pair: all OK.

**Limits noted, not fixed:**
- `check_hints.py` runs one file at a time; multi-file hints are unchecked.
- Field paths inside callee summaries are still dropped (Summaries).
- `malloc`/`free`/IO stay opaque; MPI calls in CoMD too.
- GPU is declined for any loop reaching another file's code (would need `declare target` there),
  and the nesting rule is conservative: it doesn't know the other file's actual decision.
- The "Processing file" lines print twice in multi-file runs (parse for the index, then the run).
- `check_parallel.sh` can't run a fixture that gets no pragma at all (no `.omp.c` is written);
  the review's repros of that kind were checked by the report instead.
- Defining a libm name (`fabs`) with side effects in another input is ignored (known functions
  are never imported). That is undefined behaviour in C, and clang folds such calls anyway.

### 2026-10-21 — Phase 2.5: CoMD's box loops (linked counters, bound inspector, field scalars)

**Decision (user, 2026-10-21): all three parts for CoMD's per-box loops.** Measured first: two
counters in the header alone gained little, because every box loop also needs a bound on the
inner trip count. CoMD keeps the atoms of box `b` in slots `[MAXATOMS*b, MAXATOMS*b + nAtoms[b])`:
```c
for (int iBox = 0; iBox < s->boxes->nLocalBoxes; iBox++)
  for (int iOff = MAXATOMS * iBox, ii = 0; ii < s->boxes->nAtoms[iBox]; ii++, iOff++)
    s->atoms->p[iOff][0] += dt * s->atoms->f[iOff][0];
```
Boxes are disjoint only while no `nAtoms[b]` exceeds `MAXATOMS`, an invariant CoMD keeps but no
static analysis of this loop can see. The user approved the design as proposed.

**1. Linked counters** (`LoopInfo::Linked`, `-linked-counters=off`). A declaration init with
several integer counters, each with a constant step, now forms a loop; the IV is the counter the
condition tests (on its left), and the others must step by a multiple of its step. In subscripts
a linked counter `v` becomes `init_v + (step_v/step_iv)*(iv - start)` when nothing in the body
writes it, its init doesn't vary (built like any subscript at the loop's entry, so `o = base`
with `base` changed by the outer loop is non-affine) and the IV is clean. Rejected, each with a
reason: non-integer counters, an initializer using another counter, a bound using a counter, a
counter never stepped or stepped twice, a step that is not a constant or not a multiple. The
assignment form `for (iOff = ..., ii = 0; ...)` (haloExchange) stays unrecognized. A loop with
linked counters never gets a pragma itself (OpenMP's canonical form has one counter: "declined:
the header also steps 'iOff'"), and is never collapsed into ("no, the inner loop steps several
counters").

**2. Bound inspector** (`BoundAssumption`, `-bound-checks=off`). For an outer loop whose inner
loop's bound is `B[iv + k]`, an int array, and whose accesses advance by M per outer iteration
(the smallest |coefficient| of the outer IV among subscripts where the inner IV has coefficient
1), the driver re-analyses the outer loop assuming the inner IV stays in `[start, start + M - 1]`.
A loop SAFE without the assumption is unchanged (byte-identical). If the retry is SAFE, the
pragma's `if(parallel:)` gets `(hi >= lo && p05_all_le_int(B, lo+k, hi+k, Limit))`, a static
helper defined at the top of the rewritten file (one per element type; builtin integer types
only). Required, else no assumption: no call in the loop (a call could change B), no write in
the loop that may change B's element type, B's pointer path dereferenced on every iteration
anyway, the inner loop reached on every iteration (in the body's statement list, nothing before
it that can jump or call), inner step 1, `<`/`<=`, constant start, root bound exact.
Pointers that only the inner loop dereferences (`s->atoms->p` when every box may be empty) get
their overlap check behind `p05_any_gt_int(B, lo, hi, start)`: evaluated only if some inner loop
runs, so the check dereferences nothing the loop wouldn't. CPU only. Priced: the inspector reads
(number of helper calls) × sizeof(element) bytes per outer iteration on one core, added to the
CPU rate ("inspector: reads N B/iteration ...").

**3. Field scalars** (`FieldPath::Scalar`, `-field-scalars=off`). Found while testing: CoMD's
root bound is `s->boxes->nLocalBoxes`, a load, so the retry above had no exact root. An integer
struct field the loop cannot change is now a symbol: no call in the loop, root not declared in
it, no write of the path, no indirect write of a type that may change the field. It may appear
in a run-time check only where the loop's own condition already loads those pointers
(`LoopAccesses::CondDerefs`, `symbolEvaluable`).

**Fixture changes (allowed: reason text on rejected loops):**
- `benchmarks/loop_unrecognized.c`'s first loop, `for (i = 0, j = 0; ...; i++, j++)`, is now a
  recognized two-counter loop, so the benchmark (which pins UNRECOGNIZED) now uses `j += i`;
  reason "a counter's step is not a compile-time constant".
- `tests/hints.c` `c_invariant_load`: `m->stride` is now a symbol, so the reason changes from
  "subscript reads memory ('m->stride')" to "subscript multiplies two non-constant terms
  ('i * m->stride')". Still rejected, same category.

**Tests:** `tests/boxes.{c,test}` (SAFE: advanceVelocity and setTemperature shapes, parameters,
a constant inner bound (GPU), stride-3 counter, a field bound, an assignment `b_label`; twins:
counter written in the body, a spill into the next box, the bound array written, a call, an inner
loop under a branch, an int written through a pointer, a start the outer loop changes; one RUN per
off-flag, each mutation-checked). `eval/runtime/boxes_main.c` runs each SAFE loop within capacity,
over capacity on every 16th box (on chunk edges), with `f = p + 1`, and empty/null grids.
Mutation-checked: an inspector that always passes, a "some box non-empty" test that always
passes, and a dropped overlap check each produce a MISMATCH or a crash. In CI (host and OFFLOAD,
gated too). With all three flags off, output is byte-identical to 6777b39 on every fixture and
benchmark under default, naive, all-cpu, -whole-program, -fp-reductions, -maps=bound -hoist=off,
-ipa=coarse and -alias=assume.

**Survey (same tool, features on vs all three off):**
- CoMD: SAFE 19 → 23, CPU_PARALLEL 9 → 11. `timestep.c:69` (advanceVelocity) and
  `initAtoms.c:172` (setTemperature's rescale) are SAFE CPU_PARALLEL with an inspector; their
  inner loops 174 and 193 SAFE SEQUENTIAL. UNKNOWN → UNSAFE (real dependences now visible
  through `iOff`): eam.c 255/258/311/333/340/343, ljForce.c 185/189, initAtoms.c 212 (computeVcm
  sums), timestep.c 104 (kineticEnergy).
- XSBench: SAFE 4 → 5: `GridInit.c:85`, a copy bounded by `SD.length_unionized_energy_array`
  (field scalar, overlap check). GridInit.c:106 UNKNOWN → UNSAFE.
- PolyBench: unchanged.
- Still blocked in CoMD: randomDisplacements (initAtoms.c:191) calls `mkSeed`/`lcg61` (the
  no-calls rule); initAtoms.c 82/123/150 read `s->species[iSpecies]` indirectly.

**Adversarial review** (separate agent): 1 false SAFE (runtime-confirmed), 1 wrong inspector
proof, 3 codegen defects, 1 unconfirmed hole; all fixed, each pinned by a twin at the end of
`tests/boxes.c` (checked: the same loop without the defect is SAFE):
1. A narrow linked counter wraps while the loop still ends (`unsigned char o = 200, i = 0;
   i < 100`): o was modelled as 200 + i, really wraps to 0..43, so box b wrote box b - 2's slots.
   MISMATCH. A linked counter must now be signed and at least as wide as int ("a counter other
   than the induction variable could wrap"); the IV needs no such rule (the condition bounds it).
   `g_wrap` is in the runtime driver; with the rule disabled it MISMATCHes.
2. An unsigned inner IV against a signed bound array (`unsigned i; i < n[b]`, n[b] = -1): the
   condition compares as unsigned (huge), the signed check passes. No assumption now when the
   comparison's converted type is unsigned and the element signed.
3. An `__int128` bound produced `p05_all_le___int128(const   int128 *...)` (the name's '_'
   turned back into spaces): compile error. Refused.
4. A file that already spells the helper's name: redefinition error. The inspector is refused
   when the identifier table has the name.
5. A volatile bound array was accepted (a check before the loop proves nothing; qualifier
   warning). Refused.
6. Not confirmed, closed anyway: `reachedEveryIteration` accepted a loop before the inner one
   that may never end; any loop statement before it now counts like a jump or call.
Held up: linked loops never get a pragma or collapse under all-cpu/naive/gated; counters written,
address-taken, stepped twice, non-multiple, varying start (also from a callee summary);
descending IV with counter step -3; shadowed names; step overflow; `<=` (Limit 63); `n[b+1]`;
descending outer loop; inner start 3; mixed strides (M = 32); two sibling inner loops; outer step
2, continue/switch/break/call refused; writes of unsigned/enum/the bound/its pointer refused;
field scalars vs union members, wider/char/struct writes, escaped locals, globals; inspected loops
CPU-only under naive/gated; inside a hoisted `target data` region; several files with -rewrite.
Survey unchanged by the fixes.

**Limits noted, not fixed:**
- Pricing counts the inner loop's work once per outer iteration (inner trips unknown), so the
  guard thresholds are rough.
- The Why string for "loaded through pointers the loop may not load" can name the first failing
  symbol only.
- GPU declined for loops with an inspector (no device copy of the helper, no map for paths).
- Assignment-form multi-counter headers (`iOff = ..., ii = 0`) stay unrecognized.
- Any call in the loop disables the inspector, including calls whose summaries show no writes.
- Reports print a substituted counter by name: with an outer `i` and the header's own `i`, an
  access reads `[64*b + i + i]` (the value is right, the text ambiguous).

### 2026-11-19 — Phase 2.5 item 4: correctness baseline against learned parallelizers

**Decision:** Measure how often other tools' OpenMP pragmas are *wrong* on PolyBench/C 4.2.1
(pinned commit 3e87254, 30 kernels, MEDIUM_DATASET), with one checker for every tool
(`eval/llm_baseline/`). Tools: P05 (`-rewrite -policy all-cpu`, also with every `if(...)` guard
stripped), OMPar (OMPify + MonoCoder_OMP, run on Colab by `eval/colab/ompar.ipynb`) and one other
vendor's LLM, `openai/gpt-oss-120b` on Groq, given one fixed prompt (`prompt.md`), 3 samples per
kernel, provider defaults. Not Claude (the user's choice: the tool was built with it). Gemini 3.1
Pro was the first choice; its free tier has no quota for it.

**How a pragma is judged (check.py):** pragmas are found by a line diff against the original (any
other change makes the reply "modified", unscored). Pragmas form groups (a parallel/target/teams
head plus the worksharing lines it owns); each group is compiled into the original file alone,
together with the groups nested inside it, and run at 2, 8 and 16 threads, 3 runs each, with
POLYBENCH_DUMP_ARRAYS and the header's print format patched to `%a` (exact). Verdicts: correct,
wrong (output differs, crash, or an Archer race), no-compile, timeout, fp-sensitive (a group with
a reduction/atomic/critical whose output differs only beyond rtol 1e-6, then hand-audited),
nested-wrong (fails only because a wrong group inside it is included), not-parallel (num_threads(1),
a constant false `if`, a worksharing line without a head). Archer (LLVM 22 libarcher, Docker
image) runs every compiled group at 4 threads; a startup probe proves the library is Archer.
**Reasoning:** One group at a time attributes a wrong result to the pragma that caused it; the
whole-file result is reported too ("files wrong"). Output comparison misses races that happen not
to change the answer at these sizes, hence Archer; Archer misses wrong values without a race
(ludcmp's `reduction(*:w)` in the self-test), hence both.

**Self-test (`selftest.py`, in CI with Archer):** 21 planted pragmas on 7 kernels, each with its
expected verdict (races, a wrong reduction operator, nested-wrong, if(0), orphaned `for`, simd,
num_threads(1), parallel without worksharing, taskloop, no-compile, fp-sensitive, atomic, critical).
Also checks that a missing or non-Archer `--archer-lib` is refused.

**Review findings fixed:** pragmas at one position inserted in reverse order; groups re-sorted so
a member came before its head; atomic and critical `+=` reorder FP sums (now "tolerant"); a
shared build cache between macOS and Linux runs; false timeouts from spin-waiting teams
oversubscribing the machine (OMP_WAIT_POLICY=passive, and a timed-out group is re-run alone with a
long limit); a thread-unsafe "last stdout" field; the Archer probe exiting 66 without
`ignore_noninstrumented_modules=1`; an Archer check that demanded the banner from runs that never
start the OpenMP runtime, and then from runs killed by the timeout (their race logs stay valid;
the probe already proved the library).

**OMPar finding:** its published `gen_par` calls `generate(max_length=64)`, which counts the input,
so every loop longer than about 64 tokens raises ValueError and gets no pragma: 86 of the 198 loops
it classifies as parallel. Reported twice: "ompar" as published, "ompar-long" with 64 *new* tokens
(`ompar/ompar_run.py`).

**Results (Archer, Linux; means per sample over loops in kernel_* functions):**

| tool | groups | wrong (rate) | wrong on P05-SAFE loops | nested-wrong | fp-sens. | no-compile | correct, P05 not SAFE |
|---|---|---|---|---|---|---|---|
| p05 | 54 | 0 (0%) | 0 | 0 | 0 | 0 | 0 |
| p05, guards stripped | 54 | 0 (0%) | 0 | 0 | 0 | 0 | 0 |
| ompar | 61 | 29 (48%) | 0 | 0 | 1 | 0 | 4 |
| ompar-long | 138 | 43 (36%) | 3 | 18 | 1 | 1 | 11 |
| gpt-oss-120b (3 samples) | 53.7 | 8.0 (15%) | 6.0 | 0 | 1.0 | 0.7 | 9.3 |

(107 P05 groups in all files; 0 wrong, also with all 58 guarded pragmas' guards removed.)
Archer moved 12 OMPar groups (1 published, 11 long) from correct or fp-sensitive to wrong or
nested-wrong: races that the dumped output did not show.

- **Wrong on loops P05 parallelizes** (deriche:136, symm:94, ludcmp:113): each time OMPar left a
  scalar shared that P05 privatizes (tp1/tp2/yp1/yp2; temp2; w). OMPar's error, not a P05 false SAFE.
- **fp-sensitive** (audited): one group, gramschmidt:92 `reduction(+:nrm)`. A valid reduction;
  Gram-Schmidt amplifies the reassociation error past 1e-6. P05 rejects it (FP reductions off by
  default) and its `-fp-reductions` hint would allow it.
- **P05's misses** (11 loops OMPar gets right that P05 rejects): 5 are FP reductions (durbin:80,
  ludcmp:108/115/124, symm:97; off by default, user's decision 2026-10-12). 5 are outer loops
  (gemm:89, syrk:83, syr2k:88, gramschmidt:97, adi:113) where an inner loop's counter is declared at
  function scope and reused by sibling inner loops: from the outer loop P05 sees `j` "modified
  inside the loop", so its subscripts are non-affine, the dependence test and the overlap guard
  both give up, and P05 parallelizes the inner loops instead (finer grain). 1 (covariance:85) is a
  triangular inner range (`j = i ..`) the overlap guard cannot bound. The counter reuse is a real,
  fixable gap: a counter written only by its own loop's header is that loop's private IV.

**gpt-oss-120b** (Groq, 90 replies over 2 days of free-tier quota; 7 cut off by Groq's default
3072-token cap were re-requested with `--max-tokens 32768`; 3 modified other code, unscored):
- Output comparison alone found about 2% wrong; Archer finds 15%. Of the 24 wrong groups, 20 are
  one mistake: `parallel for` on an outer loop whose inner counter (`j`, `k`, `s`) is declared at
  function scope, so it stays shared and the threads race on it. The output usually survives,
  which is why only Archer sees it. The rest: lu:98 parallelizes a real dependence (output
  differs); floyd-warshall:72 (3 samples) parallelizes `i` for a fixed `k`, where iteration k
  rewrites row k that every other iteration reads. The value written is the same, but it is a
  data race by the C/OpenMP rules, so it counts as wrong.
- **Wrong on loops P05 parallelizes** (18 groups: 2mm, covariance, deriche x4 loops, doitgen,
  gemver x3, ludcmp): all are that missing `private`, which P05 emits. No P05 false SAFE.
- fp-sensitive: gramschmidt:92 `reduction(+:nrm)`, all 3 samples (as OMPar). no-compile: 2
  heat-3d replies put `collapse(3)` on a nest that is not perfect.
- **P05's misses** (10 loops it gets right that P05 rejects): the inner-counter reuse again
  (gemm, syrk, syr2k, adi:98/113, atax:76 outer loops), triangular ranges (covariance:85,
  correlation:110), durbin's FP reduction, and a new kind: **array reductions**
  (`reduction(+:s[:M])` on bicg:85, atax:76), which P05 has no support for.
- So a strong current LLM covers more loops than P05 and is far better than OMPar, but about one
  pragma in seven it writes is a race. P05's claim is the guarantee, not coverage.

**Limits:** Only loops a tool chose are judged, so tools are compared on different loop sets
("wrong on P05-SAFE loops" and "correct, P05 not SAFE" are the overlap). Correct means "no
difference seen and no race reported at MEDIUM size on this machine", not proven. LLM results are
for one model, one prompt, provider defaults, on a date; PolyBench is likely in its training data.

### 2026-11-19 — Phase 2.5: loop counters reused by sibling loops

**The gap** (found by the item 4 baseline): PolyBench declares `int i, j, k;` at function scope,
so `for (i..) { for (j..) ..; for (k..) for (j..) .. }` (gemm, syrk, syr2k, adi, ...) has two
loops writing `j`. Analyzing the outer loop, `isCleanIV` allowed only the binding loop's own header
to write `j`, so the sibling's header made every `j` subscript non-affine and the outer loop
UNKNOWN. P05 parallelized the inner loops instead (finer grain, more fork-joins). The LLMs got
these loops right, and gpt-oss's most common error was exactly this shape without `private(j)`.

**The rule** (`isCleanIV`, `-reuse-counters`, default on): a write to the counter outside the
binding loop L (a sibling's header, `j = 7;` between loops) cannot change it inside L, because
inside L only L's header runs between uses. So such writes are allowed, provided
- L's init assigns the counter (`j = e`) and `e` does not mention it, so the start does not come
  from those writes (`for (; j < n; j++)` and `for (j = j + 1; ...)` keep the old rule), and
- L's body has no label (a goto could enter L with any value).
Everything else (address taken, volatile, a global with a call, an aliasing indirect write) is
still checked over the whole analyzed loop. Writes inside L other than its header (a nested loop
reusing `j`, `j++` in the body) still poison L's binding. In function mode (`analyzeFunction`)
the facts were already per-loop, so nothing changes there. ScalarAnalysis needed no change: it
already privatizes (or lastprivates) a counter every iteration writes before reading.

**Two pre-existing codegen bugs** found while writing the fixture, now rejections (not behind
the flag; they only make loops UNKNOWN):
- a loop whose body holds a label some goto uses (`LabelDecl::isUsed`): OpenMP forbids a jump
  into a structured block and clang refuses the pragma. Unused labels stay allowed
  (nests.c `labelled_inner` keeps its SAFE verdict). Category early-exit.
- a loop whose init reads its own counter (`for (j = j + 1; ...)`) or is a compound assignment:
  clang refuses the pragma ("the loop initializer expression depends on the current loop control
  variable"). Category loop-shape.
HEAD gave both of these loops a pragma that didn't compile. Neither shape occurs in the fixtures,
benchmarks or PolyBench.

**Results.**
- `-reuse-counters=off` is byte-identical to 42a974d (reports and rewrites) on every fixture,
  benchmark and the 30 PolyBench kernels; only the new `tests/reuse.c` differs (the two
  rejections).
- PolyBench, newly SAFE outer loops: two kernel loops (gemm:89, adi:113) and five `init_array`
  loops (symm:42, trmm:34, cholesky:31, lu:31, ludcmp:42). Their inner pragmas go away (one outer `parallel for
  private(j)`), so P05's groups drop from 107 to 102. syrk:83, syr2k:88, gramschmidt:97 and adi:98
  now get past the counter and stop at the overlap guard ("a loop range in A[j][k] can't be
  bounded": triangular `j <= i` and descending ranges), the same limit as covariance:85 and
  correlation:110. atax:76 needs an array reduction.
- Item 4 checker re-run (Archer, Linux container): P05 102 groups, 0 wrong, also with every guard
  stripped. The verdict cache `outputs/p05/verdicts/` was stale (`--make-p05` only writes it when
  missing), so it was deleted and regenerated, and the other tools' `p05_*` columns were
  refreshed from it (their own verdicts don't depend on P05). "Correct, P05 not SAFE":
  ompar-long 11 -> 9, gpt-oss-120b 9.3 -> 7.3, ompar 4 -> 4.
- `tests/affine.c` r1b_reused_iv: reason text only (the outer loop, still UNSAFE with 0 affine
  accesses, is now reported through the "iteration space is unknown" poison instead of the inner
  binding, which is now correctly clean).

**Fixture** `tests/reuse.c` (+ `reuse.test` for the ablation, `eval/runtime/reuse_main.c`, in
CI, also OFFLOAD and gated): SAFE gemm, a write and a read of `j` between the loops, ascending +
descending siblings (adi), `j` live after the nest (`lastprivate(j)`), nested `for (j) for (j)`
whose only access uses the inner `j` (correctly SAFE). Twins: an access through the middle `j` of
that nest, no init, self-reading init, goto into the second loop, `&j` taken, `j++` in the first
loop's body, a carried row dependence, `j` read before the loops write it. Sizes 64, 37, 2, 1, 0.
The first Linux run caught a fixture bug: `last = j` read an uninitialized `j` at n = 0 (UB in
the sequential program too); `j` now starts at -1.

**Fuzzer:** it already declares counters at function scope, but never puts two loops at one
level of a body. A variant that does (separate RNG stream) fired on 0 of ~400 loops over 40 seeds
(`-reuse-counters=off` gave the same SAFE count): random bodies almost never leave the outer
loop parallel. Reverted rather than kept as coverage it doesn't give; the fixture and PolyBench
under Archer are the evidence here.

**Adversarial review** (separate agent, runtime-checked repros): 1 false SAFE + 1 codegen bug,
both fixed; same cause. A `case`/`default` label of a switch *around* the loop is an entry point
just like a goto label, and neither new check looked for it:
- (new with this change, false SAFE) `j = -10; switch (sel) { case 0: for (j = 0; j < 10; j++) {
  case 1: V[10*i + j + 10] = i; } }` inside `for (i)`: entering at `case 1` skips the init, so the
  outer loop's `private(j)` pragma raced (output mismatch at -O0). `hasLabel` now also counts a
  `SwitchCase` not inside a switch of its own within the loop body.
- (pre-existing) such a loop got its own `parallel for`, which clang refuses ("'case' statement
  not in switch statement"). BodyHazardVisitor now rejects a case label whose switch is outside
  the loop (early-exit). Pinned as `u_switch` in tests/reuse.c (sel 0 and 1 in the driver).
Held up: lastprivate with conditional, zero-trip and `break` siblings; starts taken from a
sibling's exit value; `while`/`if` writes between siblings; the outer counter reused inside;
globals/statics; writes to `j` in the root's own header; init forms (`(j) = 0` ok;
`j = (j)`, casts, `j = k = j + 1`, statement expressions, `sizeof(j)` all rejected); goto and
computed goto; the other `isCleanIV` callers (linked counters, `rowIndexInRange`, function mode,
the enclosing-chain poison). Missed opportunity, not a bug: siblings over different ranges of
one row stay UNKNOWN, since a doubly bound `j` gets no range.

### 2026-11-19 — Phase 2.5: bounds for triangular and sibling loop ranges

**The gap**: after the counter-reuse fix, syrk:83, syr2k:88, gramschmidt:97 and adi:98 (and
covariance:85, correlation:110 before it) stopped at the overlap guard: "a loop range in A[j][k]
can't be bounded". Two causes:
- a range end that mentions another variable of the nest (`j <= i`, `j = i ..`) was dropped by
  `usableRange` (it only keeps ends in fixed terms), so `subscriptBounds` gave up;
- a counter bound by two sibling loops (adi's ascending and descending `j`) got an empty range in
  `recordRange`.

**The rule** (`boundingRange` in DependenceTest.cpp, used by `subscriptBounds` only):
- `-tri-ranges`: an end that mentions a non-fixed variable is bounded through that variable's own
  bounding range, at the extreme the coefficient's sign picks (`j <= i`, `i <= n - 1` gives
  `j <= n - 1`), recursively (depth 8; a self-reference gives none).
- `-sibling-ranges`: `recordRange` now keeps each binding loop's range in
  `LoopAccesses::SiblingRanges` (the merged `Ranges` entry stays empty, as before), and the bound
  is their span when every pair of ends differs by a constant (else none).
Both contain every value the variable takes (an empty inner range for some `i` only makes it
loose), so they are sound for anything that needs a superset: the overlap guard, map() sections,
the same-array range test, the extent-contradiction check. They are never Exact, and the
dependence equations (Banerjee, the "Free" claim) still use `usableRange`: there a triangular
range that is empty for some `i` must not be read as "a dependence exists". DataRegions'
`Exact()` now also refuses a range whose ends mention a non-fixed variable (it trusted
`Ranges[j].Exact` for `j <= i`, which says the ends are reached for each `i`, not that the
widened section is covered). I could not build a fixture where that changes a section today (a
triangular write maps whole rows, or is correctly UNKNOWN); it is there for the pointer sections
the widened bounds now allow.

**Results.**
- Both flags off: byte-identical to 6ffd053 on every fixture, benchmark and PolyBench kernel.
- PolyBench: syrk:83, syr2k:88, gramschmidt:97 and adi:98 SAFE behind overlap checks.
  covariance:85 and correlation:110 get past the guard and stop at the dependence test:
  `cov[i][j]` vs `cov[j][i]` is independent only through `j >= i`, a relation between an inner and
  the outer variable that the dependence equations (independent ranges per variable) can't use.
  That needs constraints in the dependence test, a separate item.
- Item 4 re-check (Archer): P05 101 groups, 0 wrong, also with every guard stripped. "Correct, P05
  not SAFE": ompar-long 9 -> 6, gpt-oss-120b 7.3 -> 4.3 (left: FP reductions, array reductions,
  covariance/correlation).
- Fixtures: `alias.c` k_prefix (documented "j's range depends on i") is SAFE behind a check; its
  driver now also calls it with a overlapping both ways. `hints.c`/`hints.test` (and their Inputs)
  and `bounds.c`/`bounds.test` run with `-tri-ranges=off`: the hint loops were built to be
  unguardable through a triangular read, and bounds.c's `sz_tri*` test declared-size bounds,
  which the triangular bound now supersedes; both are about something else, and keep testing it.
- New `tests/ranges.{c,test}` + `eval/runtime/ranges_main.c` (in CI, also OFFLOAD and gated):
  lower and upper triangles, a two-level chain (`k = j ..`, `j <= i`), syrk's rows, adi's
  siblings, siblings a constant apart; twins: siblings whose ends differ by a symbol, a real
  carried dependence through `j < i`; GPU sections of triangular writes stay `tofrom`. Every
  guarded loop is called with disjoint and overlapping arguments; with its guard stripped each of
  the six mismatches (3/3 runs), so every guard is load-bearing.
- Fuzzer: no change in SAFE count or guards over 55 files with the flags on vs off (its arrays
  are mostly distinct objects): no evidence from it either way.

**Adversarial review** (separate agent, runtime-checked): 1 unsound guard + 1 precision loss, both
fixed; the range arithmetic itself held (16 shapes by hand and against overlapping calls at
offsets -8..8: negative coefficients, steps 2/3, descending root and inner loops, `break` in a
sibling, a sibling under `if`, three bindings, chains, unsigned/short counters, callee ranges;
GPU sections incl. hoisted hulls in Docker under naive and gated).
- **Guard loads a field the loop only loads conditionally** (crash). `runtimeCheck` checked names
  only in `Ranges` of the variables a subscript uses. A widened bound brings in names from other
  ranges: `if (s) for (k < s->m) for (j <= k) t += b[j]` put `s->m` in b's bound through k's
  range (k is in no subscript), and with sibling loops `Ranges[j]` is empty so `SiblingRanges`
  was never looked at. The guard then read `s->m` with s == NULL (exit 139; the sequential
  program never loads it). Shadowed names slipped through the same way. Fix: every symbol and
  outer variable in the final bounds of each access (`accessBounds`) goes through `Nameable`
  (`symbolEvaluable` + `NameScope`), and no other loop variable may remain. Pinned as `u_field`,
  `u_field_sib` (driver calls them with s == 0).
- **Extent wrongly "contradicted"** (SAFE -> UNKNOWN). The extent-contradiction check in
  AliasAnalysis took widened bounds: `g[i + j]` with `j < 64 - i` bounds to 126 with i and j each
  at their own maximum, so the in-bounds program looked like it read past `g[64]`, its extents
  were dropped and `g[idx[i]]` lost its bound. `subscriptBounds(..., Widen=false)` there (tight
  bounds, as before). Pinned as `s_extent`.
- The first Linux run of the new driver caught my own bug: an overlapping call wrote one element
  past `g_ext` (UB; it hit the driver's FILE pointer). The call now passes `g_ext` itself.
- Not from this change, noted: a narrow or unsigned counter that wraps makes `Lo = Start` /
  `Hi = Bound - 1` invalid; widening passes such a range on but doesn't create it.

## 2026-11-20 — Phase 3.1: PolyBench on the M4 (CPU), P05 vs Polly vs GCC autopar

`eval/polybench/run.py` (+ `summarize.py`; raw `results/m4-large.csv`, tables `results/m4-large.md`).
LARGE_DATASET, -O3, Homebrew clang 22 / gcc-15, min of 5 runs, OMP_NUM_THREADS 4 (P-cores) and 10
(all). Variants: clang-seq (baseline), p05 (gated, `-machine machine/m4.json`), p05-all
(`-policy all-cpu`: every SAFE loop parallel, the analysis without the cost model), polly-seq,
polly (`-polly-parallel`), gcc-seq, gcc-auto (`-ftree-parallelize-loops=T`). Correctness: a
separate `POLYBENCH_DUMP_ARRAYS` build with `%a` headers at T=10, against the same compiler's
sequential build. Polly loop counts come from a `-fno-inline` object (at -O3 the kernel is
inlined into main and its outlined loops are named after main).

Geomean speedup over clang-seq, 30 kernels (T=10): p05 1.00, p05-all 1.49, polly 2.64, gcc-auto
0.98, polly-seq alone 1.31. Every P05 build exact. Polly: ludcmp differs at 2.6e-9 relative
(likely reassociation; not investigated), 4 kernels within 1e-9.

**Main finding: the analysis finds parallelism, the cost model throws it away.** Gated P05 is
within 10% of the better of {sequential, p05-all} on only 10/30 kernels; on 18 it declines a
parallel win (gemm 1.00 vs 4.82, 2mm 1.00 vs 6.22, adi 0.98 vs 4.91). Two pricing bugs, both
measured here, neither seen by the fixtures (they check guarded/unguarded, not where the guard sits):
1. **Symbolic inner trip counts count as 1.** gemm's outer loop: "ops/iteration: 7" where an
   iteration does nj + 3·nk·nj ≈ 3.6M; guard `ni >= 262144` vs LARGE ni = 1000.
2. **A map section that doesn't depend on the loop is charged per iteration.** atax:81's inner
   `j` loop is priced with `A[i:1][0:2100]` = 16800 B *per j*, so seq = 0.193 us/iter (real
   ~0.4 ns), the guard `n >= 2048` passes at n = 2100, and the region forks 1900 times per call:
   gated p05 0.06x (also p05-all). The same shape costs durbin and jacobi-1d under p05-all.
Where P05 wins without Polly: symm (3.2x vs polly 1.4x), deriche (3.6x vs 1.0x), heat-3d and
jacobi-2d (p05-all 2.8/3.0x; Polly 0.5/0.7x: no parallel loops, tiling hurts). Where Polly wins
big: tiling (polly-seq alone 1.31x geomean) on top of parallelism; cholesky/lu (wavefront).

## 2026-11-20 — Phase 3.1 fix: pricing inner loops of unknown trip count

Both pricing bugs from the PolyBench baseline (entry above), behind two flags; both off =
byte-identical to 6281a85 (all fixtures, benchmarks, PolyBench; default, m4 and colab-t4 models).
- **`-symbolic-trips`** (DataRegions `RegionPlan::InnerTrips`, Profitability `WorkCounter`). An
  inner loop whose trip count isn't a constant counts as its range's length: `boundingRange` of
  its variable (so `j <= i` counts i's largest value), `Hi - Lo + 1`, times 1/|step|, as C text
  when every name is a plain variable nameable before the loop and fixed while it runs (no field
  paths: a guard must not load what the loop may not). The work per iteration is then a
  polynomial `W` in those texts, and a loop with a symbolic term is priced compute-bound per op:
  CPU guard `n * W >= Fixed / (t_seq/op - t_cpu/op)`; GPU guard `n * (W - K) >= T`, K the
  iteration's transfer in ops, T the launch-minus-thread-start in ops. Inner loops that can't be
  written keep counting once. gemm:89 `ni >= 262144` -> `ni * (2·nj + 4·nj·nk + nk) >= 2^21`.
  `RegionPlan::WorkNames` (names in W) go into Hoisting's name check, like the bound's names.
- **`-fixed-sections`**. A constant-size section of a loop of unknown trip count (atax:81's
  `A[i:1][0:2100]` row in a `j` loop) costs its transfer once per run (GPU fixed cost); each
  iteration still touches one scalar element of it (memory rate). Before, the whole row counted
  per iteration, so a 2-op loop looked like 0.19 us/iter and started a thread team 1900 times.
  First version also charged the host for reading the section once, which made several guards
  vanish (the section is a hull, often far more than a run reads): removed.
- Effects. m4 (no GPU): only guard values move, no target changes. Default model (has a GPU):
  100 loops CPU -> GPU, guarded on total work (nests now show their work; inner loops' rows move
  once per run); reuse.c's u_carried sibling loops now share a `target data` region per `i`.
  Fixtures: profitability lines only (plus those two data-region lines); the GPU guard's transfer
  constant is wildcarded like thresholds (`gen_filecheck.py`). All runtime checks pass (Mac, and
  Docker OFFLOAD naive + gated).
- Known, not fixed: a guard may read a plain local that only an un-taken branch would have
  initialized (same exposure as alias guards since 1.6); the CPU model per op ignores memory
  bandwidth once W is symbolic.

**Adversarial review** (separate agent; runtime-checked on the Mac and in Docker OFFLOAD, naive and
gated, with guards forced true): no wrong code, no ablation break; 2 wrong decisions + 2 nits, fixed.
- **A window counted as n.** `for (j = i; j < i + 4; j++)` took `boundingRange`'s ends one at a time
  (Lo -> 0, Hi -> n + 3), so W = 3·(n + 3) and the guard passed at n ≈ 590. Now the inner loop's
  own range is subtracted first and widened only if the length still mentions a variable that
  changes in the loop: 4 (a constant factor), a stencil `j = i - r .. i + r` gives `2r + 1`.
- **Hoisting lost** when a name in W changes inside the region (`m = m / 2 + 1` in a time loop;
  `j <= k` with k the enclosing loop): the whole region was refused, so A and B moved once per k
  instead of once per call. Such loops are now priced for the region with their inner loops
  counted once (`priceResident(..., NoInnerTrips)`), so C needn't name them; HEAD's regions back.
- Nits: the new branch left out the bound inspector's per-iteration cost (now `N * (W - Ki)`, as
  the GPU guard's transfer); a non-finite K or T (a machine model with zero bandwidth) no longer
  prints `inf` into a guard.
- Pinned in new `tests/work.{c,test}` + `eval/runtime/work_main.c` (in CI, also OFFLOAD naive +
  gated). Pre-existing, noticed there: a loop `for (i = r; i < n - r; i++)` uses its bound text
  `n - r` as its trip count (the old and new guards alike); not changed here.

**Result (full sweep re-run after the fix, LARGE, min of 5, same M4; `results/m4-large.csv`, the
6281a85 numbers kept as `results/m4-large-baseline.csv`, tables in `results/m4-large.md`).**
Gated P05 geomean speedup over clang -O3: 1.85x at 4 threads, 2.08x at 10 (baseline 1.00x at 10);
p05-all 1.46x / 1.37x, Polly 2.22x / 2.62x, gcc autopar 0.98x. The gated decision is within 10% of
the better of sequential and p05-all on 25/30 kernels at T4 and 27/30 at T10 (baseline 10/30).
Remaining misses: trmm (1.94x vs 2.99x at T10) and heat-3d, jacobi-2d, symm (T4) still decline
some profitable loops; jacobi-1d stays slower than sequential (0.80x; p05-all 0.01x), its time
loop's two small parallel loops cost more than they save. Polly-only `differs` on ludcmp (rel.
2.6e-9) is the same as in the baseline. Clang-seq varies up to 14% between sweeps, so before/after
comparisons use one sweep's numbers only.

## 2026-11-20 — Phase 3.2 setup: PolyBench on the Colab T4

`eval/polybench/gpu_run.py` (stdlib-only runner) and `eval/polybench/make_gpu_notebook.py`, which
rewrites all 30 kernels with `-machine machine/colab-t4.json` (gated and `-policy naive`) and embeds
the rewrites and the runner in `eval/colab/polybench_t4.ipynb` (the repo is private; the notebook
fetches PolyBench at the pinned commit). Variants: `seq` (nvc -O3), `p05`, `p05-naive`, and both
with `-warm` (an empty target region in a constructor, so the timed kernel doesn't pay the ~0.16 s
device start-up). Correctness: exact hex dumps against `seq`; `gpu_launches` counts kernel
launches via `NVCOMPILER_ACC_NOTIFY` (0 = every guard chose the host).

- Gated rewrites have 37 GPU pragmas over 30 kernels. The stencils (jacobi-1d/2d, heat-3d, most
  of fdtd-2d) stay on the CPU even under naive: their arrays are pointer parameters whose
  disjointness is only checked at run time, and GPU offload needs a static proof (Phase 1.6
  rule). main() passes separate malloc'ed arrays, which the static-caller proof can't see. A
  candidate fix for later, not done here.
- The rewrites hold the dataset's sizes as constants (map sections such as `A[i:1][0:1900]`), so
  they are valid only at the dataset they were made for (`--dataset` on the generator).
- Smoke-tested in Docker with clang 22's host-offload device (MINI rewrites, naive, all 30
  kernels, OMP_TARGET_OFFLOAD=MANDATORY): 90/90 rows ran; exact except atax and gemver (within
  1e-9).
- 2026-11-25: Colab gave no T4 runtime (stuck allocating), so the notebook also runs on Kaggle: it
  works in `/kaggle/working` when that exists, else `/content`, and on Kaggle the CSV is a file
  of the committed version's Output (Save & Run All runs in the background). Kaggle's T4 is the
  same GPU as the calibration's; its host CPU differs (4 vCPUs, threads = nproc), which only the
  host side of `colab-t4.json` describes.

## 2026-11-26 — Phase 3.2 first T4 run: the GPU path is blocked by the alias rule

`results/t4-large.csv` (user's run of `polybench_t4.ipynb`, LARGE, min of 3, 2 host threads).
All 150 rows ran. Geomean speedup over nvc -O3 sequential: p05 (gated) 0.83x, p05-naive 0.74x,
-warm 0.85x / 0.73x. Gated launched **0** GPU kernels on every kernel.

- **Why there is no GPU speedup:** in PolyBench every kernel gets its arrays as pointer parameters,
  so each kernel's outer loop is "SAFE, disjointness checked at run time", and GPU offload needs a
  static proof (Phase 1.6 rule). The gated cost model itself chose the GPU for e.g. gemm:89
  (`ni * (4·nj·nk + ...) >= 2^29`, true at LARGE); the alias rule turned it into CPU/SEQUENTIAL.
  The GPU pragmas that remain are in `init_array` (not timed) or inner loops (gemm:90, one
  launch per i: 1003 launches; lu, mvt, bicg ~2000), which lose to the CPU. Naive is therefore
  no "everything on the GPU" upper bound here.
- Host side: gated is slower than seq on several kernels (gemm 0.42x, durbin 0.37x, lu 0.70x)
  with 0 launches, i.e. from CPU pragmas and/or nvc's `-mp=gpu` host code vs the `seq` build
  without `-mp`. Not separated yet: the next run should add the original compiled with the
  OpenMP flags as a second reference.
- ludcmp differs from seq by 2.4e-9 (gated, 0 launches) and 5.4e-9 (naive). P05's ludcmp was exact
  on the M4 with clang, and Polly differed there by 2.6e-9: likely `-mp` code generation (FMA
  contraction) on an ill-conditioned kernel, not a wrong pragma. Unverified until that reference
  exists.

## 2026-11-26 — Phase 3.2 fix: GPU loops behind their run-time overlap check (`-gpu-alias-checks`)

**Problem** (first T4 run, above): every PolyBench kernel takes its arrays as pointer parameters,
so its outer loops are SAFE only behind a run-time overlap check, and the Phase 1.6 rule kept such
loops off the GPU: a false `if(target:)` still runs `target teams distribute parallel for` with
teams and threads on the host, and overlapping arrays can't be mapped as separate sections.
RegionPlanner also refused two read-only bases that may overlap (libomptarget aborts on partly
overlapping sections; the 2.1 fix of 2026-10-16).

**Change** (user's choice: the run-time check, over a static proof from main's allocations):
- The check selects in the source: `{ if (check) { <target pragma> <loop> } else { <CPU pragma
  when threading pays> <the original loop, copied> } }` (OmpRewriter `insertBranch`). The target
  construct and its maps are reached only when the check holds; the else branch's CPU pragma
  keeps its own AliasGuard, as before.
- The check is the AliasGuard plus, per pair of mapped sections not proven apart statically
  (read-only pairs: Unproven or restrict; written pairs: Unproven), a test that the two
  sections' byte ranges are apart (`RegionPlan::SectionApart`, from StartText/LenText/ElemBytes;
  integer arithmetic only). The accesses being apart isn't enough: sections can be wider
  (`c[i] = a[i]` from i = 1 called with `c = a - 9` maps overlapping hulls).
- Only with RegionPlanner's sections (`-maps=ranges`); not for guards calling the bound
  inspectors (CPU only); not when the loop can't be copied (a label, address-of-label or a
  `case` of an outer switch in the body, a begin or end inside a macro): then the guarded CPU
  pragma, as before.
- Never in a `target data` region (its GPU branch would use the region's device copies, and the
  region's updates around it as host code would overwrite them): such loops aren't region sites,
  and a region containing one is refused.
- `-gpu-alias-checks=off` = byte-identical to 072c17a (378 runs: fixtures, benchmarks, 30
  PolyBench kernels × default/m4/colab-t4 × gated/naive).

**Fixtures:** 12 SAFE loops CPU → GPU behind the check (alias, bounds, dependence, fields, nests,
ranges, scalars, summaries; allowed: target changes on SAFE loops); 8 loops stay on the CPU with
a map() reason where the alias reason was pinned before. Only blocks whose verdict or decline
line changed were patched; `.test` line references remapped. maps.c `read_pair`'s comment
updated (naive now branches it; the driver's `b == a + 1` call takes the else branch). New
`tests/branch.{c,test}` + `eval/runtime/branch_main.c` (in CI, also OFFLOAD naive + gated): each
loop called with its bases apart and overlapping, at sizes on both sides of the guards.

**PolyBench (T4 model):** kernel outer loops on the GPU behind a branch: 0 → 23 (naive), 22
(gated); the remaining blockers are 3 loops whose written base isn't touched on every iteration
(gemm/syrk/syr2k `C`: "no access to it runs on every iteration") and time-loop/UNSAFE outer
loops. Host-offload smoke in Docker (MINI, gated + naive, 57 branches): 90/90 rows ran, exact or
within 1e-9.

**Adversarial review** (separate agent, runtime-checked in Docker): 2 aborts + 1 precision loss +
3 nits.
- Fixed: under `-maps=bound` the branch was taken with no SectionApart at all, so `base[0:n]`
  maps of `b == a + 1` aborted; branches now need RegionPlanner's plan.
- Fixed: the else branch was always sequential; when only SectionApart fails (read-only bases
  overlapping) the accesses are still apart, so it now keeps the guarded CPU pragma.
- **Known, not fixed (pre-existing, also with the flag off):** a written `restrict` pair counts as
  proven apart, but restrict keeps apart what is accessed, not the sections' hulls:
  `a[2*i] = b[2*i+1]` called with `a == b` is legal C and maps two partly overlapping sections
  (abort). Testing those pairs too was tried and reverted: it would keep every restrict loop out
  of `target data` regions (hoist.c, amortize.c lost theirs). The right fix needs a "the section
  is dense" fact from the planner; `Types` proofs of interleaved type-punned buffers are the same
  case (unconfirmed). branch_main.c leaves that call out.
- Nits, not changed: a written Unproven pair is tested twice (AliasGuard and SectionApart);
  `__LINE__`/`__COUNTER__` differ in the copy; the `p05_` test also matches user names (only more
  conservative).

## 2026-11-28 — Phase 3.2 second T4 run (after `-gpu-alias-checks`, 709f553)

`eval/polybench/results/t4-large-2.csv`: Kaggle T4, nvc -mp=gpu, LARGE, min of 3. The host had
4 threads this time (2 in the first run), so CPU gains are partly the extra cores.

| variant | geomean vs seq | first run |
|---|---|---|
| seq-mp | 0.96x | (new) |
| p05 (gated) | 1.12x (15 faster, 9 slower) | 0.83x |
| p05-warm | 1.16x | 0.85x |
| p05-naive | 0.50x (27; syrk, syr2k, gramschmidt time out at 600 s) | 0.74x |
| best of seq/p05/naive per kernel | 1.42x | |

- **gemm 0.10x (gated):** the inner `j` loop's branch takes the GPU side whenever the sections
  are apart, but its `if(target: nj >= 16M)` is false, so the target region falls back to host
  teams 1.2M times. Fix: put the target condition in the branch test, so an unprofitable GPU loop
  runs the else (CPU pragma or plain loop).
- **Gated almost never picks the GPU:** launches only in 2mm and 3mm. Where naive launches few
  kernels it beats gated: covariance 2.18x vs 1.68x, correlation 1.74 vs 1.56, mvt 2.65 vs 1.91,
  2mm 2.90 vs 2.52, symm 1.63 vs 1.00, trmm 1.79 vs 1.10. `colab-t4.json` thresholds are far
  above LARGE (e.g. `m*n >= 1G` vs ~3M), and the host part models Colab's 2 vCPUs.
- **Millisecond kernels lose to OpenMP start-up:** jacobi-1d 0.41x, durbin 0.34x, atax 0.75x;
  seq-mp alone is 0.75x on jacobi-1d. The Day 20 cold-start term is still missing.
- **ludcmp differs by 2.42e-9 (gated) / 5.42e-9 (naive) while seq-mp is exact:** the difference
  comes from P05's rewrite on the host (0 launches), not from `-mp`; it was already there in the
  first run (no branch), and the M4/clang run was exact. Suspected: nvc contracts FMAs
  differently in the outlined parallel loop, amplified by LU without pivoting. Unverified; next
  run adds a `-Mnofma` check.

## 2026-11-28 — Phase 3.2 fix: the target's guard goes in the branch test; no-FMA check

- **Branch test carries the whole target condition.** For an AliasBranch loop the rewrite is now
  `{ if ((GuardExpr) && MapGuard && overlap checks) { GPU pragma, no if() } else { [CPU pragma]
  original } }`. Before, the guards stayed in `if(target:)`, and a false one ran the teams region
  on the host once per execution of the loop (gemm's inner `j` loop: 1.2M times, 0.10x). The
  cost guard goes first, so the overlap checks are skipped when it fails (they have no side
  effects). No new flag: only branch sites change; HEAD vs new over tests, benchmarks and the 30
  PolyBench kernels (gated/naive x `-gpu-alias-checks` on/off, 256 runs): only the 59 runs with
  branches differ, `=off` byte-identical. `tests/branch.test` pins the gated form (GATED/GCODE).
  Review: no bugs (precedence, scope, side effects, else branch, hoisting all checked).
- **Still open, same cause:** a plain GPU pragma with a false `if(target:)` (no branch) also runs
  host teams, e.g. gemm's `C *= beta` loop (1000 times). nvc runs that fallback multithreaded, so
  outer loops behave like the CPU pragma; inner loops pay per execution. Candidate: the same
  `if (guard) { GPU } else { CPU }` form for every guarded GPU loop.
- **ludcmp check:** gpu_run.py gains `seq-nofma` / `p05-nofma` (ludcmp and lu; `-Mnofma` for
  nvc, `-ffp-contract=off` otherwise), p05-nofma checked against seq-nofma. Host code only
  (device FMA is `-gpu=nofma`), enough while gated ludcmp/lu launch no kernels. Docker host
  offload: all 32 runtime checks and the PolyBench MINI smoke (incl. the nofma variants) clean.

## 2026-11-28 — Phase 3.2 third T4 run (52c2df2): run 2's gains were nvc's host fallback

`eval/polybench/results/t4-large-3.csv` (Kaggle T4, 4 host threads, as run 2). Gated p05 0.93x
(run 2: 1.12x), warm 0.97x, naive 0.51x, seq-mp 0.96x. GPU launches (gated): 2mm and 3mm only.

- **Why gated fell:** the kernels that lost their run-2 gain (correlation 1.56 -> 0.83, covariance
  1.68 -> 0.86, heat-3d 2.18 -> 1.01, jacobi-2d, fdtd-2d, doitgen, mvt, gemver, deriche, ...) have
  no CPU pragma at all (correlation, covariance, heat-3d, jacobi-2d, mvt: 0). Their GPU loops'
  guards are false at LARGE, and in run 2 a false `if(target:)` ran the teams region on the host,
  which nvc runs on all 4 threads: an accidental CPU-parallel version. Now the guard is in the
  branch test and the else is the plain loop, because `machine/colab-t4.json` says the host has
  1 core (Colab's 2 vCPUs), so host threads never beat sequential in the model. The fix was right;
  the model's host is wrong for Kaggle (4 threads; run 2 measured 2x on these loops).
- **gemm 0.41x (run 2: 0.10x):** the else branch's `parallel for if(parallel: nj >= 524288)` is
  false and runs serialized 1.2M times (same as run 1's 0.42x, before any branch).
- **ludcmp is not FMA:** p05-nofma differs from seq-nofma by 8.83e-9; lu (same two target loops,
  same init code) is exact with and without FMA. ludcmp's only extra pragma is the CPU loop
  `x[i] = 0; y[i] = 0; b[i] = (i+1)/fn/2.0 + 4;` (its guard is false, so it runs serialized but
  outlined). Suspect: nvc's default `-Knoieee` (faster, not correctly rounded division in
  vectorized code) compiled differently in the outlined loop; the division feeds b, which LU
  without pivoting amplifies. Unverified; next check `-Kieee` builds.

## 2026-11-28 — Phase 3.2: `-cpu-branches`, strict-IEEE check, Kaggle calibration

User's choices after run 3 (1-3 of the proposal), and run 1 was Kaggle too (2 host threads then,
4 in runs 2-3: the Kaggle host varies between sessions).

- **`-cpu-branches` (default on; `=off` byte-identical to 50c545f, 256 runs).** A CPU_PARALLEL
  loop with an if(parallel:) condition inside another loop (Depth > 0 or a repeating context)
  becomes `{ if (cond) { parallel for, no if } else { original } }`: a false if(parallel:) still
  enters a serialized region per execution (gemm's inner loop, 1.2M times, 0.41x in run 3). A GPU
  loop behind the overlap check whose else would carry such a pragma becomes
  `if (gpu test) { GPU } else if (cpu cond) { CPU } else { original }` (gemm:97). Outermost
  loops keep if(parallel:) (one entry, no copy). LARGE rewrites (all 30 kernels, init
  code included): 55 branches gated (2 three-way), 56 naive (10 three-way).
- **Review (separate agent):** 4 real bugs, fixed. (1) inspector helpers (`p05_all_le_<T>`) are
  found by scanning pragmas, and a guard in a plain if hid them: undeclared function. Branch texts
  are scanned too (b_insp). (2) the fuzzer's oracle reads one pragma line per loop with its
  condition: it runs `-cpu-branches=off` now. (3) item 4's checker only accepts inserted pragma
  lines, so 12 kernels would silently drop out: also `-cpu-branches=off`. (4) older, now far more
  exposed: a copy splits a conditional directive closed after the loop (`#ifdef` in the body,
  `#endif` past it): `branchBlocker` declines any loop whose text has a directive line (b_ifdef).
  Confirmed by the reviewer: lastprivate values agree between the copies; unbraced if/else and
  enclosing for, macro bodies, nesting order, target updates (outside the whole branch).
  `tests/branch.c` gains b_nest, b_insp, b_ifdef (+ runtime driver); lit 38/38; CPU runtime
  suite, Docker offload suite (32) and the PolyBench MINI smoke clean; fuzzer 15 files clean.
- **ludcmp:** the no-FMA variants became `seq-ieee` / `p05-ieee` (`-Kieee -Mnofma` for nvc).
- **Calibration on Kaggle:** `eval/colab/calibrate.ipynb` runs on Colab or Kaggle and names the
  file after the platform (`kaggle-t4.json`); it also prints lscpu's cores and threads.

## 2026-11-28 — Phase 3.2: `machine/kaggle-t4.json`

The user ran `calibrate.ipynb` first on Colab (kept as `eval/colab/results/calibrate-colab-t4-
2026-11-28.json`, not a -machine file: 2 threads slower than 1, 10.9 vs 9.4 GFLOP/s; an empty
parallel for 19.6 us, was 0.5), then on Kaggle: `machine/kaggle-t4.json`, 4 threads, cores 3
(34.8 vs 13.4 GFLOP/s), DRAM 26 GB/s (13 on one thread), thread start 2.0 us, runtime init
301 us; GPU launch 9.7 us, PCIe 4.6 GB/s, 146 GFLOP/s (Colab: 194), 262 GB/s, init 0.30 s.
The PolyBench notebook now takes `--machine` (default kaggle-t4) and its host cell warns when
`nproc` differs from the model's thread count (Kaggle gave 2 threads in run 1, 4 in runs 2-3).
Gated LARGE rewrites: 73 GPU and 73 CPU pragmas (with colab-t4: 80 GPU, few CPU). MINI smoke
in Docker (p05, naive, ieee): correct.

## 2026-11-28 — Phase 3.2 fourth T4 run (`machine/kaggle-t4.json`, 3fcf7f0)

`eval/polybench/results/t4-large-4.csv` (Kaggle T4, 4 host threads, matching the model). All 184
rows ran (no naive timeouts any more: syrk/syr2k naive now launch 2 kernels, not 1.2M).

| variant | geomean vs seq | run 3 | run 2 |
|---|---|---|---|
| seq-mp | 0.97x | 0.96 | 0.96 |
| p05 (gated) | **1.32x** (15 faster, 9 slower) | 0.93 | 1.12 |
| p05-warm | 1.33x | 0.97 | 1.16 |
| p05-naive | 0.71x | 0.51 | 0.50 |
| best of seq/p05/naive per kernel | 1.64x | | |

- **Gated now uses host threads well** (gemm 2.86x, gesummv 3.06, jacobi-2d 2.72, heat-3d 2.39,
  adi 2.04, fdtd-2d 2.04, correlation 1.94, mvt 1.93) and the millisecond kernels lose less
  (durbin 0.98, jacobi-1d 0.69).
- **But gated launched 0 GPU kernels**, and 2mm (0.61x) and 3mm (0.44x) lost their GPU wins (run 3:
  2.54x, 3.26x; naive 2.94x, 3.61x). Their GPU guard (e.g. 2mm:89 `ni*(nj + 4*nj*nk) - 362299 >=
  2^32`) is false at LARGE (3.2e9), and the CPU loop it falls back to runs slower than
  sequential. The model prices the host at its peak rate (3 cores x 13.4 GFLOP/s), but this loop
  nest walks B[k][j] down columns and runs at about 1 GFLOP/s sequentially; the GPU guard also
  rounds up to a power of two. Where naive beats gated: 2mm, 3mm, correlation, covariance, mvt,
  symm, trmm, syr2k, syrk.
- **ludcmp still differs with `-Kieee -Mnofma`** (p05-ieee 2.78e-9); lu is exact. With clang at
  LARGE (Mac, 4 threads) the same gated rewrite is bit-identical. ludcmp's j-loop accumulates
  into a scalar (`w -= A[i][k] * A[k][j]`, a reduction the compiler may vectorize), lu's into
  A[i][j] in memory. Suspect: nvc reassociates that reduction (its `-Mvect` default allows
  associativity changes) in one build and not the other. Unverified; P05 itself doesn't reorder:
  each j runs on one thread, k in order.

## 2026-11-28 — Phase 3.2: `-strided` (column walks priced on the host)

Run 4's gated losses (2mm 0.61x, 3mm 0.44x) come from loops that walk B[k][j] down a column: the
model priced the host at its peak op rate, so the CPU looked fast and the GPU guard stayed at 2^32.
The kernels where naive beat gated in run 4 (2mm, 3mm, correlation, covariance, mvt, symm, trmm,
syr2k, syrk) all have such walks.

- **Calibration.** `calibrate.c` gains `strided1`/`stridedN`: gemm's i-j-k order over 1024 x 2048
  doubles, B[k][j] moving 8 KiB per k. Recorded as `cpu.strided_access_ns` (one thread) and
  `cpu.strided_access_all_ns` (all threads, total time / iterations), the time per iteration with
  its 9 ops included. Optional keys, both or neither; without them nothing changes. C may alias A
  and B, so the walk carries a load-store chain on C[i][j], as PolyBench's kernels do (none
  restrict): a chain-free walk (a transpose) is overpriced by about 1.4x (review, M4).
- **Which accesses.** `stridedAccesses` (DataRegions.cpp, RegionPlan::Strided): the loop's own
  affine accesses whose address moves >= 4 KiB per iteration of the innermost loop around them
  (|coefficient| x later extents x element size; a run-time row length counts as long), over a run
  of >= 64 iterations (or of unknown length). Not: address-only accesses, callees' accesses,
  `.field` accesses; repeats of one access in one loop count once. The 4 KiB and the 64 come from
  the review: a 64 B stride over a 32 KiB array ran at 0.31 ns vs the walk's 2.67 on the M4, and a
  3-row run (`out[c][i]`, c < 3) is a stream, its lines reused by the next i. The calibrated number
  is mostly line + TLB misses (B's 2048 lines per j stay in L2), so it holds for page strides.
- **Pricing.** Seq and CPU times are max(ops, bytes, walks x cost) on each path: concrete trips,
  symbolic trip with constant work (rates), and symbolic work W, where the per-op costs become
  max(1/rate, Rho x cost) with Rho = walks per op in W's leading terms (most factors). Walks only in
  lower terms (once per outer iteration, around an inner loop) are amortized: Rho 0. GPU unchanged.
- `-strided=off`, or a machine file without the keys: byte-identical to b8c3b3c over 130 runs
  (tests, benchmarks, 30 PolyBench kernels x gated/naive). Needs a plan: `-maps=bound` turns it
  off too.
- New `tests/strided.{c,test}` (+ `Inputs/strided*.json`, `half_strided.json`, `bad_strided.json`)
  and `eval/runtime/strided_main.c` (in CI, also gated with the machine file).
- **Review** (adversarial, verified by running): no correctness bugs; 3 over-counting bugs fixed
  (64 B rule priced streams at the walk's cost; `&A[i][0]` counted and flipped a SEQUENTIAL loop to
  CPU_PARALLEL; repeated reads counted each), a calibration-comment slip, half-specified machine
  files now rejected, and the test was mostly untested pricing: it now pins the guards, t_seq/t_cpu
  and (with a 1 us walk, `strided_slow.json`) the rate path, plus negative stride, short run,
  address, repeats and a lower-term-only walk; mutation-checked (Rho dropped from the per-op cost
  fails). Left as designed: "leading term" means most factors, not the largest at run time.
- **PolyBench (placeholder costs 1.3 / 0.8 ns, kaggle-t4 otherwise):** 32 loops in 17 kernels
  priced; e.g. 2mm:89's GPU guard goes from 2^32 to 2^28 ops (LARGE is 3.2e9). doitgen's 160-double
  rows (1280 B) are below the page rule. Real numbers need a Kaggle calibration run
  (`eval/colab/calibrate.ipynb` regenerated), then the fifth PolyBench run.

## 2026-11-28 — Phase 3.2: why ludcmp differs under nvc (`fp_diag`, b8c3b3c)

`eval/colab/fp_diag.ipynb` on a Colab T4 (nvc 26.11, host `-tp skylake-avx512`, 2 threads, LARGE).
Each flag set builds seq and P05's rewrites with the same extra flags:

| flags | seq vs default seq | p05 gated vs seq (same flags) | p05 naive vs seq (same flags) |
|---|---|---|---|
| default | — | differs 2.42e-9 | differs 5.42e-9 |
| `-Kieee -Mnofma` | 5.0e-9 | differs 2.78e-9 | differs 2.55e-9 |
| `-Mvect=noassoc` | 5.18e-9 | **exact** | **exact** |
| `-Mnovect` | 5.18e-9 | **exact** | **exact** |
| all of them | 5.56e-9 | **exact** | **exact** |

- **The cause is nvc's vector reassociation, not P05.** By default nvc vectorizes ludcmp's scalar
  reduction (`w -= A[i][j] * y[j]`) with reassociation, and it does this differently in the
  outlined OpenMP region than in the sequential function. Each of the two flags that stop it
  makes both rewrites bit-identical to seq. `-Kieee -Mnofma` doesn't stop it, which is why
  run 4's p05-ieee still differed. Sequential ludcmp itself moves by 5e-9 from one flag set to
  another, so the run-to-run difference is no larger than nvc's own.
- **One pragma is responsible:** ludcmp:115, the forward substitution. On its own it gives the
  whole 2.42e-9; ludcmp:35 and :43 on their own are exact. lu is exact under every flag set
  (`-Kieee` moves seq lu by 2e-12, and the rewrites move with it).
- So the harness's strict build (`seq-ieee`/`p05-ieee`, `gpu_run.py --ieee-flag`) is now
  `-Kieee -Mnofma -Mvect=noassoc` for nvc. Timed builds keep the default flags. The PolyBench
  notebook was regenerated (kaggle-t4.json has no strided keys yet, so `-strided` prices nothing). Exactness under clang was already shown on the
  Mac (NOTES 2026-11-28, run 4).

## 2026-11-29 — Phase 3.2: Kaggle calibration with column walks; the walk was a set-conflict case

The Kaggle calibration (2026-11-28 notebook, 56c0b06) gave `strided_access_ns` 8.155 and
`strided_access_all_ns` 4.16; everything else stayed within 4% of `machine/kaggle-t4.json`. Not merged:
- **8.155 ns is 5x what PolyBench's column walks cost on the same host.** Run 4's sequential 2mm took 2.49 s
  for 7.9e8 + 8.6e8 iterations that walk `B[k][j]` and `C[k][j]`, about 1.5 ns each. At 8.155 ns the
  model would charge it 13.5 s.
- **The cause is the benchmark's row length.** With 1024 doubles (8 KiB), every line of a column
  falls in the same few cache sets, so the walk measures set-conflict misses. On the M4, the walk took
  1.90 / 0.62 ns (one thread / all) with rows of 1024 doubles. With rows of 900, 1000, 1100 or 1200
  doubles it took 0.93 to 1.10 / 0.17 to 0.18 ns.
- **Fix:** `CW_NJ` is now 1000, so each row is 8000 B. This is still above the 4 KiB rule.
  `calibrate.ipynb` was regenerated, and Kaggle has to run it again.
- **Known gap:** power-of-two row lengths really do run this slowly. The model prices every column
  walk at the typical cost and has no term for set conflicts. PolyBench's LARGE sizes have no
  power-of-two rows.

## 2026-11-30 — Phase 3.2: the column-walk sweep on Kaggle (5c79825)

With rows of 1000 doubles, the second Kaggle calibration measured 9.18 / 5.5 ns (one thread / all), so
row length did not explain it. `eval/colab/colwalk_sweep.ipynb` timed the walk over column lengths.
The raw output is in `eval/colab/results/colwalk_sweep-kaggle-2026-11-30.txt`.

Host: Xeon @ 2.00 GHz, 2 cores / 4 threads, 32 KiB L1d and 1 MiB L2 per core, 4 KiB pages, THP madvise.
Times are ns per iteration at -O2. -O3 is within 10%, and nvc only unrolls these loops, at both levels.

| column length | 256 | 512 | 1024 | 1536 | 2048 | 3072 |
|---|---|---|---|---|---|---|
| one thread, rows of 1000 | 1.38 | 1.43 | 2.85 | 6.10 | 8.68 | 9.83 |
| 4 threads, rows of 1000 | 0.39 | 1.11 | **4.21** | 5.61 | 5.71 | 5.59 |
| one thread, rows of 1024 | 2.89 | 3.09 | 3.11 | 3.33 | 10.09 | 9.86 |
| one thread, local accumulator, rows of 1000 | 0.65 | 0.83 | 3.03 | 6.45 | 9.15 | 10.42 |

- **Column length decides the cost.** A walk touches one line per row, and the next 7 j reuse those
  lines. Up to 512 rows (32 KiB) they stay in L1, at about 1.4 ns. Around 1024 rows they come from
  L2, at about 3 ns. From 1536 rows it climbs to 9-10 ns. L2 still holds the lines there, so this
  is most likely the TLB: one page per row. The calibration's 2048-row walk measured that last
  regime.
- **Rows of 1024 doubles** stay at about 3 ns up to 1536 rows, which is L1 set conflicts. They
  reach the same cliff at 2048. The store-load chain doesn't matter past 512 rows.
- **On this host, more threads can be slower than one.** At 1024 rows, 4 threads (2 cores
  hyperthreaded, sharing L1/L2) take 4.2 ns per iteration in total against 2.85 ns on one thread.
  This is consistent with run 4: gated 2mm ran its CPU loop at 0.61x sequential. From 1536 rows,
  4 threads are about 1.6x faster than one.
- **Not explained:** 2mm's own loop (900 x 1100) costs 1.4 ns, the L1 level, although its
  1100-row column should be in the 3 ns regime. It matches run 4's sequential 2mm, at about 1.5 ns.
- Not merged: neither 9.18 / 5.5 nor any other single pair fits every column length.
  Proposal pending.

## 2026-11-30 — Phase 3.2: column-walk costs by column length (tables)

Following the sweep (entry above), the user chose a table over a single cost at 1024 rows.
- **Machine file:** `strided_access_ns` and `strided_access_all_ns` may be `[[rows, ns], ...]` tables
  (rows increasing, ns > 0). Either both are tables or both are numbers. Plain numbers keep today's
  pricing, and with no keys nothing changes. Ablation against c4b81af: 0 differences in 130 runs, with
  no keys and with number keys. `calibrate.c` measures rows 256 to 3072 (rows of 1000 doubles), and
  `calibrate.py` writes the tables.
- **Column length of each strided access** (`RegionPlan::StridedRows`), chosen in this order:
  1. the innermost loop's constant trip count, when every loop with that counter agrees;
  2. else its constant range;
  3. else the walked dimension's declared extent divided by the coefficient, including a parameter
     declared `double B[1100][900]` (the original type; PolyBench's kernels);
  4. else unknown, priced as the longest entry.
  Costs interpolate linearly and clamp at the table's ends.
- **Pricing:** with concrete work, the cost is averaged over the accesses, weighted by count. With
  symbolic work it is the costliest leading term per op, sum of count x ns over Work[K], divided by
  Rho, so `Rho x cost` is the right maximum.
- **PolyBench LARGE** with the Kaggle sweep: every strided loop has a known length.

  | rows | kernels | ns (one thread / all) |
  |---|---|---|
  | 900–1200 | 2mm, 3mm, symm, syrk, syr2k, trmm, gramschmidt, adi | 2.5–4.0 / 3.5–4.7 |
  | 1400 | covariance, correlation | 5.2 / 5.2 |
  | 2000 | lu, ludcmp, mvt, gemver | 8.4 / 5.7 |
  | 4096 | deriche | 9.8 / 5.6 |

  Where all threads cost more than one, threading such a loop is priced as a loss, and the GPU
  guard falls (2mm:89: 2^26 ops, against 2^32 in run 4; LARGE has 3.2e9).
- **Review** (separate agent) found nothing serious. Fixed:
  - a stepped loop (`k += 8`) was priced by its range, not its trip count;
  - with symbolic work, the average was weighted over all leading terms, while Rho takes the maximum
    term.
  The fixture gained tests for both.
- **Known limits:**
  - The declared extent is an upper bound. Triangular walks (`k < j`) and a run-time n below the
    declared size are over-priced.
  - Power-of-two rows (set conflicts) aren't modelled.
  - 2mm's own loop measured 1.4 ns against the table's 3.3 at 1100 rows (entry above).
- New fixtures in `tests/strided.c`: s_param, s_mixed, s_two and s_step. New machine files in
  `tests/Inputs`: `strided_table.json`, plus three invalid ones. CI runs gated with the table.

## 2026-11-30 — Phase 3.2 fifth T4 run (column-walk tables, 321b2c5 + `machine/kaggle-t4.json` tables)

`eval/polybench/results/t4-large-5.csv` (Kaggle T4, 4 host threads). `machine/kaggle-t4.json` gained
only the strided tables from the 2026-11-30 calibration; its other fields stay at the 2026-11-28
values, so this run differs from run 4 only in how column walks are priced.

| variant | geomean vs seq | run 4 |
|---|---|---|
| p05 (gated) | **1.45x** | 1.32x |
| p05-warm | 1.46x | 1.33x |
| p05-naive | 0.67x (27 of 30 ran) | 0.71x |
| best of seq/p05/naive per kernel | 1.63x | 1.64x |

- **Wins:** 2mm 0.61 → **2.79x** and 3mm 0.44 → **3.53x**, now on the GPU (2 and 3 launches; naive
  3.23 and 3.90). syr2k 1.62 → 2.79, fdtd-2d 2.04 → 2.47, covariance 1.61 → 1.90, jacobi-2d 2.72 → 3.08.
- **Correctness:** the strict builds of ludcmp and lu (`-Kieee -Mnofma -Mvect=noassoc`) are now
  **exact**, which confirms the fp_diag result. Default-flag ludcmp still differs by 2.4e-9 (nvc
  reassociation). symm naive differs by 2.2e-16 (tolerance).
- **Regressions:** adi 2.04 → 1.15, gramschmidt 1.81 → 1.18, syrk 1.66 → 1.12, symm 1.13 → 0.99,
  correlation 1.94 → 1.66 (mvt 1.93 → 1.74 may be noise). In each, a column-walk loop that run 4
  threaded is now sequential, because threads are priced above one thread at 1000–1400 rows. Two
  over-counts were found by inspection:
  - **Triangular walks are priced at the declared extent.** syrk:83's `A[j][k]` under `j <= i` is
    priced at 1200 rows, but averages 600 (also symm:94, correlation:113, gramschmidt). This is the
    review's "known limit".
  - **Accesses one cache line or one step apart count as separate walks.** adi:98's
    `u[j][i-1]`, `u[j][i]`, `u[j][i+1]` and `v[j][i]`, `v[j+1][i]` count as 5 walks per iteration;
    physically there are about 2 new lines.
  - **Even so, adi's column sweep threaded faster in run 4.** At 1000 rows the all-threads table
    (3.74 ns, above one thread's 2.68) may be too pessimistic for walks where threads take
    different columns. Unverified.
- **Naive timeouts** (syrk, syr2k, gramschmidt): naive offloads every loop it can, and takes gated's
  decision for the rest. These kernels' outer loops can't go to the GPU, and gated now leaves them
  sequential, so naive puts GPU pragmas on their inner loops: about 1.2M launches. In run 4 the
  outer loops were CPU-threaded under both policies. Naive thus depends on the cost model's CPU
  decisions.

## 2026-12-01 — Phase 3.2: naive without the cost model; own-column walks

Run 5's analysis went to a second-opinion agent. My proposal was to fix two over-counts: walks under
`j <= i` at the full extent, and accesses one line apart counted separately. Re-running the tool on
mimicking machine files, the agent showed that the over-count fixes change almost no decisions:
merging accesses changes 0 of 340, averaging triangular walks flips only symm. The cause is the
all-threads table, measured with every thread on the *same* columns. That is 2mm's case, not adi's.
It also showed that correlation and mvt did not really regress: their decisions were the same in
both runs, and the sequential baseline drifts up to 29% between Kaggle sessions. User chose B + C.
- **B. `-naive-host=threads` (default):** under `-policy naive`, a loop the GPU is declined for
  gets unguarded host threads. Before, it got the cost model's threads-vs-sequential decision
  (`-naive-host=gated`, byte-identical to 53fbb79 over 130 runs). Naive no longer consults the cost
  model. In run 5 that dependence put GPU pragmas on syrk's, syr2k's and gramschmidt's inner loops
  (about 1.2M launches, timeouts). Gated rewrites are unchanged. Naive changes in 8 PolyBench kernels.
- **C. Own-column walks:** the planner marks a strided access as own when the priced loop's counter
  is in another of its subscripts and no other loop's counter is (adi's `u[j][i]` under i). Not
  own: 2mm's `B[k][j]` under i, `A[k][i + j]`. A new optional machine key,
  `strided_access_own_ns`, prices those accesses on all threads. It is only accepted beside the
  tables, and without it the output is unchanged. `calibrate.c`'s own variant splits j inside a
  sweep over i, so each thread walks each of its columns once per sweep.
  - With a placeholder own table at one thread / 2, adi:98, gramschmidt:97 and symm:94 go back to
    threads. syrk:83 (`A[j][k]`, the column is k) stays shared, so it stays sequential. 2mm and
    3mm stay on the GPU.
- **Review** (separate agent): no correctness bugs; naive's rewrites matched sequential in 49
  runtime checks. Fixed:
  - one path where naive kept the cost guard (the "agrees" branch didn't reset `CpuGuardExpr`);
  - the own rule's overlapping-window case;
  - the own benchmark walking a column back to back, which biased it low;
  - comments that still said `CpuBeatsSeq` means "the cost model endorses";
  - tests for the not-own cases (s_owncol, s_window).
  Not fixed: an own walk narrower than a cache line (`T3[k][0][i]`, i < 8) is still marked own,
  which is rare. Linearized `L[k*N + i]` is never own, which only loses precision.
- **Against overfitting** (agent's advice, adopted): after run 6 the model is frozen, results are
  reported with `-strided` on and off, and checked on a dataset size or app not used for tuning.

### 2026-12-01 — Own-column calibration: no cheaper than shared columns

Kaggle calibration (74c274a), all threads, ns per iteration (total time / total iterations):

| rows | one thread | all, shared columns | all, own columns |
|---:|---:|---:|---:|
| 256 | 1.411 | 0.445 | 0.412 |
| 512 | 1.462 | 1.236 | 1.531 |
| 1024 | 2.413 | 3.034 | 3.864 |
| 1536 | 4.749 | 4.050 | 4.374 |
| 2048 | 6.933 | 4.032 | 4.565 |
| 3072 | 8.009 | 4.180 | 4.170 |

The hypothesis behind C was that threads on their own columns walk faster than threads on shared
ones. These numbers don't support it: own is about the same as shared, and slower at 512-1024 rows.
A plausible explanation, not tested: the cost is per page, not per cache line. A thread walking any
column touches every row's page, whichever columns it owns. Four hyperthreads on two cores share
each core's TLB.
- Only `strided_access_own_ns` is merged into `machine/kaggle-t4.json` (the other strided tables
  stay at 2026-11-30, so run 6 is comparable). Gated decisions on PolyBench LARGE: **0 changes** vs
  run 5. adi:98 and gramschmidt:97 are priced 2.6 ns per walk on one thread and 3.7 ns on all
  threads, so they stay sequential.
- That contradicts run 4, where adi's threads measured 2.04x and gramschmidt's 1.81x (no `-strided`).
  The pure walk benchmark therefore predicts 2mm and 3mm (one FMA per walk step) but not adi or
  gramschmidt. Possible causes, untested: hardware prefetch of a single column; divisions in the op
  count priced as one flop each, which makes the walk look dominant. Per the freeze plan, this is
  reported as a limitation rather than modelled further: run 6 tests naive (B). The code for C stays
  (no-op unless the key is present).

### 2026-12-01 — Sixth T4 run (50d1fda): naive without the cost model

`results/t4-large-6.csv` (Kaggle, PolyBench LARGE). Gated decisions are identical to run 5 (checked
on the Mac). Sequential times are 10-25% faster this session, so speedups move by session noise.

- **Gated:** 1.42x geomean (run 5: 1.45x; run 4 without `-strided`: 1.32x). All rewrites are
  exact or within known FP tolerance. ludcmp's default build differs by 2.4e-9, as before (nvc
  reassociation); both strict builds (`-Kieee -Mnofma -Mvect=noassoc`) are exact.
- **Naive:** 0.72x, 30 of 30 complete (run 5: 0.67x over 27; syrk, syr2k and gramschmidt timed
  out). With `-naive-host=threads` they now take 2.04x, 2.06x and 1.33x.
- **Where naive beats gated, gated's `-strided` decision is the likely cause:**

  | kernel | naive | gated | what naive does |
  |---|---:|---:|---|
  | adi | 1.95x | 1.14x | host threads, 1 launch |
  | syrk | 2.04x | 1.16x | host threads |
  | gramschmidt | 1.33x | 1.06x | |
  | trmm | 2.07x | 1.03x | 999 launches |
  | symm | 1.90x | 1.04x | 1000 launches |

  These match the column-walk model's mispredictions (own-column entry above).
  - correlation (1.72x vs 1.35x), covariance (2.06x vs 1.63x), 2mm, 3mm and mvt are also faster
    under naive.
  - Gated wins wherever naive launches per time step: doitgen, fdtd-2d, heat-3d, jacobi-*, lu,
    ludcmp, durbin, atax, gesummv.
- The model is frozen here. For the poster: gated vs naive vs the CPU-only baseline, `-strided`
  on/off (runs 5 and 6 vs run 4), and the column-walk limitation stated with these kernels.

### 2026-12-01 — Phase 3.2 XSBench vs expert; objects created inside each iteration (`-iter-locals`)

**Setup** (`eval/xsbench/`): `fetch_xsbench.sh` pins ANL-CESAR/XSBench at ba08e52
(openmp-threading). `run.py` strips every `#pragma omp` line (each becomes an empty line, so loops
keep their line numbers), runs P05 on the six files together (gated, `-machine machine/m4.json`),
prints the coverage table (`results/coverage.txt`), builds seq / expert / p05 with the same
compiler and flags (`-O3 -fopenmp -DOPENMP`; only the pragmas differ) and times five
configurations. Every parallel run's verification checksum must equal the sequential one.

**First look: 1 of 5 expert loops.** The expert annotates five `parallel for` loops
(GridInit.c:141 hash-grid init; Simulation.c:46 event lookups, :146 history particles, :736
opt1 sampling, :805 opt1 lookups) plus the quicksort's tasks (not loop constructs; P05 emits
loop pragmas only). P05 got only :736. The three lookup loops failed for the same two reasons:
- `unknown-base`: the callee `calculate_micro_xs` reads the grid through `low`/`high`, pointers it
  computes (`low = &nuclide_grids[...]`), and the loop writes something;
- `pointer-overlap`: `seed` and `macro_xs_vector` (declared in the loop body, written by callees
  through `&seed` / the array argument) against the field paths `SD.nuclide_grid` etc.
Everything those loops write is created inside the iteration (plus the `verification`
reduction).

**Rule** (`-iter-locals`, default on; `freshObject` in DependenceTest.cpp): an object declared in
the loop body with automatic storage that is not a pointer, reference, parameter or volatile
is a new object in every iteration. C semantics: no pointer formed before an iteration began
points into it, and a pointer into another iteration's object is dangling (dereferencing it is
undefined behaviour, which the analysis assumes absent, like strict aliasing).
1. *Unnamed reads.* When every write access is to such an object, a read through a pointer the
   analysis can't name can't meet another iteration's write. Needed besides (`FreshWritesOnly`,
   computed in SafetyAnalysis): summaries mode (callee writes through pointers are composed into
   the accesses), no reachable callee with `WritesGlobal` or `HasUnknownWrite`, and the root
   counter not address-taken when declared outside (`LoopAccesses::RootIVAddressTaken`). The
   loop's other written scalars need nothing more: ScalarAnalysis never privatizes a global or an
   address-taken variable. Unnamed *writes* still make the loop UNKNOWN.
2. *Lifetime proof* (`AliasProof::Lifetime`, "one is created inside each iteration"): a field
   path whose root is not declared in the loop (its value is loaded from memory the loop can't
   change, FieldPath's invariance) against a fresh object. Only when the existing proofs fail, so
   pairs already proven keep their label. Only in SafetyAnalysis's oracle: DataRegions and
   Hoisting call `proof()` directly, which is fine while paths have no map() sections (reviewer's
   note 2: they won't see the proof if paths ever become mappable).
These loops never reach the GPU: fresh bases make `GpuMappable` false and unnamed bases or paths
have no map() section (checked under `-policy naive`).

**Fixture** `tests/iterlocals.{c,test}` + `eval/runtime/iterlocals_main.c` (in CI, host and
`OFFLOAD=1`): 3 SAFE loops (XSBench's event and history shapes; a pointer parameter), 7 twins
that must stay rejected (an outer write; a callee writing a global; a callee static; the
counter's address taken; a pointer declared in the loop into an outer buffer; a static in the
loop; `n_slots`, whose only reason is an unnamed read of the written array through a pointer
table). Mutation: accepting unnamed reads whatever the writes makes `n_slots` SAFE: MISMATCH at
-O2 in `check_parallel.sh`, and lit fails (the first twin tried, `n_outwrite`, also has an alias
reason, so it didn't isolate the rule).

**Evidence.** `-iter-locals=off` is byte-identical to f2b1a76 (report and rewrite) on all
fixtures and benchmarks, the 30 PolyBench kernels (LARGE) and XSBench, under 11 flag sets
(default, `-ipa=coarse`, `-alias=assume`, `-policy naive`, `-whole-program`, kaggle-t4 machine,
`-maps=bound`, `-hoist=off`, `-cpu-branches=off`, `-gpu-alias-checks=off`, `-fp-reductions`),
except one corrected message (below). With the rule on, nothing changes outside XSBench: no
fixture, benchmark or PolyBench loop moves. lit 43/43.

**Adversarial review** (separate agent, ~70 attack loops: arrays of pointers declared in the
loop, structs/unions holding pointers, writes through copies of the table struct, callee
pointer tricks and recursion, cross-file imports, address-taken counters and outer scalars,
paths whose pointer the loop changes, GPU under naive): **no false SAFE**. Fixed: the map()
decline message called every non-array local "a pointer set inside the loop" (`seed` is an
`unsigned long`); it now says "a variable declared inside the loop" for non-pointers. This also
corrects one pre-existing line in `tests/summaries.c`'s report (`'t'` is a `long`), the only
off-mode difference (its CHECK line in `tests/summaries.c` updated: a reason-text change on a
SAFE loop). Noted, not changed: a fresh array read before it is written gets an
indeterminate value in both builds (already accepted by name before this change).

**Coverage after:** 4 of 5 expert loops (:46, :146, :736, :805, all CPU_PARALLEL with a
reduction where the expert has one). Missed: GridInit.c:141 (`SD.index_grid[e * in.n_isotopes +
i]` is non-affine: a symbolic coefficient times the counter; and `SD.index_grid` vs
`SD.nuclide_grid` unproven). It runs in initialization only with `-G hash`, outside XSBench's
timed kernel. P05 also parallelizes GridInit.c:85 (the unionized-grid copy) that the expert
leaves sequential. The expert's quicksort tasks (opt1) are out of P05's scope.

**Timing on the M4** (`results/m4.csv`, `-O3`, 5 repetitions interleaving the variants, min;
XSBench's own kernel "Runtime", initialization excluded). **Every one of the 40 parallel runs has
the sequential checksum.** Caveat: the machine was not quiet: the 1-minute load average was 7-15
throughout from other desktop activity, so absolute speedups are depressed (a smoke run on a
quieter machine gave 5.5x vs 5.75x for event-unionized at T10) and repetitions of one binary
spread by up to 2x. Ratios between P05 and the expert are the usable result; rerun on a quiet
machine before quoting absolutes.

| config | T | expert | P05 | P05 / expert |
|---|---:|---:|---:|---:|
| event, unionized, small | 4 | 3.80x | 2.64x | 0.70 |
| event, unionized, small | 10 | 3.77x | 3.93x | 1.04 |
| event, hash, large | 4 | 2.22x | 2.20x | 0.99 |
| event, hash, large | 10 | 2.97x | 2.91x | 0.98 |
| history, unionized, small | 4 | 3.09x | 3.11x | 1.01 |
| history, unionized, small | 10 | 4.20x | 4.03x | 0.96 |
| event, opt1 (-k 1), small | 4 | 2.24x | 1.39x | 0.62 |
| event, opt1 (-k 1), small | 10 | 3.61x | 1.49x | 0.41 |
| event, nuclide, small | 4 | 2.73x | 2.53x | 0.93 |
| event, nuclide, small | 10 | 3.82x | 3.65x | 0.95 |

- On the baseline kernels (event and history, all three grid types) P05 is at 0.93-1.04 of the
  expert, except event-unionized at T4 (0.70; an earlier, also loaded run gave 1.01 there, so
  this one is within the noise until rerun). Difference in the pragmas: the expert uses
  `schedule(dynamic,100)`, P05 the default static schedule. Untested hypothesis for any real gap
  at T4: static chunks on the M4's mixed performance/efficiency cores.
- opt1 loses (0.41-0.62) for the expected reason: its timed region includes the two key-value
  quicksorts, which the expert parallelizes with `task`s; P05 does loops only (and the sort is
  recursive). Its lookup and sampling loops are matched.
- The hash-grid init loop P05 misses is outside the timed kernel; wall time including init is
  in the CSV (hash: expert 13.7 s, P05 14.2 s at T4).

### 2026-12-02 — XSBench timing rerun on a quiet machine (supersedes the table above)

Same harness and binaries as 8c4b560 (`results/m4.csv` replaced). Other apps closed: load 1.6 at
the start, up to ~6 from the 10-thread runs themselves. Min of 5 interleaved repetitions;
medians are within 4% of the mins except event-hash-large (memory-bound, spread up to 1.6x).
All 20 parallel rows have the sequential checksum.

| config | T | expert | P05 | P05 / expert |
|---|---:|---:|---:|---:|
| event, unionized, small | 4 | 3.78x | 3.72x | 0.98 |
| event, unionized, small | 10 | 5.68x | 5.52x | 0.97 |
| event, hash, large | 4 | 3.66x | 3.59x | 0.98 |
| event, hash, large | 10 | 5.08x | 4.87x | 0.96 |
| history, unionized, small | 4 | 3.85x | 3.83x | 0.99 |
| history, unionized, small | 10 | 6.14x | 5.91x | 0.96 |
| event, opt1 (-k 1), small | 4 | 3.26x | 1.68x | 0.52 |
| event, opt1 (-k 1), small | 10 | 5.08x | 1.80x | 0.35 |
| event, nuclide, small | 4 | 4.01x | 3.80x | 0.95 |
| event, nuclide, small | 10 | 5.19x | 5.09x | 0.98 |

- Baseline kernels: P05 at **0.95-0.99 of the expert** at both thread counts. The 0.70 at T4 in
  the loaded run was noise. By medians, event-hash-large at T10 has P05 ahead (4.88 s vs 5.27 s),
  so the 2-5% gaps are at the edge of the noise; the remaining candidate difference is the
  expert's `schedule(dynamic,100)` vs P05's static schedule (not tested).
- opt1: 0.52 / 0.35, unchanged in kind: the expert's task-parallel quicksorts are in the timed
  region and P05 leaves them sequential (Amdahl: P05's opt1 hardly gains from 4 to 10 threads).

### 2026-12-02 — Phase 3.2 CoMD vs expert: harness and baseline

`eval/comd/fetch_comd.sh` pins ECP-copa/CoMD 3d48396; `eval/comd/run.py` strips the 15
`omp parallel for` pragmas of src-openmp (the expert version; its force loops are already
restructured to gather form, full neighbour sets, `nbrBoxes` table), runs P05 on all 14 files at
once (default and `-fp-reductions`), prints coverage, builds seq/expert/p05/p05-fp
(-O3 -std=c99 -DDOUBLE -fopenmp, no MPI) and times CoMD's `loop` timer. Correctness: every
energy-table row within relative 1e-9 of the sequential run, atom counts exact.

**Baseline (P05 at 72f940b):** 0 of 15 expert loops matched by default, 2 of 15 with
`-fp-reductions` (initAtoms.c:219 computeVcm, timestep.c:108 kineticEnergy, both guarded at
`nLocalBoxes >= 524288`, never true). Smoke timing (1 rep, T4, 40^3 lattice, 100 steps;
`results/m4-baseline-smoke.csv`): expert 3.02x (LJ) / 3.08x (EAM) over seq, P05 1.0x; all
energies agree.

Blockers by loop (from the reports, `results/coverage.txt`):
- SAFE but SEQUENTIAL (timestep.c:72, initAtoms.c:175) and the two guarded reductions: the inner
  loop's trip count is `nAtoms[iBox]` (data-dependent, up to 64), priced as one iteration.
- pointer-overlap between pointer fields of the same struct (`atoms->f` vs `atoms->U`,
  `pot->dfEmbed` vs `pot->rhobar`, `s->species` vs `atoms->p`): same element type, no run-time
  check possible. Each field is set once, from its own `comdMalloc` call.
- `zeroReal3(s->atoms->f[ii])`: a row of a 2-D array as an argument is not substituted.
- `interpolate()`'s `const real_t *tt = table->values` (a callee-local copy of a field).
- `s->boxes->nbrBoxes[iBox][jTmp]`: an unnamed `int` read in loops that write only doubles.
- Force loops' inner `for (iOff = 64*iBox; iOff < iBox*64 + nIBox; iOff++)` with
  `nIBox = nAtoms[iBox]` (not the `B[iv]` form the bound inspector knows).
- initAtoms.c:195: calls (`mkSeed`/`lcg61`) disable the bound inspector; initAtoms.c:124: the
  local array `vShift` vs a field path.
- timestep.c:153 calls `qsort` (out of scope).

### 2026-12-02 — Phase 3.2 CoMD rules: box work, box offsets, field allocations, typed reads

User's choice after the baseline: the "core three" (run-time box work, field allocation classes,
the force loops' offset form); a fourth small rule (typed reads) came with the force loop. All
four default on; all off = byte-identical to 2eeb59a on every fixture, PolyBench and XSBench
under 11 flag sets (CoMD differs only by the fix below).

- `-box-work`: an inspected inner loop (`ii < nAtoms[b]`, or the offset form) is priced by the
  run-time mean of max(B[b] - base, 0): `p05_trips_<T>(B, lo, hi, base)` (emitted helper) summed
  in the guard, behind `hi >= lo`. Before, such loops were priced as one inner iteration (the
  2.1 rule), which kept timestep/initAtoms guards at nLocalBoxes >= 524288. A loop whose guard
  sums a table is never hoisted into a `target data` region (the region condition is
  re-evaluated while the region holds the table; review bug 7).
- `-box-offsets`: `for (v = S; v < S + X; v++)` (or `<=`), S affine with coefficient M > 0 of
  the analyzed variable, X `B[b]` or a local copy `int n = B[b];` (declared in the body, same
  type, never written again, reached every iteration). The inspector checks X <= M (M - 1 for
  `<=`); the dependence test then substitutes v = S + t, t in [0, M-1] (`offsetNormalized`,
  also in value-bound leaves: review bug 1).
- `-field-allocs` (only with -whole-program; FieldAllocs.{h,cpp}): pointer fields whose every
  value is a fresh allocation (or a call of a function returning only fresh ones), null or
  another field's value form classes ("record::field" names, union-find across all inputs);
  paths whose last fields are in different classes are apart (AliasProof::Allocation), as is a
  path and a named object. Raw/unseen writes (char stores, library calls through non-const
  pointers, scanf, unprototyped calls, calls through pointers that may reach an address-taken
  library function of their type, conversions to pointer-to-pointer types) are traced back
  through locals, parameters, indirect calls, void/char fields, globals and returns; the
  records they reach lose their classes, an untraceable one turns the analysis off. Assumed:
  struct-path TBAA (Clang's and GCC's): an object of one struct type is never accessed through
  a member of another. CoMD: SimFlatSt::{atoms, species, pot}, AtomsSt::*, LinkCellSt::*,
  EamPotentialSt::{rhobar, dfEmbed} get classes (its `void *` halo callbacks only cast back to
  the same struct).
- `-typed-reads`: with every write listed (the -iter-locals preconditions, root variable's
  address not taken), a read of unnamed memory is no hazard when no write's accessed type may
  alias its type (strictlyTyped + scalarTypesMayAlias, the field-pair rule; callee accesses by
  their own type). CoMD: `nbrBoxes[iBox][jTmp]` (int) in loops writing doubles.
- Fix (pre-existing, found by the byte-identity check): the overlap check's name test iterated
  `Acc.Ranges` (pointer-keyed), so which shadowed name a decline cites varied from run to run
  (HEAD itself printed 'nIBox' or 'jBox' on CoMD's eamForce by ASLR). Now in source order.
- eval/comd/run.py passes -whole-program; "loops the expert does not parallelize" counts only
  emitted pragmas (not loops inside a parallelized loop).

Fixtures: `tests/offsets.{c,test}` + `eval/runtime/offsets_main.c`, `tests/allocs.{c,test}` +
`eval/runtime/allocs_main.c` (P05_FLAGS=-whole-program), both in CI (also OFFLOAD=1, gated).
CHECK changes on existing fixtures: boxes.c/branch.c guards now carry p05_trips (one boxes.c
loop SEQUENTIAL -> guarded CPU_PARALLEL: its inner trips were priced as 1), boxes.test line
numbers; fields.c:341 (UNSAFE) loses one reason (a double write can't alias the `double *`
field read). Mutation-checked: loosened inspector limit (M+8, and M for `<=`), types apart
always, the indirect-call link, the assignment value, no cast sink, RecFields overwrite,
value bounds unsubstituted, the hoisting refusal (Docker, offload): each gives a MISMATCH.

Review (one agent, ~70 attacks): 6 false SAFE classes + 1 wrong offload code, all fixed:
1. offsetNormalized left `i / 2`-style value-bound leaves in terms of the old variable.
2. typed reads typed composed accesses by the call's return type.
3. typed reads used a weaker type rule (may_alias typedefs, vectors, complex).
4. `t->u = t->v = malloc(..)`: an assignment's value was its RHS (now: the assigned field).
5. stores into pointer fields without a member expression: `*(double **)t = ..`, a `double **`
   view, a callee storing through `void *`, memcpy through a function pointer (now sinks).
6. RecFields overwrote one record's fields by another of the same name (now merged).
7. -box-work guard in a hoisted region's condition read memory the region writes.
Not covered: integer stores into pointer fields (excluded by strict aliasing), library code
that calls back user functions with pointers it was not given.

**CoMD after (results/coverage.txt, results/m4.csv):** expert loops matched 0 -> 4 of 15 by
default (initAtoms.c:124, 175, timestep.c:72, 86), 2 -> 7 with -fp-reductions (+ initAtoms.c:219,
timestep.c:108, ljForce.c:173, the LJ force loop). 9 emitted pragmas the expert lacks (EAM file
readers, parallel.c's reduction helpers), all behind guards no run reaches. Timing (M4, 40^3,
100 steps, min of 5 interleaved reps; load 3-5 from other apps, not a quiet machine; every
energy row matches seq):

| config | T | expert | P05 | P05 -fp-reductions | (of expert) |
|---|---:|---:|---:|---:|---:|
| LJ | 4 | 2.95x | 1.02x | 2.62x | 0.89 |
| LJ | 10 | 4.14x | 1.03x | 3.78x | 0.91 |
| EAM | 4 | 2.84x | 0.99x | 0.99x | 0.35 |
| EAM | 10 | 4.30x | 0.99x | 0.99x | 0.23 |

- LJ's time is the force loop; it carries `ePot += ...`, so it needs -fp-reductions (the
  expert's reduction reorders the sum too; energies still agree to 1e-9).
- EAM's three force loops (eam.c:250, 305, 328) are still missed: `interpolate()` reads its
  table through a callee-local copy of a field (`tt = table->values`), and 328 also has the
  halo exchange between. Remaining blockers: zeroReal3 row arguments (ljForce.c:158,
  eam.c:239), calls under the inspector (initAtoms.c:152, 195), qsort (timestep.c:153).

## 2026-12-03 — Phase 3.3: ablations (static coverage, M4 timing, T4 notebook)

New `eval/ablation/`:
- `coverage.py`: every analysis rule off on its own (its own flag, each documented as
  byte-identical to the commit before the rule), on PolyBench (kernel_* loops), XSBench, CoMD and
  CoMD+-fp-reductions, run the way each harness runs P05. Counts SAFE / outermost SAFE / loops
  given a pragma, the expert's loops, and lost loops (outermost ones apart: losing an outer loop
  makes its inner SAFE loops outermost, so outer/par can *rise* with a rule off). A second table:
  decision flags (never change SAFE) as loops whose target/guard changes and rewrite lines that
  differ, on m4.json and kaggle-t4.json. Results: `results/coverage.{md,csv}`, `coverage-loops.txt`.
- `timing.py`: PolyBench LARGE on the M4, P05 under each decision flag and the rules that change
  PolyBench; a rewrite identical to the default is not re-timed ("same"); the rest interleaved
  with seq and default p05, min of 5, exact dumps. `results/m4-polybench.csv`, `timing-m4.md`.
- `builtin-cpu.json`: the built-in MachineModel CPU numbers without a gpu section (the
  uncalibrated model on a CPU-only machine).
- `eval/xsbench/run.py --p05-flags`; `gpu_run.py --extra` + `make_gpu_notebook.py --ablation`
  write `eval/colab/ablation_t4.ipynb` (gated vs builtin, symbolic-off, fixed-off, strided-off,
  maps-bound, branches-off, checks-off; only kernels whose rewrite differs run). Not run yet:
  needs Kaggle. The default notebook's rewrites are byte-identical to before.

**Static (SAFE loops; expert loops matched XSBench /5, CoMD /15, CoMD -fp in parentheses):**

| rule off | PolyBench SAFE (lost outer) | XSBench | CoMD |
|---|---|---|---|
| default | 79 | 4 | 4 (7) |
| ipa=coarse (1.5) | 79 | 0 | 4 (7) |
| field-bases | 79 | 3 | 0 (2) |
| linked-counters | 79 | 4 | 0 (3) |
| bound-checks | 79 | 4 | 0 (2) |
| field-allocs / whole-program | 79 | 4 | 2 (4) |
| field-scalars | 79 | 4 | 2 (4) |
| iter-locals | 79 | 1 | 4 (7) |
| box-offsets, typed-reads | 79 | 4 | 4 (6) |
| reuse-counters | 73 (6) | 4 | 4 (7) |
| sibling-ranges | 75 (4) | 4 | 4 (7) |
| tri-ranges | 77 (2) | 4 | 4 (7) |
| known-functions | 76 (2) | 4 | 4 (6) |
| cross-tu | 79 | 4 | 4 (7) |
| value-bounds, size-bounds | 79 | 4 | 4 (7) |
| all rules off | 70 (8) | 0 | 0 (2) |

- Every Phase 2.5/3.2 rule but two moves at least one suite; value-bounds and size-bounds recover
  nothing on the real suites (their evidence is the fuzzer's 8 loops, Phase 2.5 item 3).
- `-alias=assume` is not a superset: it keeps Phase 1.6's byte-identical baseline, so the rules
  built on the alias analysis are off with it (no AliasAnalyzer: the -iter-locals/-typed-reads
  oracle and fresh-write test; main.cpp's inspector retry is Check-mode only). XSBench loses the
  iter-locals set, CoMD the bound-checks set. Guarded loops are SAFE in both modes.

**Hoisting (2.2) never fires gated on these suites.** Not the branch form: PolyBench's "not
hoisted" notes on t4 are mostly "X and Y may overlap, and one region can't map both" (19), then
bounds not computable before the region (6), cost (2); with -gpu-alias-checks=off still 0
regions. Hoisting needs static disjointness, which PolyBench's pointer parameters lack (main
passes malloc'd arrays from polybench.c). Under -policy naive it hoists durbin (3 rewrite lines).
A fix would put the run-time overlap check on the region's condition; not done (design choice).

**M4 timing (geomean over clang -O3 seq, 30 kernels; load 2-3, not a quiet machine):**

| variant | kernels changed (timed code) | T4 | T10 | slower than p05 (>10%, T10) |
|---|---|---|---|---|
| p05 (default) | - | 1.92x | 2.24x | |
| -symbolic-trips=off | 21 | 1.04x | 1.05x | 19 |
| -policy all-cpu (gating off) | 25 | 1.48x | 1.47x | atax 0.06, durbin 0.01, jacobi-1d 0.01, doitgen 0.25, bicg |
| all analysis rules off | 6 | 1.61x | 1.75x | gemm, syrk, syr2k, gramschmidt, adi -> ~1x |
| -reuse-counters=off | 5 | 1.62x | 1.75x | the same five |
| built-in machine model | 25 | 1.85x | 2.03x | atax 0.05, doitgen 0.47 (trmm 1.94 -> 3.12 faster) |
| -fixed-sections=off | 3 | 1.82x | 2.04x | atax 0.05 |
| -cpu-branches=off | 15 | 1.90x | 2.22x | durbin, jacobi-1d |

All rewrites exact. Calibration matters less on the M4 CPU than gating or pricing inner trips:
the built-in model loses 9% at T10, mostly on two kernels (and wins on trmm, a known gated miss).
-strided is a no-op on m4.json (no column-walk keys), so it is ablated on the T4 only.

**XSBench -iter-locals=off** (`results/xsbench-iter-locals-off.csv`): 1 of 5 expert loops; P05
1.00-1.02x on event/history/nuclide (0.16-0.27 of expert) against 0.95-0.99 of expert with the
rule (2026-12-02). opt1 1.16/1.19x (GridInit.c:85 only).

Review (one agent): counts re-derived by hand and confirmed (PolyBench 155/79/53/53, CoMD,
XSBench, last-wins for repeated flags, builtin-cpu.json = defaults, notebook payload). Fixed:
rewrite-line diffs counted a whole file when a variant wrote no .omp.c; the hoisting and
alias=assume explanations above (both were wrong in the first draft); timing's "changed" counted
init_array-only changes; a resumed timing run had no seq reference (correct runs marked wrong);
geomeans now over one common kernel set (timing.py and the notebook); strided=off row on m4
dropped; partial-suite runs write coverage-<suites>.*; gpu_run skips the IEEE builds when
--variants excludes them and rejects --extra gated/naive.

## 2026-12-05 — Phase 3.3: hoisting over run-time-checked arrays; Phase 3 items 4–6

**Decision (user, 2026-12-05): fix hoisting rather than list it as a limitation.** Before, a
`target data` region needed every pair of its arrays proven apart statically, and a loop whose
safety rests on a run-time overlap check was never a candidate. PolyBench's pointer parameters
are apart only at run time (main passes malloc'd arrays), so hoisting never fired gated on the T4
(NOTES 2026-12-03).

- **`-hoist-checks`** (default on; needs `-gpu-alias-checks`): such loops are candidates (not
  when their guard calls the bound inspectors); a pair of the region's bases not proven apart
  gets a test that their *hulls* are apart (bytes, like RegionPlan::SectionApart), joined to the
  region condition C. C already holds every loop's map guard, so each base's accesses lie in its
  hull: C implies the loops' own overlap checks. In such a region each GPU loop is written
  `{ if (C) { GPU loop } else [if (guard)] { CPU pragma / original } }` (OmpRewriter's existing
  branch): when C is false nothing is mapped, `target update`s are no-ops, every loop runs its
  host version on host data. A loop whose text can't be copied (label, macro ends, `#` line;
  `branchCopyBlocker`, now shared with the rewriter) refuses the region, since the rewriter's
  fallback would put a host loop on resident data.
- **`-hoist-macros`** (default on): the second blocker was a macro bound (`_PB_TSTEPS`) in a
  loop around the GPU loops, which Hoisting refused to write into C. A range that is whole macro
  expansions is written as spelled (single line; names inside still checked), as cost guards
  already do.
- Both off = byte-identical to f9d453c (340 runs: tests, benchmarks, 30 PolyBench kernels x
  t4/m4/built-in x gated/naive). Fixtures that pin the old near-misses (hoist.c, ranges.c,
  branch.c, branch.test) now run with `-hoist-checks=off`; new `tests/hoistchecks.c` +
  `eval/runtime/hoistchecks_main.c` (apart, identical, one element over, half, adjacent; 2-D
  rows; host code between loops; macro bound; label refusal; read-only pairs), in CI (CPU,
  offload naive and gated with a fast GPU).
- Effect (static, `eval/ablation/coverage.py`): gated T4 PolyBench target data regions 0 -> 19
  in 14 kernels (2mm 3mm deriche doitgen fdtd-2d gemm gemver gramschmidt heat-3d jacobi-1d
  jacobi-2d mvt syr2k syrk; jacobi-1d/2d around the whole time loop); GPU loops 39 -> 45; 33
  loops change target or guard. `hoist-checks=off` reproduces `hoist=off` exactly on gated T4.
  Not measured on the GPU yet: `ablation_t4.ipynb` gains `hoist-checks-off` and `hoist-off`.
- Checks: lit 48/48; Docker host offload, every runtime fixture naive, gated and gated with a
  fast GPU (63 runs) clean; fuzzer 15 files clean; check_hints clean. PolyBench MINI on the host
  device (T4 model and a fast-GPU model, gated + naive, 180 rows): all ran, exact except atax,
  mvt and gemver at 2-4e-16, which f9d453c's rewrites show too (also gated ones with no region):
  pre-existing floating point of the OpenMP build on aarch64, not this change.
- **Adversarial review (separate agent, host offload in Docker): 4 bugs, all fixed.**
  1. Wrong output: a loop with its own section test for a read-only `restrict` pair (p, q) sat
     in a region where p is written elsewhere, so the region called the pair apart, needed no
     test, and the loop kept its own branch: with `q == p` (legal) it ran on the host while the
     region held o on the device (stale o, MISMATCH naive and gated). 2. Abort: the same pair in
     a region made checked by another pair: the loop's branch test became C, which had no test
     for (p, q), so p's hull and q's hull were mapped overlapping (illegal mapping). Fix for both:
     a loop that checks a pair itself has every pair of its bases that only restrict or nothing
     keeps apart tested on the hulls; a loop with a check none of whose pairs qualifies refuses
     the region. 3. `-hoist-macros`: a bound macro redefined (or defined) inside the region meant
     something else at the region's start (MISMATCH; or an undeclared name). Macro text in C now
     refuses a region that contains a preprocessor line. 4. Compile error: when the rewriter
     drops a region (a location inside a macro), the loops' branch tests named the region's
     `p05_lo`/`p05_len` constants; pair tests now use the hull ends as written.
  All four are cases 8-11 of `tests/hoistchecks.c` and its driver (CI). After the fix: both
  flags off byte-identical to f9d453c (345 runs), lit 48/48, every repro OK naive and gated on
  host offload, coverage tables unchanged (no PolyBench region relied on the bugs).
  Eval scripts from the same review: `run_all.sh --timing` moves the resuming PolyBench timing
  CSVs aside (they skipped every row present), adds the gated strided check; `accuracy.py` takes
  every T4 strategy from one session (ablation-t4.csv once run, which now has its own `naive`
  set; until then run 6, labelled as before this fix) instead of judging the ablation run's
  builtin against run 6's best; RESULTS/notebook text no longer calls run 6 current.
  Known, not fixed: C is evaluated at every loop's branch each step (not priced; small).

**Rejection breakdown (Phase 3 item 4, `eval/rejection/`).** `breakdown.py` takes every loop P05
doesn't prove SAFE on the coverage inputs (PolyBench kernel_* functions, XSBench, CoMD
-whole-program), its categories, one primary category (the first in a fixed priority order:
loop shape and calls before accesses before dependences), and applies each fixable loop's own
hints to copies of the inputs (multi-file for CoMD) and reruns. `plot.py` draws
`results/rejection.{svg,png}` (six category families).
- PolyBench 76 of 155 rejected, all dependences (69) or FP reductions (7); XSBench 24 of 32
  (non-affine/unnamed 9, dependences 7, calls 3); CoMD 80 of 114 (unnamed base / non-affine 36,
  calls 22, FP reductions 8, dependences 7, overlap 6).
- Every loop whose reasons all carry a fixing hint becomes SAFE with them: 7 + 1 + 8 = 16 of 16
  (all `-fp-reductions` on the suites; `restrict` hints only reach loops with other reasons too).

**Decision accuracy (Phase 3 item 5, `eval/decisions/accuracy.py`).** COMPOFF has no released
artifact we could find, so the learned side is our own: a depth-2 decision tree (LOOCV over the
30 kernels) on static features from P05's report plus the measured sequential time (a profile the
analytic model doesn't get). Kernel level: right = within 10% of the faster pure strategy (seq or
every SAFE loop parallel).

| machine | analytic (calibrated) | analytic (built-in) | always parallel | learned (LOOCV) |
|---|---|---|---|---|
| M4 T4 | 28/30, regret 1.02, 1.92x | 29/30, 1.06, 1.85x | 25/30, 1.33, 1.48x | 28/30, 1.13, 1.73x |
| M4 T10 | 28/30, 1.03, 2.24x | 28/30, 1.13, 2.03x | 25/30, 1.57, 1.47x | 28/30, 1.22, 1.88x |
| T4 (run 6) | 17/30, 0.99, 1.42x | (ablation run pending) | 19/30, 1.97, 0.72x | 22/30, 1.62, 0.87x |

On the T4 the learned tree is "right" more often but its misses are large (durbin 70x, it sends
it parallel), so its geomean is below sequential; the analytic model's per-loop choices beat
both pure strategies on several kernels (regret < 1) while missing 13 by more than 10%. Setup
cost: calibration once per machine (minutes) vs both strategies of every training kernel
measured per machine and input size.

**Reproducibility (Phase 3 item 6).** `eval/run_all.sh` (build, lit, runtime checks, hints,
fuzzer, coverage, rejection, decisions, notebooks, collect; `--timing` adds the CPU timing runs)
and `eval/report.py`, which builds `eval/RESULTS.md` from the committed CSVs only. GPU runs stay
notebooks (header of run_all.sh says where each result comes from).

**Related work:** bibliographic `[verify]`s resolved against publisher/author records
(COMPOFF IPDPSW 2022 pp. 391–400 with six authors; OpenMP Advisor IWOMP 2023; data-reuse tool
IWOMP 2020; Cetus authors; Par4All = Amini et al. IMPACT 2011; DiscoPoP TfHPC 2014; OMPGPT
Euro-Par 2024; Polly-ACC removed from LLVM in March 2023, D142580). Claims about what a tool does
stay `[verify]` until its paper is read.

## 2026-12-05 — Phase 3.3: first T4 ablation run (tool f9d453c)

The user ran the f9d453c `ablation_t4.ipynb` on Kaggle (finished before 0628b65 was pushed, so
no naive and no hoisting switches; gated p05 is the pre-fix tool, same decisions as run 6).
Committed as `eval/ablation/results/ablation-t4-1.csv`; `ablation-t4.csv` stays the name for
the current notebook's run. Session check: p05 and seq within 3% of run 6 (geomean ratios
1.03, 1.03). Geomean over all 30 kernels (a kernel whose rewrite equals p05's takes p05's run):

| variant | vs seq | kernels changed | where it moves |
|---|---|---|---|
| p05 (calibrated kaggle-t4.json) | 1.42x | - | |
| builtin model | **1.49x** | 30 | adi 1.70x, doitgen 2.36x better; atax 0.72 |
| symbolic-trips off | 1.26x | 28 | 2mm 0.23, 3mm 0.14 of default (off the GPU) |
| strided off | 1.29x | 15 | 2mm 0.20, 3mm 0.15; adi 1.75, gramschmidt 1.51 better |
| maps=bound | 1.31x | 28 | 2mm/3mm off the GPU; doitgen 2.06, adi 1.70 better |
| gpu-alias-checks off | 1.31x | 17 | 2mm 0.40, 3mm 0.31 |
| cpu-branches off | 1.34x | 13 | durbin 0.40, jacobi-1d 0.57 |
| fixed-sections off | 1.40x | 7 | atax 0.74, doitgen 0.86 |

- Every rule pays on the T4 (each off loses 0.02-0.16 of geomean), mostly by keeping 2mm/3mm
  on the GPU.
- **The built-in model beats the calibration on the T4** (on the M4 the calibration wins:
  2.24x vs 2.03x at T10). The difference is adi and doitgen, the column-walk (strided) pricing
  that the calibration adds and the built-in model doesn't have; strided off and maps=bound
  gain on the same two kernels. Same limitation as NOTES 2026-12-01 (adi/gramschmidt
  mispredicted); reported as is, not tuned against this run.
- `report.py` geomeans now count every kernel (`same` rows at p05's time) with a "rewrite
  differs" column; before, an ablation's geomean covered only its changed kernels (checks-off
  read 1.54x).
- `accuracy.py` doesn't use this run (no naive in the session).

**2026-12-06 fix: ablation notebook refused to start.** 0628b65 added a `naive` ablation set,
and the notebook passed it as `--extra naive`; gpu_run.py refuses `--extra gated/naive` (its
built-in sets), so the Kaggle run stopped at the run cell with nothing measured. `--extra` now
leaves out the built-in sets (`BUILTIN_SETS`); `p05-naive` reads `rewrites/naive/` as before.
Missed because the 2026-12-05 smoke test ran the PolyBench notebook's rewrites, not the
ablation notebook's command. This time the generated command itself ran (MINI, host offload in
Docker, 30 kernels x 12 variants): all ok or same, all exact or within tolerance.

## 2026-12-06 — Phase 3.3: second T4 ablation run (tool 0628b65 + 5660e2b notebook)

`eval/ablation/results/ablation-t4.csv` (Kaggle T4, 4 threads, LARGE, min of 3): 30 kernels x
12 variants, all ran; ludcmp 2.42e-9 as before (nvc reassociation, NOTES 2026-11-28), symm naive
2.2e-16. `accuracy.py` and `report.py` rerun on it.

| variant | vs seq | rewrite differs |
|---|---|---|
| p05 (default, hoist-checks on) | 1.30x | - |
| hoist-checks off | **1.41x** | 14 |
| hoist off | **1.41x** | 14 |
| builtin model | 1.35x | 30 |
| naive | 0.91x | 30 |
| symbolic-trips off / strided off / branches off | 1.23x / 1.19x / 1.23x | |

**Hoisting over run-time checks (0628b65) loses on the T4, all through heat-3d:** 0.20x with it
(1000 GPU launches), 2.23x without (CPU). 11x on one kernel is 11^(1/30) = 1.08 on the geomean,
the whole 1.30 -> 1.41 gap. Other kernels move within noise (2mm/3mm 0.88-0.91 of hoist-off,
gemver/syr2k slightly better).

Cause (from the report with `machine/kaggle-t4.json`): heat-3d's `i` loops (73:9, 83:9) are
GPU_OFFLOAD **without collapse** ("the inner loop needs its own run-time alias check"), so the
target pragma distributes only `i`, 118 iterations, each a serial 118x118 inner nest. The model
prices `n * W` ops at the GPU's full-device rate, i.e. assumes enough parallel iterations to fill
the device. Before 0628b65 the per-launch transfer kept these loops on the CPU, which hid the
error; once the target data region amortizes the transfer, the GPU wins the pricing. Measured:
~9 ms per launch (seq 2.0 s / 0.20 / 1000), far from the priced cost.

Two possible fixes (not done; user to choose):
1. Model: cap GPU parallelism at the distributed trip count (occupancy term: time >= W x
   per-thread op cost when trips < resident threads). General; touches the frozen model.
2. Codegen: inside a target data region whose condition C already tests the arrays' hulls apart,
   the inner loops' alias checks are implied, so the GPU loop can collapse. Narrow; needs a
   soundness argument and review.

Decision accuracy on this run (T4, 4 threads): calibrated analytic 13/30 right, regret 1.17,
1.30x; built-in model 16/30, 1.35x; learned LOOCV 25/30, regret 1.18, 1.28x; always parallel
0.91x. The calibrated model's right count fell from 17 (run 6), partly heat-3d.

## 2026-12-06 — Phase 3.3: GPU occupancy term (`-gpu-occupancy`, user's choice: option 1)

Fix for the heat-3d regression above. The cost model priced a GPU loop's `n * W` ops at the
device's full rate, whatever `n` was; heat-3d's uncollapsed `i` loop hands out 118 iterations.

- **Model.** `t_gpu = launch + transfer + max(ops, bytes) * max(1, S / P)`. P is the number of
  parallel iterations the GPU pragma hands out: the trip count, times the collapsed child's trip
  count under collapse(2) (`parallelFactor`: constant, or the child's `InnerTrips` text; unknown
  when hoisting can't name it, NoInnerTrips, and then no cap: priced as before, reported). S is
  a new optional machine key `gpu.saturation_iterations` (flag `-gpu-saturation-iterations`).
  The same factor scales the bandwidth term (the sweep is compute-bound; noted in README).
- **Guards.** Symbolic work: `(P >= S || n * (W - Kc) - Sr * W [/ m] >= Tc) && <old guard>`,
  Kc/Tc/Sr over the host's per-op cost and rounded against the GPU (`ceilCoef`: 3 significant
  digits, checked against what `coefText` prints). Constant P folds the test. Known trip count:
  compute x S/P. Symbolic trip count with constant work: the crossover moves to where the
  launch and S/m iterations' compute are recovered, capped at S/m. P >= S: unchanged.
- **Off = byte-identical.** No key, or `-gpu-occupancy=off`: nothing new is priced or printed
  (checked: tests/occupancy.c reports identical but for the machine path; lit unchanged).
- **Calibration.** `calibrate.c tpar <p>`: a `target teams distribute parallel for` over p
  iterations, each a serial FMA chain, 2^29 ops in all, p = 32 .. 2^20; `calibrate.py` fits
  rate(p) = R min(1, p/S) in log space (grid of 2^(1/8)). Smoke-tested on the Docker host-offload
  device (flat rate, S = 1, as it should be there). Not run on the T4 yet: S comes from the
  next Kaggle calibration run; only that key is merged into `machine/kaggle-t4.json` (the rest
  of the model stays frozen), then the PolyBench/ablation notebooks are regenerated
  (`occupancy-off` ablation set added).
- **Placeholder check** (S = 4096, scratch file, not committed): heat-3d's guard becomes
  `(n >= 4096 || ...) && ...`, false at n = 120, so its region and loops stay on the host. Every
  PolyBench GPU guard gains the clause; pragma and region counts unchanged (decisions move at
  run time).
- New `tests/occupancy.{c,test}` (+ `tests/Inputs/occupancy.json`, S = 4096 placeholder),
  `eval/runtime/occupancy_main.c` (all-cpu, gated, naive bit-identical; OFFLOAD=1 naive/gated
  in Docker bit-identical); in CI.
- Not modelled: the host's analogue (fewer outer iterations than cores), uncoalesced accesses
  across threads (heat-3d's threads walk planes 115 KB apart), nvc's team sizing; S folds all of
  that into one number measured on a compute kernel.

**Review (same day): no wrong output or false SAFE.** Byte-identity confirmed over 70 inputs
(fixtures, benchmarks, 30 PolyBench kernels; no -machine, kaggle-t4 gated/naive, m4, key +
`-gpu-occupancy=off`). Rewrites compile and run bit-identical at S = 1, 4096, 1e9 (Mac, and
OFFLOAD=1 in Docker on hoist/hoistchecks/branch/work/maps/amortize/occupancy). Fixed:
1. Crash: S = 1e-310 made `ceilCoef`'s `std::stod` throw (denormal coefficient). Now S must be 0
   or in [1, 2^40], from the file or the flag (validated after merging), and `strtod` is used.
2. `-gpu-saturation-iterations=inf` printed `inf` into the guard (doesn't compile): same check.
3. P was the bound text: `for (i = 1; i < n; ...)` and `i += 8` were counted as n iterations,
   saying "fills the device" where it doesn't (against the conservative direction). P is now
   `(n - start [+1 for <=]) / step` for ascending loops with a constant start; the capped term
   becomes `Sr * W * n / P` there, and the per-element crossover moves to start + step * S / m
   (an approximation: below it, compute is priced at that many iterations' worth). Descending or
   non-constant-start outer loops: P unknown, not priced (reported). The model's total work n * W
   still uses the bound text (pre-existing).
4. Calibration fitted R and S together; a curve not flat by 2^20 gave S at the sweep's end and R
   half the peak. Now R is pinned to `tops` (the rate the model uses), only S is fitted on a
   2^(1/32) grid rounded up, and the fit says whether the sweep reached the rate (warning if not).
Pre-existing, seen while testing: a descending loop with a constant start and a symbolic bound
(`for (i = 511; i >= n; i--)`) gets `if (n >= 8)`-style guards, which grow the wrong way (its
trip count falls as n rises). Not fixed here.
New cases in tests/occupancy.{c,test}: outer from 1 (in the hoisted region), by 8, descending.

## 2026-12-08: T4 saturation calibrated; occupancy key merged

The user ran `eval/colab/calibrate.ipynb` (tool 349525b) on Kaggle, 2026-12-07. Its `tpar` sweep
(`raw.device_par_gops_2026_12_07` in `machine/kaggle-t4.json`) rises in proportion to p up to
4096 iterations (2.1 G/s at 32 .. 169 G/s at 4096), then holds at 136-170 G/s through 2^20. The
fit reached the rate. Iterations per unit of full rate are constant from 128 to 4096: p * R / rate
is 3486-3528 at R = 145.8. At 32 and 64 it is 2201 (fewer than a warp's worth per SM).

**Merged: `gpu.saturation_iterations = 3158`, nothing else** (the rest of the model stays frozen,
as for the strided keys). The notebook's own fit pinned R at that run's `device_ops_gops`
(131.1 G/s) and gave 2834. The tool multiplies S by the file's frozen `throughput_gflops`
(145.8), so S is refitted on the same sweep at 145.8: 3158, rms log residual 0.152 vs 0.182.
Both fits are kept in `raw` (`saturation_fit_2026_12_07`, `..._frozen_tops`). Calibrating S
against a different R than the file's would understate the cost below saturation by
145.8/131.1 = 11 %.

**Predicted effect at LARGE** (static, before the T4 run). Every occupancy clause was evaluated at
the LARGE sizes, occupancy on vs off with this file (scratch script, not committed):
- No verdict changes statically. 81 GPU pragmas either way.
- At run time, the clause is false on loops with P of 120-2160. Where the old guard was already
  false, nothing changes. The rest were unconditional GPU loops in deriche, doitgen, fdtd-2d,
  gemver, gramschmidt, jacobi-2d, mvt and syr2k, plus heat-3d's two region loops. The sixth T4
  ablation run launched 0 GPU kernels gated on all of those except heat-3d (1000 launches), so
  their enclosing branch or region test already kept them on the host.
- 2mm and 3mm keep their GPU loops (collapsed, P = ni * nj >= 3158).
- Expected: heat-3d back on the host (0.20x -> about 2.3x, as with hoist-checks off), the rest
  unchanged; naive is unaffected (no cost model).

Notebooks regenerated with this file: `ablation_t4.ipynb` (13 variants, adds `occupancy-off`;
about 5 more minutes on the run's 1.1 h) and `polybench_t4.ipynb`. lit 50/50.

## 2026-12-08: third T4 ablation run (occupancy term on the T4)

`eval/ablation/results/ablation-t4.csv` (Kaggle, notebook from 112c87c, S = 3158; the
previous run moved to `ablation-t4-2.csv`, shown as run 2 in RESULTS.md). All rows ok; correctness as
before (ludcmp differs at 2.4e-9 in every variant, the known nvc reassociation; symm naive within
tolerance).

**The prediction held.**
- heat-3d: gated 0.20x with 1000 GPU launches -> 2.17x with 0 launches. `occupancy-off` reproduces
  0.19x with 1000 launches.
- The other 29 kernels keep their GPU launch counts: 2mm 2, 3mm 3, the rest 0.
- Gated geomean over the 30 kernels: 1.30x -> 1.40x. hoist-checks-off is 1.41x and hoist-off
  1.40x, so hoisting over run-time checks no longer costs anything. It also wins nothing on the
  T4 at LARGE: the regions it builds stay on the host.
- Every variant that keeps the term gains the heat-3d fix (fixed-off 1.27 -> 1.38x, strided-off
  1.19 -> 1.28x); occupancy-off is 1.28x.

| variant | run 2 | run 3 |
|---|---|---|
| p05 (gated) | 1.30x | 1.40x |
| occupancy-off | - | 1.28x |
| hoist-checks-off | 1.41x | 1.41x |
| hoist-off | 1.41x | 1.40x |
| builtin | 1.35x | 1.36x |
| naive | 0.91x | 0.91x |

**Decision accuracy** (accuracy.py, T4 setup): calibrated analytic 13 -> 16 right, regret 1.17 ->
1.09, worst kernel heat-3d 5.13 -> mvt 2.46. It now beats the built-in model (1.40x vs 1.36x),
which it did not in run 2. The learned tree (LOOCV) is 26/4 right at 1.36x.

**Noise.** Kernels whose decisions are the same in runs 2 and 3 moved by up to about 12 %
(correlation 1.82 -> 1.61x, atax 0.96 -> 0.86x, syr2k 2.42 -> 2.68x; one Kaggle session each,
min of 3). Differences between variants below about 10 % on one kernel are not evidence.

Also: `eval/run_all.sh` runs the occupancy runtime checks (all-cpu and gated with
`tests/Inputs/occupancy.json`, as CI does). The static ablation table (`coverage.md`) gains the
`gpu-occupancy=off` row: same SAFE/GPU counts as default (54/45), guard text differs in 8 kernels.

## 2026-12-08: Phase 4 writing: abstract, extended abstract, figures (`docs/poster/`)

ISC 2027 research poster call (isc-hpc.com/submissions/research-poster, read 2026-12-08): title,
authors, abstract (250 words max), extended abstract (1000 words max), topic area, **and a one-page
draft poster PDF (10 MB max)**, all by Jan 20; single-blind, 3+ reviewers, criteria originality,
significance, quality, clarity; A0 portrait; one author presents in person. The call does not say
whether references or figures count toward the 1000 words, or give a template, so the texts stay
under the limits with references included and with hyphenated words split.

New: `docs/poster/abstract.md` (236 words), `extended_abstract.md` (962; 997 split),
`sources.md` (every number -> its committed file, claims deliberately not made),
`figures.py` -> `figures/{apps,t4,correctness}.{svg,png}` (read from the committed CSVs; the
correctness rate is summarize.py's wrong / (wrong + correct), asserted equal to its table).

**Review (fact-check agent, 26 findings).** Fixed in the texts:
- Archer ran at 4 threads (exact outputs at 2/8/16), on MEDIUM with CPU pragmas only; P05's rows
  are from tool 284222f (not re-run since).
- CoMD always runs `-whole-program` (7/15 needs it and -fp-reductions; without either 2/15); LJ's
  0.89-0.91 is with -fp-reductions.
- Exact hex-float checks are PolyBench only (XSBench: checksum; CoMD: energies to 1e-9).
- T4: offloading everything beats P05 by > 10 % on 11 kernels, including 2mm and 3mm, the only
  kernels P05 sends to the GPU; P05's 1.40x is mostly host threads (1.34x without 2mm/3mm). The
  texts now say the model is too cautious on the T4. Worst naive loss is 74x (durbin 0.014x), not
  100x.
- The occupancy term only moves heat-3d, and it and other terms (strided, symbolic trips) were added
  after PolyBench runs exposed errors: stated as a limitation, occupancy ablation dropped.
- Hoisting has no measured T4 benefit (hoist-off 1.40x): dropped from the approach text.
- Related work: Par4All/PIPS (interprocedural, GPU code) now cited; PPCG "does not analyse calls"
  (only Polly-ACC is sourced for inlining). What P05 adds over PIPS stays unclaimed until its paper
  is read ([verify]).
- No direction vectors: the tests decide per loop whether two iterations touch the same element.
- Soundness wording: "assumes C's aliasing and overflow rules"; "otherwise the loop stays
  sequential"; visible-caller proofs need static functions or -whole-program.
- iter-locals-off range is 0.16-0.34 (opt1 included); symbolic-trips "more than halves".
- XSBench: "4 of the expert's 5 `parallel for` loops" (the task sort is out of scope).
Not fixed (open): no T4 all-cpu baseline exists, so a reviewer can ask whether threading every
SAFE loop on the T4 host does as well as P05; candidate for the next Kaggle run. The M4 headline
(2.08x) is the 2026-11-20 tool, the only run with Polly; the current tool measured 2.24x.

**Found while building the poster example (open, not fixed):**
- Row arguments of 2D arrays are not substituted: `dot(A[i], ...)` and `dot(&A[i][0], ...)` with
  `double A[N][N]` give "argument is not a named pointer or array plus an offset" (UNKNOWN). The
  linearized form `dot(&A[i * N], ...)` with `double A[N * N]` works. Passing rows to helpers is a
  common C idiom; a coverage gap for the paper.
- A callee's own loop over a parameter is priced as one iteration: `dot(a, b, m)` with
  `for (k < m)` called with `m = N = 2048` priced 16384 ops per outer iteration (body 10240,
  callees 6144) where the real work is ~8.4M flops, so the T4 model called the loop
  "transfer-bound" and chose the CPU. -symbolic-trips covers inner loops of the nest, not loops
  inside callees. Affects decisions (not safety) on application code with compute in helpers.

**Draft poster** (`docs/poster/poster.tex`, LaTeX by the user's choice; tikzposter, built with
Tectonic -> `poster.pdf`, A0 portrait = the call's 2384 x 3370 px at 72 dpi). Two columns: problem +
comparison table (unverified cells daggered), pipeline diagram, a real report/rewrite of a small
example (`docs/poster/example/`; guard abridged), limitations | correctness, M4 table, T4 figure,
applications figure + ablations. tikzposter's `\title` wraps text in `\scalebox` (no line breaks),
so the layout uses its own `\postertitle`; the QR code (repo URL) is pre-rendered into a box because
`\qrcode` inside the title node breaks. Placeholders: author, affiliation, email.

## 2026-12-15: T4 baseline notebook (all-cpu + naive in one session)

The open reviewer question from 2026-12-08: on the T4 machine P05's 1.40x is mostly host
threads, so does threading every SAFE loop on the host (`-policy all-cpu`) do as well? No T4
all-cpu run exists. `make_gpu_notebook.py --baseline` writes `eval/colab/baseline_t4.ipynb`:
`seq`, `seq-mp`, gated `p05`, `p05-naive`, `p05-all-cpu` (`BASELINES`), all in one session,
since Kaggle noise between sessions is ~12 % per kernel and naive and gated must be compared
against all-cpu measured on the same host. Output `baseline-t4.csv` goes to
`eval/polybench/results/`. Smoke test of the generated command itself (MINI, host offload in
Docker, 30 kernels x 5 variants): all ok, 27 exact + 3 within tolerance per P05 variant.

## 2026-12-15: related work read in full (PIPS, Cetus, OpenMPC, Polly-ACC)

Read the four papers behind the poster's daggered cells (PDFs from the authors' sites / IMPACT
2011 / hgpu.org; iPat/OMP is paywalled at IEICE and stays [verify], AutoPar unread). Findings
(sections in `docs/related_work.md`):
- **PIPS/Par4All is the closest prior work.** Convex array regions (Creusillet & Irigoin 1996) are
  interprocedural summaries translated at call sites, used for parallelization and for host/GPU
  transfers; §4.1 describes an offload test comparing a symbolic complexity polynomial with the
  regions' footprint polynomial (compile or run time). So call-site-aware summaries are not P05's
  novelty by themselves; the texts now credit PIPS and rest the claim on the combination (measured
  three-way choice with run-time guards, run-time overlap checks choosing GPU or host, standard
  OpenMP target output, expert comparison). The poster's P05 "summaries" cell is no longer bold; its
  priced-choice cell reads "3-way, calibrated".
- **Polly-ACC: our text was wrong.** It does not "rely on link-time inlining": calls are seen after an
  optional inline cycle (§4.1), and LTO is only mentioned for lbm as something that "may be possible"
  (§6.3). Its offload test is a three-layer work threshold (§4.6: >= 2 loops or >= 40 instructions,
  a parallel permutable band, >= 10·512² dynamic instructions, run-time checked for parametric
  bounds), GPU or sequential host code, no transfer term. Extended abstract and poster fixed.
- **Cetus (2009)** has no interprocedural analysis (ammp's loops missed for that reason).
- **OpenMPC** turns every OpenMP work-sharing region into a CUDA kernel: no GPU/CPU decision.
Extended abstract: 961 words (995 with hyphens split), two sentences trimmed to pay for the new
wording. Poster rebuilt; the table fits.

## 2026-12-15: callee loops priced at the call (`-callee-trips`) and `-outer-wins`

**The gap** (found while drafting the poster, 2026-12-08): a loop inside a callee whose trip count
is not a constant was counted once in the cost model (`functionOps` is a flat count per function).
So `y[i] = dot(&a[i*m], x, m)` cost 4 ops per iteration instead of 1 + 3m, and such loops were
threaded (or declined) where the GPU pays.

**`-callee-trips`** (default on). `SummaryAnalyzer::composeCalls` already substitutes each call's
arguments into its callees' loop ranges (`substituteRanges(..., OnlyParams=true)`) and merges them
into `LoopAccesses::Ranges`. Two calls with different lengths merge to no range, so the
substituted ranges are now also kept per call (`LoopAccesses::CallRanges`). `RegionPlanner::plan`
turns them into `RegionPlan::CallTrips[{call in the loop's body, callee ForStmt}]` with the
inner-loop rule (-symbolic-trips):
- The loop must have no constant trip count and a nonzero step. Its counter must be a local
  declared in the loop's own init (one counter over two loops has one merged range).
- Its length is Hi - Lo + 1, from the call's range when its ends name only fixed variables, else
  widened by `boundingRange` over the loop's ranges with the call's in place (triangular
  `dot(x, x, i)`: n - 1).
- A constant length becomes `ceil(len / |step|)`. A symbolic text, scaled by `1 / |step|`, is
  used only if its names are nameable at the loop and are not field paths; the names go in
  `RegionPlan::CallWorkNames`.
- Needs -symbolic-trips, so `-symbolic-trips=off` (the ablation row) still prices no loop by its
  range.

Both counters descend into the callee's body for such a call instead of adding `functionOps`
(`CallScope` in Profitability.cpp):
- `ScaledOpCounter` gives the ops/iteration line and uses constant lengths only.
- `WorkCounter` gives the guard's work polynomial W.

Known functions keep their flat count, and recursion is guarded (it is UNKNOWN before pricing
anyway). Safety, accesses and map() clauses never change; only prices and targets do.

**Review (separate agent): no wrong output, crash or verdict change; 2 wrong decisions, both
fixed.**
1. *A callee's loop turning GPU declined its caller.*
   - **Case:** `top: for i { g(&a[i*m], p, m) }`, where `g: for k { row[k] = h(p, m) + k }`.
     With h's loop priced, g's loop picked the GPU, and the Phase 2.3 rule
     (`declineNestedConstructs`) then made top's loop SEQUENTIAL.
   - **Measured on the M4:** 13.0 s vs 0.039 s (n = 200000, m = 40), because each call ran the
     target region's host fallback.
   - **Not new:** the old tool already did this with an inline inner loop. Callee pricing makes it
     common.
   - **Fix, `-outer-wins` (default on):** the callee's loop (this file's) loses the GPU and keeps
     host threads if they pay (`hostOnlyNested`, kept across repricing). The caller keeps its
     pragma.
   - **Why this is legal:** a `parallel for` reached from another construct was already allowed.
     Hoisting already refuses loops in functions an emitted loop calls.
   - **Limits:** each callee loop is marked at most once (else the caller is declined, as before).
     Another file's loops still decline the caller.
   - **Fixture change:** tests/maps.c `scale_row` is CPU_PARALLEL now, and `callee_rows` GPU
     (was SEQUENTIAL). This is a target change on SAFE loops, allowed by the fixture rule.
   - **Caveat:** on the device, the callee's `parallel for` runs inside the target region (legal,
     serialized by clang). nvc is untested on that shape; PolyBench has no calls, so the T4 runs
     don't meet it.
2. *Names that change inside a hoisted region.*
   - **Case:** a callee length naming the time loop's `t` went into WorkNames. Hoisting then put
     the loop in NoTrips, which dropped the inner `j < m` loop's trips as well, and decisions
     flipped both ways.
   - **Fix:** CallWorkNames are kept apart. A region that can't name them prices with constant
     callee lengths only (`NoCallTripTexts`), and the inner loops' trips stay.

Nits kept, as for inner loops:
- An empty or negative range gives a negative or squared-negative length.
- Early exits are priced at the full range.
- Strided pricing treats a column walk as amortized once the work is symbolic.

**Off = old:** `-callee-trips=off -outer-wins=off` is byte-identical to f7f10f5 (reports and
rewrites) on all of tests/ and benchmarks/ (default, m4, kaggle-t4 machines), PolyBench LARGE (m4,
t4), XSBench (m4, t4) and CoMD (m4, t4, with and without -fp-reductions).

**On vs old:**
- PolyBench, CoMD and the poster example are unchanged.
- XSBench: three CPU thresholds are lower (M4: 8192/8192/32768 -> 4096/2048/4096 lookups or
  particles). pick_mat's triangular `j = i .. 1` loop is now priced at 11 trips instead of 1.
  This doesn't matter at real sizes.
- Fixtures: interlock/maps/nests/summaries loops that call a helper with a loop move from host
  threads to the GPU on the default and T4 machines. Guard lines in tests/nests.c:458 and
  tests/summaries.c:226 are updated (CPU -> GPU, same verdict).

New `tests/calleework.{c,test}` (12 cases, incl. the review's two; `.test` pins
`-callee-trips=off` and `-outer-wins=off`), `eval/runtime/calleework_main.c` (in CI natively and
with OFFLOAD=1, naive and gated).

The ablation scripts have no `-callee-trips` / `-outer-wins` row. PolyBench (no calls) is
byte-identical either way, so the recorded tables stand.

## 2026-12-15: poster T4 figure from the one-session baseline; second fact-check

The T4 figure (`docs/poster/figures.py` t4()) now reads `eval/polybench/results/baseline-t4.csv` and
shows three strategies per kernel (P05, every SAFE loop threaded, every SAFE loop offloaded), so no
plot mixes Kaggle sessions. The texts quote that run: 1.41x / 1.20x / 0.90x, 77x worst loss
(durbin), offloading everything faster by >10% on 9 kernels (the earlier ablation run gave 1.40x /
0.91x, 74x, 11; same ranking, ~12 % per-kernel Kaggle noise). The mentor's advice (2026-12-15): the
T4 GPU misses are future work, not a limitation; the poster block is now "Future work".

A second fact-check recomputed ~75 claims from the raw files: no number contradicted; 2 overclaims,
2 unsupported claims and 9 nits fixed (list in `docs/poster/sources.md`). It also confirmed that
today's tool reproduces the T4 notebook's 90 rewrites, the correctness run's pragma sets and the
poster example byte for byte. `docs/poster/abstract.md` is tracked now (`.gitignore` rule anchored
to `/ABSTRACT.md`).

## 2026-12-16: row arguments of multi-dimensional arrays (`-row-args`)

The gap found while building the poster example (2026-12-08): `dot(A[i], x, n)` and
`dot(&A[i][0], x, n)` with `double A[N][N]` gave "argument is not a named pointer or array plus an
offset", so every loop that hands a row to a helper was UNKNOWN. Now (`-row-args`, default on;
off = byte-identical to 0b8ead5 on tests/, benchmarks/, PolyBench, XSBench and CoMD):
- `AffineAccess.cpp` `arrayRowArg` (only where `splitPointer` fails): `A[X]`, `&A[X][c]`, the
  whole array `A`, `&A[e]`, any of them plus or minus integers, for a named true
  multi-dimensional array, an unmodified pointer to rows, or a field path (`s->atoms->f[i]`,
  `real3 *f`); every dimension after the first constant (no VLA rows). `CallArg::RowOf` /
  `RowDims` / `RowExtents`.
- `Summaries.cpp` `composeArrayRow`: the callee's p[e][...] becomes A[X...][c + e][...], the
  access the caller would get writing `A[X][c + e]` itself, and is tested per dimension like a
  native one. `addressArgs` looks through pointer arithmetic (`A[i] + 1`), so the row's own
  address-taken access is dropped as for a direct argument.

**Soundness rests on C's row rule** (a subscript stays inside its row: C11 6.5.6p8, J.2 "a[1][7]
given int a[4][5]"), which the per-dimension test already assumes for native `A[i][k]`. So the
composition refuses what visibly breaks it: either end of the callee's subscript range that the
loop ranges put outside the row (an unknown end is trusted to the rule), and any step of a row or
more (`p[r * N + j]`: a row pointer used as a flat matrix). A failed row argument carries no
rank (`Rank = 0`), so no extent of the base is applied to the callee's subscripts.

**Adversarial review (2026-12-16): 3 false SAFE, fixed** (all runtime-confirmed, offload ones
aborted on the host device):
1. `A[i] - 1` with a symbolic callee length: the outside check needed both ends constant.
2. `bump_row(A[0], i)` writing `p[r * N + j]`: flat indexing through a row (also a wrong
   `map(G[0:1][0:48])` for the read-only version).
3. (found re-running 1's reproducers after the fix) `A[i] + N`: a range starting past the
   row's end was not tested.
All three are cases 15-18 of `tests/rows.c`. Held up: same-array rows in one call, run-time
overlap guards with aliasing pointer-to-rows parameters, casts, VLAs, arrays of pointers,
unions, changing bases, recursion, cross-file, 3-D planes, map() sections and target data
hoisting with OFFLOAD=1. Pre-existing, not this change: native `A[i][k - 1]`, `A[i][k + N]`
and `A[0][i * N + j]` are SAFE by the same row rule (a flat walk through a true 2-D array is
undefined behaviour in C, but common); the same holds for a symbolic callee length past the
row. Candidate: apply the same end/step refusal to native accesses.

**Results:** PolyBench and XSBench unchanged (their kernels don't pass rows). CoMD: 3 more SAFE
loops, all force/state zeroing through `zeroReal3(s->atoms->f[ii])` (ljForce.c:158, eam.c:239,
initAtoms.c:39); expert loops matched 4 -> 6 of 15, 7 -> 9 with -fp-reductions.
`eval/ablation/coverage.py` regenerated with a `row-args=off` row (and in "all rules off"), plus
the `-callee-trips=off` / `-outer-wins=off` decision rows: PolyBench and CoMD unchanged by those;
XSBench 3 CPU thresholds (as 7d0c200 said). The coverage tables had not been regenerated since
7d0c200, so XSBench's symbolic-trips=off and naive rows moved too.

New `tests/rows.{c,test}` (18 cases) + `eval/runtime/rows_main.c` (in CI natively and with
OFFLOAD=1, naive and gated). Pre-existing nit seen on the way: the pricing text shows
`map(to: s->f[...])` for a written field path (field paths are never offloaded, so only the
text is wrong).
