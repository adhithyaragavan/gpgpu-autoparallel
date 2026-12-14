// Profitability — the Days 11-13 pass: for a loop the safety analysis has
// already cleared, decide *which target it should run on*, and say why in
// numbers rather than adjectives.
//
// This is the one place the project claims judgement rather than analysis.
// "Safe to parallelize" and "worth parallelizing" are different questions, and
// the brief's success criterion is explicitly the second one — a tool that
// offloads everything it is allowed to offload has not made a decision.
//
// ---------------------------------------------------------------------------
// The rule set
// ---------------------------------------------------------------------------
//
// Features, all derived from facts earlier passes already established plus one
// walk of the loop body:
//
//   trip count T  — LoopInfo::TripCount, or symbolic (LoopInfo::BoundText)
//   stride s      — LoopInfo::Step
//   data volume   — the ArrayRegions below: distinct array bases, whether each
//                   is read/written, element size from the AST type
//   ops/iteration — arithmetic in the loop body *plus* arithmetic in every
//                   function transitively reachable from its callees
//
// That last one is the genuinely interprocedural half, and it matters for
// exactly the same reason the safety pass's transitive walk did. In
// benchmarks/example.c the loop body is `data[i] = scale(data[i], factor)`:
// zero arithmetic operations are visible intraprocedurally. A cost model that
// stopped at the call boundary would price this loop at 0 flops and decline
// it for the wrong reason. Crossing the boundary is what makes the number
// real.
//
// The decision itself is a cost model, not a score. Each target pays the
// greater of its compute time and its memory time (roofline reasoning, kept
// deliberately coarse), and the cheapest wins:
//
//   t_seq = max(flops / CpuGFs,           touched / (DramBW * SingleCoreShare))
//   t_cpu = max(flops / (CpuGFs * Cores), touched / DramBW) + ThreadStartUs
//   t_gpu = KernelLaunchUs + transfer / PcieBW
//                          + max(flops / GpuGFs, touched / GpuBW) * max(1, S/P)
//
// The last factor (Phase 3.3, -gpu-occupancy) is the occupancy term: P is
// how many parallel iterations the GPU pragma hands out (the trip count,
// times the inner loop's under collapse(2)), S how many the device needs to
// reach its measured rates (MachineModel::GpuSaturationIters; 0 = not
// modelled, factor 1). heat-3d's uncollapsed loop hands out 118 iterations,
// each a serial 118x118 nest, and ran 11x slower on the T4 than the model
// said (NOTES 2026-12-06).
//
// `transfer` (host<->device, over PCIe) is deliberately a separate quantity
// from `touched` (DRAM traffic). Conflating them is precisely what makes naive
// models wrong about this class of loop: SAXPY touches 24 bytes per iteration
// either way, but only the GPU has to ship them across a bus first.
//
// The reported gate cascade is a rendering of this computation, not a second
// mechanism layered over it. Every bound printed in a gate line is computed
// from MachineModel — there are no hand-set thresholds to defend separately
// from the machine parameters themselves.
//
// Why the single-core DRAM share exists: one core cannot saturate a modern
// memory system (it runs out of outstanding misses long before bandwidth).
// Modelling DRAM as one flat number regardless of core count would make every
// memory-bound loop look like it gains nothing from threading, which is both
// wrong and wrong in the unhelpful direction.
//
// ---------------------------------------------------------------------------
// Stride needs no gate of its own
// ---------------------------------------------------------------------------
//
// For step s, a loop touches T elements but *spans* T*s of them, and the
// mapped region has to cover the span. So `transfer` is charged on the span
// while useful work stays on T, and poor coalescing shows up as transfer cost
// the model already prices. This is worth stating explicitly because "what
// about coalescing?" is an obvious question, and "it is already paid for in
// the transfer term" is a much better answer than a fudge factor.
//
// Scattered access needs no gate either, for a different reason: it cannot
// reach this pass at all. SafetyAnalyzer requires every array access to be
// indexed by exactly the induction variable, so `data[idx[i]]` is already
// UNSAFE. The access-pattern feature the roadmap asks for is therefore mostly
// pre-filtered by the previous stage, and what is left of it is the stride.
//
// ---------------------------------------------------------------------------
// Known limitations (documented, not papered over — see NOTES.md)
// ---------------------------------------------------------------------------
//
//   - Operation counts are *static*: a loop or a branch inside a callee is
//     counted once, not trip-count times. The estimate is therefore a lower
//     bound for control-flow-heavy callees.
//   - All operations are weighted equally; a divide or a sqrt costs the same
//     as an add.
//   - A function called from several places in one body is counted once per
//     call site, but its own internal call sites are folded flat.
//   - Cache reuse across iterations is not modelled; `touched` assumes cold
//     traffic every iteration.
//   - Mapped regions always start at index 0 rather than at the loop's start
//     value, so a loop over [1000, 2000) maps 2000 elements, not 1000.
//   - MachineModel's defaults are order-of-magnitude estimates for a discrete
//     PCIe-attached GPU, not measurements of any particular machine. The
//     command-line overrides are the honest mitigation: the claim this pass
//     makes is "the decision follows from these stated parameters", never
//     "these parameters describe your hardware". Phase 2.3: -machine loads
//     numbers measured by eval/calibrate/ on a real machine.
//   - Startup costs (the runtime's, the device's) are paid once per
//     process, so they are priced only when the file defines main: each is
//     split across the constructs main() can reach, and across the runs of
//     each that constant trip counts around it show. It is an estimate,
//     not a bound: runs from calls in other loops and symbolic trips aren't
//     seen (the charge is too high), and a construct whose guard is false
//     may not pay (platform-dependent; the charge is too low). Counts are
//     taken before hoisting.

#ifndef P05_ANALYSIS_PROFITABILITY_H
#define P05_ANALYSIS_PROFITABILITY_H

#include "analysis/CallResolver.h"
#include "analysis/LoopInfo.h"
#include "analysis/DataRegions.h"
#include "analysis/SafetyAnalysis.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p05 {

/// Where a loop should run. Three-valued rather than the binary
/// profitable/not-profitable the roadmap sketched, for the same reason
/// SafetyVerdict is tri-state: the third case is real and collapsing it loses
/// information. A loop of 8 iterations is not "safe but not GPU-profitable,
/// so thread it" — starting a thread team costs more than the loop does, and
/// saying CpuParallel there would be a decision the model itself contradicts.
enum class OffloadTarget {
  GpuOffload,
  CpuParallel,
  Sequential,
};

llvm::StringRef toString(OffloadTarget T);

/// Day 21: which decision procedure ProfitabilityAnalyzer::analyzeLoop runs.
/// Gated is every day before this one -- the cost-model argmin. Naive is the
/// brief's own strawman ("a tool that offloads everything it is allowed to
/// offload has not made a decision", see the header comment above): every
/// SAFE loop is GPU-offloaded unconditionally, guards dropped, without
/// consulting the cost model's verdict. The cost model still runs either way
/// -- Naive overrides its Target after the fact, it never skips computing it
/// -- so the report shows the full cascade *and* the override, and the
/// two policies are the same code path modulo one decision point
/// (ProfitabilityAnalyzer::applyPolicy), not two different analyses.
enum class Policy {
  Gated,
  Naive,
  /// Testing/evaluation only: every SAFE loop gets an unconditional CPU
  /// `parallel for`, cost model computed but not consulted. Exercises the
  /// safety verdicts on their own (scripts/check_parallel.sh runs every SAFE
  /// loop in parallel this way and compares against a sequential build).
  AllCpu,
};

/// Reads the -policy flag. Defaults to Gated, matching every construction
/// site's default before this flag existed -- a run with no -policy is
/// byte-identical to yesterday's tool.
Policy policyFromFlags();
/// Phase 3.2: -naive-host=threads (the default)? See Profitability.cpp.
bool naiveHostThreadsFromFlags();


/// Command-line category owning both the tool's own options and the machine
/// model overrides. It lives here rather than in main.cpp because the options
/// it owns do; the driver only needs it to hand to CommonOptionsParser, which
/// keeps main.cpp wiring-only in the same way printSafetyReport does.
llvm::cl::OptionCategory &optionCategory();

/// The hardware the cost model prices against. Every threshold this pass
/// reports is derived from these six numbers, so this struct is the entire
/// surface that has to be justified — and every field is overridable from the
/// command line, so "is this just tuned to your benchmarks?" is answered by
/// re-running with different hardware rather than by argument.
struct MachineModel {
  /// Fixed cost of getting a kernel onto the device at all, paid once per
  /// loop regardless of size. This is what makes small loops unprofitable no
  /// matter how favourable everything else looks.
  double KernelLaunchUs = 10.0;

  /// Host<->device link. PCIe 3.0 x16 delivers ~12 GB/s of the nominal 16;
  /// raise it to ~64 to model an NVLink-class attach.
  double PcieBandwidthGBs = 12.0;

  /// Device double-precision throughput.
  double GpuThroughputGFs = 500.0;

  /// Device memory bandwidth (HBM/GDDR), used for the device-side roofline.
  double GpuBandwidthGBs = 700.0;

  /// Phase 3.3 (-gpu-occupancy): how many parallel iterations a kernel
  /// needs for the device to reach GpuThroughputGFs/GpuBandwidthGBs. A GPU
  /// loop that hands out P < S iterations (its trip count, times the inner
  /// loop's under collapse(2)) runs each serially on far fewer lanes than
  /// the device has: its compute time is scaled by S / P. Measured by
  /// eval/calibrate/'s `tpar` sweep (the key saturation_iterations). 0 = not
  /// modelled, every loop priced as filling the device (the built-in
  /// defaults, and machine files without the optional key).
  double GpuSaturationIters = 0.0;

  /// Host double-precision throughput, per core.
  double CpuThroughputGFs = 4.0;

  unsigned CpuCores = 8;

  /// Aggregate host memory bandwidth, saturated only by all cores together.
  double DramBandwidthGBs = 20.0;

  /// Fraction of DramBandwidthGBs a single core can actually reach. See the
  /// header comment: one core runs out of outstanding misses long before it
  /// runs out of bus.
  double SingleCoreDramShare = 0.25;

  /// Cost of spinning up an OpenMP thread team.
  double ThreadStartUs = 5.0;

  /// Phase 2.3: one-time costs a process pays at its first construct of
  /// each kind -- the OpenMP runtime's start for a host `parallel`, the
  /// device's (context, image load) for a `target`. 0 means not modelled,
  /// which is what the built-in defaults say; a -machine file supplies the
  /// measured values. See ProfitabilityAnalyzer::setStartupCharge.
  double CpuInitUs = 0.0;
  double GpuInitUs = 0.0;

  /// Phase 3.2 (-strided): one iteration of a column walk, in ns: on one
  /// thread, and all threads together (total time / iterations). A loop
  /// whose accesses move a cache line or more per innermost iteration costs
  /// at least this per such access. 0 = not modelled (the built-in
  /// defaults, and machine files without the optional keys).
  double StridedAccessNs = 0.0;
  double StridedAccessAllNs = 0.0;
  /// The same as tables of (column length in rows, ns), rows increasing,
  /// when the machine file gives them as [[rows, ns], ...]: the cost
  /// depends on how many rows a walk covers (cache, then TLB reach; NOTES
  /// 2026-11-30). Then StridedAccess[All]Ns hold the longest entry's ns.
  /// Empty for plain numbers, which hold at any length.
  std::vector<std::pair<double, double>> StridedRowsNs, StridedRowsAllNs;
  /// Phase 3.2: optional, with the tables only: all threads together when
  /// each walks its own columns (the parallel loop's counter picks the
  /// column, adi's u[j][i] under a parallel i). StridedRowsAllNs is
  /// measured with every thread on the same columns (2mm's B[k][j] under a
  /// parallel i). Empty: StridedRowsAllNs prices both.
  std::vector<std::pair<double, double>> StridedRowsOwnNs;
  double StridedAccessOwnNs = 0.0; ///< its longest entry, as above

  /// Phase 3.2: the column-walk cost in ns for a walk over Rows rows (-1:
  /// unknown, priced as the longest entry), on one thread or all:
  /// interpolated linearly in the table, clamped at its ends.
  double stridedNs(bool All, double Rows, bool Own = false) const;

  /// False for a machine file with no "gpu" section (a host without a
  /// device): the cost model never chooses GPU offload.
  bool HasGpu = true;

  /// The -machine file's "name" and path, for the report; empty for the
  /// built-in defaults.
  std::string Name, Source;
};

/// Reads the MachineModel: the built-in defaults, then the -machine JSON
/// file (eval/calibrate/README.md has its format), then every machine flag
/// given explicitly on the command line. Call after CommonOptionsParser has
/// parsed argv. Fails on an unreadable file, an unknown key, or a section
/// missing one of its fields.
llvm::Expected<MachineModel> machineModelFromFlags();

/// Modelled time on each target, in microseconds, plus the intermediate
/// quantities the report needs to explain where those times came from.
struct CostEstimate {
  double SeqUs = 0.0;
  double CpuUs = 0.0;
  double GpuUs = 0.0;

  // GPU breakdown, so the report can say *which* term dominated rather than
  // just quoting a total.
  double GpuLaunchUs = 0.0;
  double GpuTransferUs = 0.0;
  double GpuComputeUs = 0.0;

  double Flops = 0.0;
  double TransferBytes = 0.0;
  double TouchedBytes = 0.0;

  /// Flops per byte moved across the bus. The single number that decides
  /// most of these loops.
  double Intensity = 0.0;

  /// Intensity at which offload starts to pay, derived from the machine
  /// model alone (independent of this loop). Reported alongside Intensity so
  /// the comparison is visible rather than implied.
  double BreakEvenIntensity = 0.0;
};

struct ProfitabilityVerdict {
  OffloadTarget Target = OffloadTarget::Sequential;

  /// Scalar data-sharing clauses to append to the pragma (from the safety
  /// verdict), e.g. " private(j) reduction(+: sum)".
  std::string ScalarClauses;

  /// Phase 2.1: the GPU pragma collapses this loop with its child
  /// (LoopSafety::Collapse2). The CPU pragma doesn't: host threads already
  /// outnumber few outer iterations rarely, and collapsing can cost the
  /// inner loop its vectorization.
  bool Collapse2 = false;

  /// Phase 1.6: run-time no-overlap checks the loop's safety depends on
  /// (LoopSafety::AliasGuard). Conjoined into every parallel pragma's if(),
  /// under every policy; a loop that has one is never GPU-offloaded, except
  /// as below.
  std::string AliasGuard;
  /// Phase 3.2: a GPU loop with an AliasGuard: the rewriter emits
  /// `if (AliasGuard) { <GPU loop> } else { <original loop> }`
  /// (-gpu-alias-checks).
  bool AliasBranch = false;
  /// The branch's condition: AliasGuard && RegionPlan::SectionApart.
  std::string BranchCheck;

  /// Phase 2.1: run-time conditions the map() sections need (RegionPlan::
  /// MapGuard), conjoined into the GPU pragma's if(target:) under every
  /// policy; and map(tofrom:) clauses for lastprivate/reduction scalars.
  std::string MapGuard;
  std::string ScalarMaps;
  /// Regions came from RegionPlanner (sections from the ranges, so a
  /// descending loop is mapped correctly).
  bool RangeMaps = false;

  /// False when the loop never reached the cost model — an unsafe or
  /// unverifiable loop is not "modelled and found unprofitable", it is not
  /// modelled at all, and the report must not imply otherwise.
  bool Evaluated = false;

  /// Set when the target is GpuOffload but the trip count is only known at
  /// run time: the source-level condition under which offload wins, e.g.
  /// "n >= 16384". Week 3 renders this as OpenMP's own if() clause. The
  /// threshold is solved from the cost model's crossover point, never picked.
  std::optional<std::string> GuardExpr;

  /// Whether the model shows threading the host beating running the loop
  /// sequentially. Computed for every Evaluated loop regardless of which
  /// Target was ultimately chosen — codegen consults this on its own (e.g.
  /// to decide whether a GPU loop declined for another reason may still
  /// degrade to a CPU-threaded pragma), and must never emit `parallel for`
  /// when this is false: that would be a pragma the cost model itself
  /// contradicts. Phase 3.2: under -policy naive (-naive-host=threads) and
  /// all-cpu it is forced true and means "host threads allowed": those
  /// policies don't consult the cost model.
  bool CpuBeatsSeq = false;

  /// The CPU-vs-sequential analogue of GuardExpr: set only when the trip
  /// count is symbolic and threading beats sequential above some threshold
  /// (CpuBeatsSeq is true but not unconditionally). Same closed form and
  /// power-of-two rounding as GuardExpr, solved from where thread-start
  /// overhead stops dominating. Empty when the trip count is statically
  /// known — no runtime test is needed then, since t_cpu vs t_seq was
  /// already decided numerically — or when CpuBeatsSeq holds for every n.
  std::optional<std::string> CpuGuardExpr;

  std::vector<ArrayRegion> Regions;

  /// Per-iteration operation count, split so the report can show how much of
  /// it was invisible without crossing a call boundary.
  double OpsInBody = 0.0;
  double OpsInCallees = 0.0;

  /// |LoopInfo::Step|.
  int64_t Stride = 1;

  /// Trip count used for the model, when statically known.
  std::optional<int64_t> TripCount;

  CostEstimate Costs;

  /// Plain-English findings, in the order they were reached.
  std::vector<std::string> Reasons;
};

/// Prices loops against a MachineModel. Memoizes per-function operation
/// counts, mirroring SafetyAnalyzer::getEffects — several loops can reach the
/// same helper, and the count is a fact about the function, not the loop.
class ProfitabilityAnalyzer {
public:
  /// PolicyMode defaults to Gated so every pre-Day-21 construction site
  /// (there is exactly one, in main.cpp) keeps building the same analyzer it
  /// always has without being touched.
  ProfitabilityAnalyzer(CallResolver &Resolver, clang::ASTContext &Ctx,
                        MachineModel Machine, Policy PolicyMode = Policy::Gated)
      : Resolver(Resolver), Ctx(Ctx), Machine(Machine), PolicyMode(PolicyMode) {}

  /// Static arithmetic operation count of FD's own body, excluding anything
  /// it calls. Memoized.
  double getOpCount(const clang::FunctionDecl *FD);

  /// Full verdict for one loop. Safety is a gate, not an input to the model:
  /// anything other than SafetyVerdict::Safe returns Sequential with
  /// Evaluated == false, without pricing the loop at all. Runs the cost
  /// model (priceLoop) unconditionally, then applies PolicyMode
  /// (applyPolicy) -- under Naive this overrides Target on top of a verdict
  /// that was still fully computed, so the report always shows the cascade
  /// a naive policy is ignoring, not just its outcome.
  ///
  /// Plan (Phase 2.1, -maps=ranges): map sections from RegionPlanner, which
  /// also switches on range-based transfer pricing and op counts that
  /// multiply by constant inner trip counts (see setLoops). Null keeps the
  /// pre-2.1 model (-maps=bound).
  ProfitabilityVerdict analyzeLoop(const LoopInfo &LI, const LoopSafety &Safety,
                                   const RegionPlan *Plan = nullptr);

  /// Phase 2.1: every loop in the translation unit, so op counts can
  /// multiply a constant-trip inner loop's body (in the loop or in a
  /// callee) by its trip count. Only used when a RegionPlan is given.
  void setLoops(const std::vector<LoopInfo> &All);

  /// Phase 2.2/2.3: the gated verdict for a loop inside a hoisted `target
  /// data` region, its transfer term scaled by TransferScale: its share of
  /// the region's transfer per run of this loop, relative to what its own
  /// map() clauses would move (Hoisting.h says how the share is computed).
  /// 0 prices no transfer at all (the optimistic bound hoisting uses to
  /// find candidates). No policy is applied.
  ProfitabilityVerdict priceResident(const LoopInfo &LI,
                                     const LoopSafety &Safety,
                                     const RegionPlan &Plan,
                                     double TransferScale,
                                     bool NoInnerTrips = false,
                                     bool NoCallTripTexts = false);

  /// Phase 2.3: the startup costs (MachineModel::CpuInitUs/GpuInitUs) this
  /// loop is charged per run, should it run on the host's threads or on
  /// the device. Set by the driver only when the whole program is visible
  /// (the file defines main): each cost is split across the constructs
  /// that pay it. Added to the fixed costs (thread start, kernel launch).
  struct StartupCharge {
    double CpuUs = 0.0, GpuUs = 0.0;
    std::string Note; ///< report line saying where the numbers came from
  };
  void setStartupCharge(const clang::ForStmt *Loop, StartupCharge C);

  /// Phase 2.3 review: this loop gets no pragma, Why says so (see
  /// declineNestedConstructs). Kept across repricing.
  void declineNested(const clang::ForStmt *Loop, std::string Why);
  /// Phase 4 (-outer-wins): this loop gets no target region, Why says so
  /// (it runs inside another construct; see declineNestedConstructs). It
  /// keeps host threads if they pay. Kept across repricing.
  void hostOnlyNested(const clang::ForStmt *Loop, std::string Why);

  /// Intensity above which offload beats a fully threaded host, for this
  /// machine model, in the large-loop limit where launch cost vanishes.
  double breakEvenIntensity() const;

private:
  /// The Days 11-13 cost model, unchanged by Day 21: computes the gated
  /// verdict exactly as before. analyzeLoop calls this first regardless of
  /// PolicyMode.
  ProfitabilityVerdict priceLoop(const LoopInfo &LI, const LoopSafety &Safety,
                                 const RegionPlan *Plan);
  double inspectUsPerIter(const LoopSafety &Safety) const;

  /// Phase 3.3 (-gpu-occupancy): the inner loop's share of the parallel
  /// iterations the GPU pragma hands out: 1 without collapse(2), else the
  /// collapsed child's trip count, a constant or (Text) a run-time
  /// expression; nullopt when it can't be said (no cap is applied then).
  struct ParFactor {
    double Const = 1.0;
    std::string Text; ///< non-empty: times this expression
  };
  std::optional<ParFactor> parallelFactor(const LoopInfo &LI,
                                          const LoopSafety &Safety,
                                          const RegionPlan *Plan) const;

  /// Phase 2.1 op count of S: own operations, and callees' (counted at each
  /// call, transitively), each multiplied by the constant trip counts of the
  /// loops around it.
  /// With Plan (Phase 4, -callee-trips): a call Plan has CallTrips for is
  /// counted through its callee's body, those loops by their trips.
  void countOps(const clang::Stmt *S, double &Own, double &Calls,
                const RegionPlan *Plan = nullptr);
  double functionOps(const clang::FunctionDecl *FD);

  /// Day 21: overrides V.Target in place when PolicyMode is Naive. A no-op
  /// under Gated. See the Policy enum's comment for what Naive means and
  /// why CpuBeatsSeq is left untouched.
  void applyPolicy(ProfitabilityVerdict &V);

  CallResolver &Resolver;
  clang::ASTContext &Ctx;
  MachineModel Machine;
  Policy PolicyMode;
  /// priceResident in progress: the factor on host<->device transfer.
  double TransferScale = 1.0;
  /// priceResident in progress: inner loops count once (the guard can't
  /// name their bounds), as with -symbolic-trips=off.
  bool NoInnerTrips = false;
  /// Phase 4: price callee loops only by constant lengths at the call.
  bool NoCallTripTexts = false;
  llvm::DenseMap<const clang::ForStmt *, StartupCharge> Startup;
  llvm::DenseMap<const clang::ForStmt *, std::string> Nested;
  llvm::DenseMap<const clang::ForStmt *, std::string> NestedHost;
  llvm::DenseMap<const clang::FunctionDecl *, double> OpCache;
  llvm::DenseMap<const clang::ForStmt *, const LoopInfo *> LoopOf;
  /// setLoops' vector (LoopInfo::Children index it), or null.
  const std::vector<LoopInfo> *AllLoops = nullptr;
  llvm::DenseMap<const clang::FunctionDecl *, double> FnOps;
  llvm::DenseSet<const clang::FunctionDecl *> Counting;
};

/// The function a statement is in (canonical), or null.
const clang::FunctionDecl *functionOf(clang::ASTContext &Ctx,
                                      const clang::Stmt *S);

/// Every function (canonical) a call in Loop may reach: its callees and
/// what they reach in turn.
llvm::DenseSet<const clang::FunctionDecl *>
reachableFrom(CallResolver &Resolver, const LoopInfo &Loop);

/// Which loops the rewriter annotates: 0 none, 1 CPU, 2 GPU. Outermost
/// annotated loops written in the main file only.
std::vector<int> constructKinds(const clang::SourceManager &SM,
                                const std::vector<LoopInfo> &Loops,
                                const std::vector<ProfitabilityVerdict> &Vs);

/// Phase 2.3 review: a `target`/`teams` construct may not run inside
/// another construct (a teams region inside a host `parallel` aborts the
/// runtime when an outer if(target:) is false). A loop that would be
/// annotated while a function it calls has a GPU loop of its own is
/// declined instead: the callee keeps its pragma, which serves every
/// caller. Repeated until nothing changes; a decline is never undone. A
/// CPU `parallel for` reached from another construct is left alone
/// (nested parallelism is allowed). Phase 4 (-outer-wins, default): the
/// callee's loop (in this file) loses its target region instead, keeping
/// host threads if they pay, so the outer loop keeps its pragma; another
/// file's loops still decline the caller.
void declineNestedConstructs(
    ProfitabilityAnalyzer &Profit, clang::ASTContext &Ctx,
    CallResolver &Resolver, const std::vector<LoopInfo> &Loops,
    const std::vector<LoopSafety> &Safety,
    const std::vector<std::optional<RegionPlan>> &Plans,
    std::vector<ProfitabilityVerdict> &Verdicts);

/// Phase 2.3: prices the machine's startup costs into the verdicts, when
/// the file defines main (else returns a line saying they are not priced;
/// empty when the machine has none). A construct is a loop the rewriter
/// annotates: GPU, or CPU the model endorses, with no annotated loop
/// around it. Each startup cost is split evenly across the constructs that
/// would pay it (the loop itself counted in; only loops main() can reach),
/// then across its runs that
/// constant trip counts of loops around it show; every loop is repriced
/// with its charge until no target changes.
std::string chargeStartup(ProfitabilityAnalyzer &Profit,
                          const MachineModel &Machine, clang::ASTContext &Ctx,
                          CallResolver &Resolver,
                          const std::vector<LoopInfo> &Loops,
                          const std::vector<LoopSafety> &Safety,
                          const std::vector<std::optional<RegionPlan>> &Plans,
                          std::vector<ProfitabilityVerdict> &Verdicts);

/// Human-readable report: the gate cascade, then the decision. Lives here
/// rather than in the driver, matching printLoopReport / printCallChains /
/// printSafetyReport.
void printProfitabilityReport(llvm::raw_ostream &OS,
                              const ProfitabilityVerdict &V);

} // namespace p05

#endif // P05_ANALYSIS_PROFITABILITY_H
