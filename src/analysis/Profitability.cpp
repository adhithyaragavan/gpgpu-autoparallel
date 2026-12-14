#include "analysis/Profitability.h"
#include "analysis/CrossTU.h"

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>

using namespace clang;
using namespace llvm;

namespace p05 {

llvm::StringRef toString(OffloadTarget T) {
  switch (T) {
  case OffloadTarget::GpuOffload:
    return "GPU_OFFLOAD";
  case OffloadTarget::CpuParallel:
    return "CPU_PARALLEL";
  case OffloadTarget::Sequential:
    return "SEQUENTIAL";
  }
  return "SEQUENTIAL";
}

llvm::cl::OptionCategory &optionCategory() {
  // Shared by every p05tool flag, not just the MachineModel overrides this
  // file owns — main.cpp registers -rewrite/-o here too, and passes this
  // same category to CommonOptionsParser, so nothing the tool defines ends
  // up hidden from --help.
  static llvm::cl::OptionCategory Cat("p05tool options");
  return Cat;
}

namespace {

// --- MachineModel command-line overrides ------------------------------------
//
// One cl::opt per MachineModel field, named to match the field's meaning
// rather than its C++ identifier. Defined here (not main.cpp) for the same
// reason printSafetyReport lives in SafetyAnalysis.cpp: the driver stays
// wiring-only, and the options belong next to the model they configure.

cl::opt<double> FlagKernelLaunchUs(
    "kernel-launch-us",
    cl::desc("Fixed cost of launching a GPU kernel, in microseconds"),
    cl::init(10.0), cl::cat(optionCategory()));

cl::opt<double> FlagPcieBandwidthGBs(
    "pcie-bandwidth",
    cl::desc("Host<->device link bandwidth, in GB/s"),
    cl::init(12.0), cl::cat(optionCategory()));

cl::opt<double>
    FlagGpuThroughputGFs("gpu-throughput",
                         cl::desc("Device double-precision throughput, in GFLOP/s"),
                         cl::init(500.0), cl::cat(optionCategory()));

cl::opt<double> FlagGpuBandwidthGBs(
    "gpu-bandwidth", cl::desc("Device memory bandwidth, in GB/s"),
    cl::init(700.0), cl::cat(optionCategory()));

cl::opt<double> FlagGpuSaturationIters(
    "gpu-saturation-iterations",
    cl::desc("Parallel iterations a kernel needs to reach the device's "
             "throughput (0: not modelled; Phase 3.3)"),
    cl::init(0.0), cl::cat(optionCategory()));

// Phase 3.3: the ablation switch for the occupancy term. With it off, or
// no saturation_iterations in the machine model, pricing is as before.
enum class Occupancy { On, Off };
cl::opt<Occupancy> FlagGpuOccupancy(
    "gpu-occupancy",
    cl::desc("A GPU loop handing out fewer parallel iterations than the "
             "device needs runs at that fraction of its rate (Phase 3.3)"),
    cl::values(clEnumValN(Occupancy::On, "on",
                          "scale GPU compute by S / P below saturation (default)"),
               clEnumValN(Occupancy::Off, "off",
                          "every GPU loop fills the device (ablation baseline)")),
    cl::init(Occupancy::On), cl::cat(optionCategory()));

cl::opt<double>
    FlagCpuThroughputGFs("cpu-throughput",
                         cl::desc("Host double-precision throughput per core, in GFLOP/s"),
                         cl::init(4.0), cl::cat(optionCategory()));

cl::opt<unsigned> FlagCpuCores("cpu-cores", cl::desc("Host core count"),
                               cl::init(8), cl::cat(optionCategory()));

cl::opt<double>
    FlagDramBandwidthGBs("dram-bandwidth",
                         cl::desc("Aggregate host memory bandwidth, in GB/s"),
                         cl::init(20.0), cl::cat(optionCategory()));

cl::opt<double> FlagSingleCoreDramShare(
    "single-core-dram-share",
    cl::desc("Fraction of dram-bandwidth one core alone can reach"),
    cl::init(0.25), cl::cat(optionCategory()));

cl::opt<double>
    FlagThreadStartUs("thread-start-us",
                      cl::desc("Cost of starting an OpenMP thread team, in microseconds"),
                      cl::init(5.0), cl::cat(optionCategory()));

// Phase 2.3: measured machine parameters (eval/calibrate/).
cl::opt<std::string> FlagMachine(
    "machine",
    cl::desc("JSON file of measured machine parameters (eval/calibrate/); "
             "explicit machine flags override it"),
    cl::value_desc("file"), cl::cat(optionCategory()));

// Day 21: which decision procedure ProfitabilityAnalyzer runs. See the
// Policy enum's comment in Profitability.h for what Naive means. Defaults to
// Gated so every run without -policy is unchanged from before this flag
// existed.
cl::opt<Policy> FlagPolicy(
    "policy",
    cl::desc("Which loops get offloaded: the cost-model-gated policy (default) "
             "or the naive 'offload everything safe' strawman"),
    cl::values(clEnumValN(Policy::Gated, "gated",
                          "Cost-model argmin over seq/cpu/gpu (default)"),
               clEnumValN(Policy::Naive, "naive",
                          "Offload every SAFE loop unconditionally, guards "
                          "dropped, cost model computed but not consulted"),
               clEnumValN(Policy::AllCpu, "all-cpu",
                          "Testing: CPU parallel for on every SAFE loop, "
                          "unconditionally")),
    cl::init(Policy::Gated), cl::cat(optionCategory()));

// Phase 3.2: where a naive loop goes when the GPU is declined for it (no
// map() section, a run-time-only pointer check, a foreign callee, ...).
// Threads, unguarded: naive then never consults the cost model, so it is a
// fixed "parallelize everything" baseline. `gated` is the old behaviour:
// the cost model's threads-vs-sequential decision (byte-identical).
enum class NaiveHost { Threads, Gated };
cl::opt<NaiveHost> FlagNaiveHost(
    "naive-host",
    cl::desc("Under -policy naive, what a loop the GPU is declined for gets "
             "(Phase 3.2)"),
    cl::values(clEnumValN(NaiveHost::Threads, "threads",
                          "an unguarded CPU parallel for (default)"),
               clEnumValN(NaiveHost::Gated, "gated",
                          "the cost model's threads-or-sequential decision "
                          "(the old naive; ablation)")),
    cl::init(NaiveHost::Threads), cl::cat(optionCategory()));

// --- Unit helpers ------------------------------------------------------------
//
// A bandwidth/throughput given in G(something)/s converts to (something) per
// microsecond by dividing by 1000 (1 G.../s = 1e9 .../s = 1000 .../us). Every
// cost term below is built from these two conversions so the model has
// exactly one place that could get units wrong.

double usPerByte(double BandwidthGBs) {
  return BandwidthGBs > 0.0 ? 1.0 / (BandwidthGBs * 1000.0)
                            : std::numeric_limits<double>::infinity();
}

double usPerFlop(double ThroughputGFs) {
  return ThroughputGFs > 0.0 ? 1.0 / (ThroughputGFs * 1000.0)
                             : std::numeric_limits<double>::infinity();
}

/// Smallest power of two >= X, capped so a pathological crossover solution
/// cannot spin this loop for a long time.
int64_t nextPow2(double X) {
  if (X <= 1.0)
    return 1;
  int64_t V = 1;
  while (static_cast<double>(V) < X && V < (int64_t(1) << 52))
    V <<= 1;
  return V;
}

std::string fmtUs(double Us) {
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS << llvm::format("%.3f", Us) << " us";
  return OS.str();
}

std::string fmtNum(double X) {
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  // Guard the integer cast with isfinite() and a magnitude bound *before*
  // ever performing it: casting an out-of-range or non-finite double to
  // int64_t is undefined behaviour, not a saturating truncation, so the
  // check has to happen without touching the cast first. Reachable in
  // practice whenever a SAFE loop touches no array at all (Intensity then
  // divides by zero bytes) — e.g. a loop whose whole body is scalar
  // arithmetic into a body-local temporary.
  if (!std::isfinite(X))
    OS << (X > 0 ? "inf" : (X < 0 ? "-inf" : "nan"));
  else if (std::abs(X) < 1e15 && X == std::floor(X))
    OS << static_cast<int64_t>(X);
  else
    OS << llvm::format("%.3f", X);
  return OS.str();
}

// --- Half 1: interprocedural — static arithmetic op count of one function's
// own body. ------------------------------------------------------------

class OpCountVisitor : public RecursiveASTVisitor<OpCountVisitor> {
public:
  explicit OpCountVisitor(double &Count) : Count(Count) {}

  bool VisitBinaryOperator(BinaryOperator *BO) {
    switch (BO->getOpcode()) {
    case BO_Add:
    case BO_Sub:
    case BO_Mul:
    case BO_Div:
    case BO_Rem:
    case BO_AddAssign:
    case BO_SubAssign:
    case BO_MulAssign:
    case BO_DivAssign:
    case BO_RemAssign:
      Count += 1.0;
      break;
    default:
      break;
    }
    return true;
  }

  bool VisitUnaryOperator(UnaryOperator *UO) {
    if (UO->getOpcode() == UO_Minus || UO->isIncrementDecrementOp())
      Count += 1.0;
    return true;
  }

private:
  double &Count;
};

// --- Half 2: intraprocedural — which arrays the loop body touches, and in
// which direction. -------------------------------------------------------
//
// Only meaningful for loops the safety pass has already verified SAFE. Since
// Phase 1.3 that no longer implies every access is `base[i]` (the dependence
// tests accept `b[i + 1]`, `m[i][j]`, ...), so the regions recorded here are
// exact only when LoopSafety::GpuMappable holds; analyzeLoop declines GPU
// offload otherwise. For the cost model they remain a per-iteration byte
// estimate (which still ignores inner loops' trip counts — Phase 2).

class RegionVisitor : public RecursiveASTVisitor<RegionVisitor> {
public:
  RegionVisitor(ASTContext &Ctx, std::vector<ArrayRegion> &Regions)
      : Ctx(Ctx), Regions(Regions) {}

  // Pre-order: this fires before the visitor descends into BO's own
  // children, so a plain assignment's LHS subscript is recorded as a pure
  // write (and marked in PureWriteTargets) before VisitArraySubscriptExpr
  // sees the same node moments later.
  bool VisitBinaryOperator(BinaryOperator *BO) {
    if (!BO->isAssignmentOp())
      return true;
    const bool WholeElement =
        isa<ArraySubscriptExpr>(BO->getLHS()->IgnoreParenCasts());
    if (auto *ASE = elementOf(BO->getLHS())) {
      // A compound assignment (`a[i] += x`) reads the old value as well as
      // writing the new one; a plain `=` only writes — unless it writes only
      // a member (`a[i].x = v`), which leaves the rest of the element as it
      // was, so the element is read (copied in) too.
      const bool Reads = BO->isCompoundAssignmentOp() || !WholeElement;
      markAccess(ASE, /*Write=*/true, /*Read=*/Reads);
      if (!Reads)
        PureWriteTargets.insert(ASE);
    }
    return true;
  }

  // `a[i]++` / `--a[i]`: read and written.
  bool VisitUnaryOperator(UnaryOperator *UO) {
    if (UO->isIncrementDecrementOp())
      if (auto *ASE = elementOf(UO->getSubExpr()))
        markAccess(ASE, /*Write=*/true, /*Read=*/true);
    return true;
  }

  bool VisitArraySubscriptExpr(ArraySubscriptExpr *ASE) {
    if (PureWriteTargets.count(ASE))
      return true; // already recorded as write-only above
    markAccess(ASE, /*Write=*/false, /*Read=*/true);
    return true;
  }

  /// The array element an lvalue writes into: `a[i]`, or `a[i].f` (a member
  /// store writes part of the element, so the element must be copied both
  /// ways).
  static ArraySubscriptExpr *elementOf(Expr *E) {
    E = E->IgnoreParenCasts();
    while (auto *ME = dyn_cast<MemberExpr>(E)) {
      if (ME->isArrow())
        return nullptr;
      E = ME->getBase()->IgnoreParenCasts();
    }
    return dyn_cast<ArraySubscriptExpr>(E);
  }

private:
  void markAccess(ArraySubscriptExpr *ASE, bool Write, bool Read) {
    const auto *DRE =
        dyn_cast<DeclRefExpr>(ASE->getBase()->IgnoreParenImpCasts());
    // Phase 2.5: a field path (`s->r[i]`) is a base of its own.
    const ValueDecl *Base =
        DRE ? cast<ValueDecl>(DRE->getDecl()->getCanonicalDecl())
            : knownFieldPath(ASE->getBase()->IgnoreParenImpCasts());
    if (!Base)
      return;
    ArrayRegion &R = regionFor(Base);
    R.Read = R.Read || Read;
    R.Written = R.Written || Write;
  }

  ArrayRegion &regionFor(const ValueDecl *Base) {
    for (ArrayRegion &R : Regions)
      if (R.Base == Base)
        return R;
    Regions.push_back(ArrayRegion{});
    ArrayRegion &R = Regions.back();
    R.Base = Base;
    R.ElemBytes = elemBytesOf(Base);
    return R;
  }

  uint64_t elemBytesOf(const ValueDecl *Base) const {
    QualType T = Base->getType();
    if (T->isPointerType())
      return Ctx.getTypeSizeInChars(T->getPointeeType()).getQuantity();
    if (const clang::ArrayType *AT = Ctx.getAsArrayType(T))
      return Ctx.getTypeSizeInChars(AT->getElementType()).getQuantity();
    return Ctx.getTypeSizeInChars(T).getQuantity();
  }

  ASTContext &Ctx;
  std::vector<ArrayRegion> &Regions;
  llvm::DenseSet<const ArraySubscriptExpr *> PureWriteTargets;
};

} // namespace

namespace {

/// One machine-file field: where it goes, and the flag that overrides it.
struct Field {
  const char *Key;
  double MachineModel::*Dbl = nullptr;
  unsigned MachineModel::*Uns = nullptr;
  cl::Option *Flag = nullptr;
  bool Optional = false; ///< may be absent (keeps the default)
  /// Phase 3.2: may instead be a [[rows, ns], ...] table, stored here.
  std::vector<std::pair<double, double>> MachineModel::*Table = nullptr;
};

std::vector<Field> cpuFields() {
  return {{"throughput_gflops", &MachineModel::CpuThroughputGFs, nullptr,
           &FlagCpuThroughputGFs},
          {"cores", nullptr, &MachineModel::CpuCores, &FlagCpuCores},
          {"dram_bandwidth_gbs", &MachineModel::DramBandwidthGBs, nullptr,
           &FlagDramBandwidthGBs},
          {"single_core_dram_share", &MachineModel::SingleCoreDramShare,
           nullptr, &FlagSingleCoreDramShare},
          {"thread_start_us", &MachineModel::ThreadStartUs, nullptr,
           &FlagThreadStartUs},
          {"runtime_init_us", &MachineModel::CpuInitUs, nullptr, nullptr},
          {"strided_access_ns", &MachineModel::StridedAccessNs, nullptr,
           nullptr, true, &MachineModel::StridedRowsNs},
          {"strided_access_all_ns", &MachineModel::StridedAccessAllNs, nullptr,
           nullptr, true, &MachineModel::StridedRowsAllNs},
          {"strided_access_own_ns", &MachineModel::StridedAccessOwnNs, nullptr,
           nullptr, true, &MachineModel::StridedRowsOwnNs}};
}

std::vector<Field> gpuFields() {
  return {{"kernel_launch_us", &MachineModel::KernelLaunchUs, nullptr,
           &FlagKernelLaunchUs},
          {"pcie_bandwidth_gbs", &MachineModel::PcieBandwidthGBs, nullptr,
           &FlagPcieBandwidthGBs},
          {"throughput_gflops", &MachineModel::GpuThroughputGFs, nullptr,
           &FlagGpuThroughputGFs},
          {"bandwidth_gbs", &MachineModel::GpuBandwidthGBs, nullptr,
           &FlagGpuBandwidthGBs},
          {"init_us", &MachineModel::GpuInitUs, nullptr, nullptr},
          {"saturation_iterations", &MachineModel::GpuSaturationIters, nullptr,
           &FlagGpuSaturationIters, true}};
}

llvm::Error machineError(const llvm::Twine &Msg) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "-machine=" + FlagMachine + ": " + Msg);
}

/// Every field of one section, each a non-negative number (cores a
/// positive integer); no other keys.
llvm::Error readSection(const json::Object &O, const char *Name,
                        const std::vector<Field> &Fields, MachineModel &M) {
  for (const auto &KV : O)
    if (llvm::none_of(Fields, [&](const Field &F) { return KV.first == F.Key; }))
      return machineError("unknown key \"" + KV.first.str() + "\" in \"" +
                          Name + "\"");
  // The optional keys come together or not at all.
  // (strided_access_own_ns is extra: only beside the other two as tables.)
  const llvm::StringRef OwnKey = "strided_access_own_ns";
  unsigned Opt = 0, Given = 0;
  for (const Field &F : Fields)
    if (F.Optional && F.Key != OwnKey) {
      ++Opt;
      Given += O.get(F.Key) != nullptr;
    }
  if (Given != 0 && Given != Opt)
    return machineError("\"" + std::string(Name) +
                        "\" needs both strided_ keys, or neither");
  // Phase 3.2: the optional keys are both numbers or both tables.
  unsigned Tables = 0;
  for (const Field &F : Fields)
    Tables += F.Table && F.Key != OwnKey && O.getArray(F.Key);
  if (Tables != 0 && Tables != Given)
    return machineError("\"" + std::string(Name) +
                        "\" strided_ keys must both be numbers or both "
                        "[[rows, ns], ...] tables");
  if (O.get(OwnKey) && (Tables == 0 || !O.getArray(OwnKey)))
    return machineError("\"" + std::string(Name) +
                        ".strided_access_own_ns\" must be a [[rows, ns], ...] "
                        "table, beside the other strided_ keys as tables");
  for (const Field &F : Fields) {
    if (const json::Array *T = F.Table ? O.getArray(F.Key) : nullptr) {
      const std::string What =
          "\"" + std::string(Name) + "." + F.Key +
          "\" must be [[rows, ns], ...]: rows positive integers, increasing; "
          "ns positive";
      std::vector<std::pair<double, double>> Rows;
      for (const json::Value &E : *T) {
        const json::Array *P = E.getAsArray();
        std::optional<double> R = P && P->size() == 2 ? (*P)[0].getAsNumber()
                                                      : std::nullopt;
        std::optional<double> N = P && P->size() == 2 ? (*P)[1].getAsNumber()
                                                      : std::nullopt;
        if (!R || !N || !std::isfinite(*R) || !std::isfinite(*N) || *R < 1.0 ||
            *R != std::floor(*R) || *N <= 0.0 ||
            (!Rows.empty() && *R <= Rows.back().first))
          return machineError(What);
        Rows.emplace_back(*R, *N);
      }
      if (Rows.empty())
        return machineError(What);
      M.*F.Dbl = Rows.back().second;
      M.*F.Table = std::move(Rows);
      continue;
    }
    std::optional<double> V = O.getNumber(F.Key);
    if (!V && F.Optional && !O.get(F.Key))
      continue;
    if (!V)
      return machineError("\"" + std::string(Name) + "\" needs a number \"" +
                          F.Key + "\"");
    if (!std::isfinite(*V) || *V < 0.0)
      return machineError("\"" + std::string(Name) + "." + F.Key +
                          "\" must be a non-negative number");
    // A rate of 0 would price everything on that side as infinitely slow.
    const llvm::StringRef Key(F.Key);
    if ((Key.ends_with("_gflops") || Key.ends_with("_gbs")) && *V <= 0.0)
      return machineError("\"" + std::string(Name) + "." + F.Key +
                          "\" must be positive");
    if (Key == "single_core_dram_share" && (*V <= 0.0 || *V > 1.0))
      return machineError("\"" + std::string(Name) + "." + F.Key +
                          "\" must be in (0, 1]");
    if (F.Uns) {
      if (*V < 1.0 || *V != std::floor(*V) || *V > 65536.0)
        return machineError("\"" + std::string(Name) + "." + F.Key +
                            "\" must be a positive integer");
      M.*F.Uns = static_cast<unsigned>(*V);
    } else {
      M.*F.Dbl = *V;
    }
  }
  return llvm::Error::success();
}

} // namespace

double MachineModel::stridedNs(bool All, double Rows, bool Own) const {
  const auto &T = All && Own && !StridedRowsOwnNs.empty() ? StridedRowsOwnNs
                  : All ? StridedRowsAllNs
                        : StridedRowsNs;
  if (T.empty())
    return All ? StridedAccessAllNs : StridedAccessNs;
  if (Rows < 0.0 || Rows >= T.back().first)
    return T.back().second;
  if (Rows <= T.front().first)
    return T.front().second;
  size_t I = 1;
  while (T[I].first < Rows)
    ++I;
  const auto &[R0, N0] = T[I - 1];
  const auto &[R1, N1] = T[I];
  return N0 + (N1 - N0) * (Rows - R0) / (R1 - R0);
}

llvm::Expected<MachineModel> machineModelFromFlags() {
  MachineModel M;
  if (!FlagMachine.empty()) {
    auto Buf = llvm::MemoryBuffer::getFile(FlagMachine);
    if (!Buf)
      return machineError(Buf.getError().message());
    llvm::Expected<json::Value> J = json::parse((*Buf)->getBuffer());
    if (!J)
      return machineError(llvm::toString(J.takeError()));
    const json::Object *O = J->getAsObject();
    if (!O)
      return machineError("not a JSON object");
    // Metadata the calibration writes for people; not read.
    static const char *const Meta[] = {"name",     "measured", "host",
                                       "device",   "compiler", "notes",
                                       "raw"};
    for (const auto &KV : *O)
      if (KV.first != "cpu" && KV.first != "gpu" &&
          llvm::none_of(Meta, [&](const char *K) { return KV.first == K; }))
        return machineError("unknown key \"" + KV.first.str() + "\"");
    const json::Object *Cpu = O->getObject("cpu");
    if (!Cpu)
      return machineError("needs a \"cpu\" section");
    if (llvm::Error E = readSection(*Cpu, "cpu", cpuFields(), M))
      return std::move(E);
    if (const json::Value *G = O->get("gpu")) {
      const json::Object *Gpu = G->getAsObject();
      if (!Gpu)
        return machineError("\"gpu\" must be an object");
      if (llvm::Error E = readSection(*Gpu, "gpu", gpuFields(), M))
        return std::move(E);
    } else {
      M.HasGpu = false;
    }
    if (std::optional<llvm::StringRef> N = O->getString("name"))
      M.Name = N->str();
    M.Source = FlagMachine;
  }
  // A flag given on the command line beats the file.
  for (const std::vector<Field> &Fs : {cpuFields(), gpuFields()})
    for (const Field &F : Fs) {
      if (!F.Flag || !F.Flag->getNumOccurrences())
        continue;
      if (F.Uns)
        M.*F.Uns = static_cast<cl::opt<unsigned> *>(F.Flag)->getValue();
      else
        M.*F.Dbl = static_cast<cl::opt<double> *>(F.Flag)->getValue();
    }
  // Phase 3.3: S is a count of iterations: 0 (not modelled) or in
  // [1, 2^40], from the file or the flag (a guard prints it).
  if (M.GpuSaturationIters != 0.0 &&
      !(M.GpuSaturationIters >= 1.0 && M.GpuSaturationIters <= 0x1p40))
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "gpu saturation_iterations / -gpu-saturation-iterations must be 0 "
        "(not modelled) or between 1 and 2^40");
  return M;
}

Policy policyFromFlags() { return FlagPolicy; }

/// Phase 2.5: a known library function (sqrt, ...) is priced as one
/// operation; compiler hints (__builtin_expect) and assert's failure path,
/// which never runs, as none.
static double knownFunctionOps(const FunctionDecl *FD) {
  const unsigned ID = isKnownFunction(FD) ? FD->getBuiltinID() : 0;
  const Builtin::Context &BI = FD->getASTContext().BuiltinInfo;
  return ID && (BI.isLibFunction(ID) || BI.isPredefinedLibFunction(ID)) ? 1.0
                                                                          : 0.0;
}

double ProfitabilityAnalyzer::getOpCount(const FunctionDecl *FD) {
  FD = FD->getCanonicalDecl();
  if (auto It = OpCache.find(FD); It != OpCache.end())
    return It->second;

  double Count = knownFunctionOps(FD);
  if (const FunctionDecl *Def = FD->getDefinition()) {
    OpCountVisitor Visitor(Count);
    Visitor.TraverseStmt(Def->getBody());
  }
  return OpCache.try_emplace(FD, Count).first->second;
}

double ProfitabilityAnalyzer::breakEvenIntensity() const {
  // Asymptotic (compute-bound-on-both-sides) crossover: the flop/byte ratio
  // at which GPU compute time equals aggregate-CPU compute time for the same
  // per-element flop count, purely as a function of the machine model — no
  // loop enters this calculation. If aggregate CPU compute is already at
  // least as fast as the GPU, offload can never pay on compute alone, no
  // matter how arithmetic-heavy the kernel is.
  double CpuAggGFs = Machine.CpuThroughputGFs * Machine.CpuCores;
  double Denom = (1.0 / CpuAggGFs) - (1.0 / Machine.GpuThroughputGFs);
  if (Denom <= 0.0)
    return std::numeric_limits<double>::infinity();
  return (1.0 / Machine.PcieBandwidthGBs) / Denom;
}

void ProfitabilityAnalyzer::setLoops(const std::vector<LoopInfo> &All) {
  AllLoops = &All;
  for (const LoopInfo &L : All)
    LoopOf[L.Loop] = &L;
}

namespace {

/// Phase 4 (-callee-trips): what an op counter needs to count a call
/// through its callee's body: the plan's CallTrips, the call in the
/// analyzed loop the traversal is under (null at the loop itself), and the
/// functions being traversed (recursion is UNKNOWN before pricing; guarded
/// anyway).
struct CallScope {
  const RegionPlan *Plan = nullptr;
  const CallExpr *Top = nullptr;
  llvm::DenseSet<const FunctionDecl *> *Active = nullptr;
  /// Constant lengths only (a hoisted region can't name CallWorkNames).
  bool ConstOnly = false;

  /// The loop's trips at this call, if the plan has them.
  const TripFactor *trip(const ForStmt *FS) const {
    if (!Plan || !Top)
      return nullptr;
    auto It = Plan->CallTrips.find({Top, FS});
    if (It == Plan->CallTrips.end() ||
        (ConstOnly && !It->second.Text.empty()))
      return nullptr;
    return &It->second;
  }
  /// The body to count CE through (its callee's), or null: count the
  /// callee flat, as functionOps does.
  const Stmt *enter(const CallExpr *CE, const FunctionDecl *F,
                    CallScope &Inner) const {
    const CallExpr *T = Top ? Top : CE;
    if (!Plan || !Active || !Plan->CallTripCalls.contains(T) ||
        isKnownFunction(F->getCanonicalDecl()))
      return nullptr;
    const FunctionDecl *Def = F->getDefinition();
    if (!Def || !Def->getBody() || !Active->insert(Def->getCanonicalDecl()).second)
      return nullptr;
    Inner = *this;
    Inner.Top = T;
    return Def->getBody();
  }
  void leave(const FunctionDecl *F) const {
    Active->erase(F->getDefinition()->getCanonicalDecl());
  }
};

/// Phase 2.1 op counter: OpCountVisitor's operations, a constant-trip loop's
/// body (with its condition and increment) times its trip count, and each
/// call's callee counted where it is called.
class ScaledOpCounter : public RecursiveASTVisitor<ScaledOpCounter> {
public:
  using FnOps = std::function<double(const FunctionDecl *)>;
  ScaledOpCounter(
      const llvm::DenseMap<const ForStmt *, const LoopInfo *> &LoopOf,
      FnOps Ops, double &Own, double &Calls, CallScope Scope = {})
      : LoopOf(LoopOf), Ops(std::move(Ops)), Own(Own), Calls(Calls),
        Scope(Scope) {}

  bool TraverseForStmt(ForStmt *FS) {
    auto It = LoopOf.find(FS);
    double Trip = 0.0;
    if (It != LoopOf.end() && It->second->TripCount &&
        *It->second->TripCount > 0)
      Trip = static_cast<double>(*It->second->TripCount);
    else if (const TripFactor *T = Scope.trip(FS); T && T->Text.empty())
      Trip = T->Scale; // a constant length at this call (may be 0)
    else
      return RecursiveASTVisitor::TraverseForStmt(FS);
    TraverseStmt(FS->getInit());
    double O = 0.0, C = 0.0;
    ScaledOpCounter Inner(LoopOf, Ops, O, C, Scope);
    Inner.TraverseStmt(FS->getCond());
    Inner.TraverseStmt(FS->getInc());
    Inner.TraverseStmt(FS->getBody());
    Own += O * Trip;
    Calls += C * Trip;
    return true;
  }
  bool VisitBinaryOperator(BinaryOperator *BO) {
    double N = 0.0;
    OpCountVisitor(N).VisitBinaryOperator(BO);
    Own += N;
    return true;
  }
  bool VisitUnaryOperator(UnaryOperator *UO) {
    double N = 0.0;
    OpCountVisitor(N).VisitUnaryOperator(UO);
    Own += N;
    return true;
  }
  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *F = CE->getDirectCallee();
    if (!F)
      return true;
    CallScope In;
    if (const Stmt *Body = Scope.enter(CE, F, In)) {
      double O = 0.0, C = 0.0;
      ScaledOpCounter Inner(LoopOf, Ops, O, C, In);
      Inner.TraverseStmt(const_cast<Stmt *>(Body));
      Scope.leave(F);
      Calls += O + C;
      return true;
    }
    Calls += Ops(F);
    return true;
  }

private:
  const llvm::DenseMap<const ForStmt *, const LoopInfo *> &LoopOf;
  FnOps Ops;
  double &Own, &Calls;
  CallScope Scope;
};

/// Phase 3: operations per iteration as a polynomial in inner loops' trip
/// counts: {factor texts (sorted)} -> coefficient. The empty key is the
/// constant part.
using WorkPoly = std::map<std::vector<std::string>, double>;

class WorkCounter : public RecursiveASTVisitor<WorkCounter> {
public:
  WorkCounter(const llvm::DenseMap<const ForStmt *, const LoopInfo *> &LoopOf,
              const llvm::DenseMap<const ForStmt *, TripFactor> &Trips,
              std::function<double(const FunctionDecl *)> Ops, WorkPoly &Out,
              std::vector<std::string> Key = {}, double Mult = 1.0,
              const llvm::DenseSet<const Expr *> *Only = nullptr,
              CallScope Scope = {})
      : LoopOf(LoopOf), Trips(Trips), Ops(std::move(Ops)), Out(Out),
        Key(std::move(Key)), Mult(Mult), Only(Only), Scope(Scope) {}

  bool TraverseForStmt(ForStmt *FS) {
    std::vector<std::string> K = Key;
    double M = Mult;
    auto It = LoopOf.find(FS);
    if (It != LoopOf.end() && It->second->TripCount &&
        *It->second->TripCount > 0) {
      M *= static_cast<double>(*It->second->TripCount);
    } else if (auto T = Trips.find(FS); T != Trips.end()) {
      M *= T->second.Scale;
      if (!T->second.Text.empty()) {
        K.push_back(T->second.Text);
        llvm::sort(K);
      }
    } else if (const TripFactor *CT = Scope.trip(FS)) {
      M *= CT->Scale;
      if (!CT->Text.empty()) {
        K.push_back(CT->Text);
        llvm::sort(K);
      }
    } else {
      return RecursiveASTVisitor::TraverseForStmt(FS); // counted once
    }
    TraverseStmt(FS->getInit());
    WorkCounter Inner(LoopOf, Trips, Ops, Out, K, M, Only, Scope);
    Inner.TraverseStmt(FS->getCond());
    Inner.TraverseStmt(FS->getInc());
    Inner.TraverseStmt(FS->getBody());
    return true;
  }
  bool VisitExpr(Expr *E) {
    if (Only && Only->contains(E))
      add(1.0);
    return true;
  }
  bool VisitBinaryOperator(BinaryOperator *BO) {
    if (Only)
      return true;
    double N = 0.0;
    OpCountVisitor(N).VisitBinaryOperator(BO);
    add(N);
    return true;
  }
  bool VisitUnaryOperator(UnaryOperator *UO) {
    if (Only)
      return true;
    double N = 0.0;
    OpCountVisitor(N).VisitUnaryOperator(UO);
    add(N);
    return true;
  }
  bool VisitCallExpr(CallExpr *CE) {
    if (Only)
      return true;
    const FunctionDecl *F = CE->getDirectCallee();
    if (!F)
      return true;
    CallScope In;
    if (const Stmt *Body = Scope.enter(CE, F, In)) {
      WorkCounter Inner(LoopOf, Trips, Ops, Out, Key, Mult, nullptr, In);
      Inner.TraverseStmt(const_cast<Stmt *>(Body));
      Scope.leave(F);
      return true;
    }
    add(Ops(F));
    return true;
  }

private:
  void add(double N) {
    if (N != 0.0)
      Out[Key] += N * Mult;
  }
  const llvm::DenseMap<const ForStmt *, const LoopInfo *> &LoopOf;
  const llvm::DenseMap<const ForStmt *, TripFactor> &Trips;
  std::function<double(const FunctionDecl *)> Ops;
  WorkPoly &Out;
  std::vector<std::string> Key;
  double Mult;
  const llvm::DenseSet<const Expr *> *Only;
  CallScope Scope;
};

std::string coefText(double C) {
  if (C == std::floor(C) && std::abs(C) < 1e15)
    return std::to_string(static_cast<int64_t>(C));
  std::string S;
  llvm::raw_string_ostream(S) << llvm::format("%.3g", C);
  return S;
}

/// X rounded up to what coefText prints: an integer from 100 on, else 3
/// significant digits (a coefficient counted against the GPU must not
/// shrink in print).
double ceilCoef(double X) {
  if (!(X > 0.0) || !std::isfinite(X) || X >= 100.0)
    return std::ceil(X);
  const double Unit = std::pow(10.0, std::floor(std::log10(X)) - 2.0);
  double C = std::ceil(X / Unit - 1e-9) * Unit;
  // %.3g of C must not print below X (binary rounding of C).
  while (std::strtod(coefText(C).c_str(), nullptr) < X)
    C += Unit;
  return C;
}

/// "(7 + 3 * (double)(nj) * (double)(nk))".
std::string polyText(const WorkPoly &W) {
  std::string S;
  for (const auto &[K, C] : W) {
    std::string T = coefText(C);
    for (const std::string &F : K)
      T += " * " + F;
    S += (S.empty() ? "" : " + ") + T;
  }
  return "(" + (S.empty() ? std::string("0") : S) + ")";
}

} // namespace

namespace {
enum class FixedSec { On, Off };
}
static llvm::cl::opt<FixedSec> FlagFixedSectionsOpt(
    "fixed-sections",
    llvm::cl::desc("A constant-size section of a loop of unknown trip count "
                   "costs once per run, not per iteration (Phase 3)"),
    llvm::cl::values(
        clEnumValN(FixedSec::On, "on", "once per run (default)"),
        clEnumValN(FixedSec::Off, "off", "per iteration (ablation baseline)")),
    llvm::cl::init(FixedSec::On));
static bool FlagFixedSections() { return FlagFixedSectionsOpt == FixedSec::On; }

void ProfitabilityAnalyzer::countOps(const Stmt *S, double &Own,
                                     double &Calls, const RegionPlan *Plan) {
  llvm::DenseSet<const FunctionDecl *> Active;
  CallScope Scope;
  if (Plan && !Plan->CallTripCalls.empty())
    Scope = CallScope{Plan, nullptr, &Active};
  ScaledOpCounter C(
      LoopOf, [this](const FunctionDecl *F) { return functionOps(F); }, Own,
      Calls, Scope);
  C.TraverseStmt(const_cast<Stmt *>(S));
}

double ProfitabilityAnalyzer::functionOps(const FunctionDecl *FD) {
  FD = FD->getCanonicalDecl();
  if (isKnownFunction(FD))
    return knownFunctionOps(FD);
  if (auto It = FnOps.find(FD); It != FnOps.end())
    return It->second;
  const FunctionDecl *Def = FD->getDefinition();
  // Recursion makes a loop UNKNOWN before it is priced; count it once.
  if (!Def || !Def->getBody() || !Counting.insert(FD).second)
    return 0.0;
  double Own = 0.0, Calls = 0.0;
  countOps(Def->getBody(), Own, Calls);
  Counting.erase(FD);
  return FnOps.try_emplace(FD, Own + Calls).first->second;
}

/// Phase 2.5: what the guard's inspectors cost per iteration: one core
/// reading the bound array before the parallel run.
double ProfitabilityAnalyzer::inspectUsPerIter(const LoopSafety &Safety) const {
  return Safety.InspectBytesPerIter *
         usPerByte(Machine.DramBandwidthGBs * Machine.SingleCoreDramShare);
}

std::optional<ProfitabilityAnalyzer::ParFactor>
ProfitabilityAnalyzer::parallelFactor(const LoopInfo &LI,
                                      const LoopSafety &Safety,
                                      const RegionPlan *Plan) const {
  // The GPU pragma collapses only with a plan (analyzeLoop's V.Collapse2).
  if (!Plan || !Safety.Collapse2)
    return ParFactor{};
  if (!AllLoops || LI.Children.size() != 1)
    return std::nullopt;
  const LoopInfo &Child = (*AllLoops)[LI.Children.front()];
  if (Child.TripCount)
    return *Child.TripCount > 0
               ? std::optional<ParFactor>(
                     ParFactor{static_cast<double>(*Child.TripCount), ""})
               : std::nullopt;
  // A run-time trip count, only where a guard may name it (as the work's
  // inner trips: NoInnerTrips means the hoisted region can't).
  if (NoInnerTrips)
    return std::nullopt;
  // (Text empty: a constant length, `j = i .. i + 3`, all in Scale.)
  auto It = Plan->InnerTrips.find(Child.Loop);
  if (It == Plan->InnerTrips.end() || !(It->second.Scale > 0.0) ||
      (It->second.Text.empty() && It->second.Scale < 1.0))
    return std::nullopt;
  return ParFactor{It->second.Scale, It->second.Text};
}

ProfitabilityVerdict
ProfitabilityAnalyzer::priceLoop(const LoopInfo &LI, const LoopSafety &Safety,
                                 const RegionPlan *Plan) {
  ProfitabilityVerdict V;

  // Profitability never overrides safety: an UNSAFE or UNKNOWN loop is not
  // "priced and found unprofitable", it was never priced at all, and the
  // report must say so rather than imply a judgement that wasn't made.
  if (Safety.Verdict != SafetyVerdict::Safe) {
    V.Target = OffloadTarget::Sequential;
    V.Evaluated = false;
    V.Reasons.push_back("not evaluated: safety verdict is " +
                        toString(Safety.Verdict).str() +
                        "; profitability requires SAFE");
    return V;
  }
  V.Evaluated = true;
  V.Stride = LI.Step ? std::abs(*LI.Step) : 1;
  V.TripCount = LI.TripCount;

  // --- Ops: body + every direct and transitive callee -----------------------
  if (Plan) {
    countOps(LI.Loop->getBody(), V.OpsInBody, V.OpsInCallees, Plan);
  } else {
  double BodyOps = 0.0;
  OpCountVisitor BodyVisitor(BodyOps);
  BodyVisitor.TraverseStmt(const_cast<Stmt *>(LI.Loop->getBody()));
  V.OpsInBody = BodyOps;

  for (const FunctionDecl *Callee : LI.Callees) {
    if (!Callee->hasBody())
      continue; // would have been caught as UNKNOWN by the safety gate above
    V.OpsInCallees += getOpCount(Callee);
    CallChainSummary Summary = Resolver.getReachable(Callee);
    for (const ResolvedCallee &RC : Summary.Reachable)
      if (RC.HasVisibleBody)
        V.OpsInCallees += getOpCount(RC.Callee);
  }
  }
  double OpsPerIter = V.OpsInBody + V.OpsInCallees;

  // --- Data: which arrays, how big, which direction --------------------------
  // Phase 2.5: a plan that stopped at a field path has no regions to count.
  const bool FromPlan = Plan && !Plan->HasPath;
  if (FromPlan) {
    V.Regions = Plan->Regions;
    V.RangeMaps = true;
  } else {
    RegionVisitor RV(Ctx, V.Regions);
    RV.TraverseStmt(const_cast<Stmt *>(LI.Loop->getBody()));
  }

  // Mapped-region extent, per element type in map(kind: base[0:extent]) —
  // always the loop's own bound text, never the trip count: the map always
  // starts at index 0 regardless of the loop's start value (a documented
  // limitation, not an oversight — see the header comment).
  //
  // The bound text alone is the element count only for `<`; `for (i = 0; i
  // <= N; i++)` touches N+1 elements, so a bare `N` would under-map by one
  // and leave the last iteration's access outside the mapped region on a
  // real device. Bumped by one for LE, on both the constant- and
  // parameter-bound paths, so codegen's map() clause always matches this
  // loop's actual index range.
  bool Inclusive = LI.CmpOp == BO_LE;
  std::string Extent = (LI.Kind == LoopKind::ConstantBound && LI.ConstBound)
                            ? std::to_string(*LI.ConstBound + (Inclusive ? 1 : 0))
                            : (Inclusive ? "(" + LI.BoundText + ") + 1"
                                        : LI.BoundText);
  if (!FromPlan)
    for (ArrayRegion &R : V.Regions)
      R.ExtentText = Extent;

  // Bytes per iteration: one unit per region and direction, or (Phase 2.1)
  // the section's units spread over a known trip count.
  double BytesPerIter = 0.0;
  // Phase 3 (-fixed-sections): constant-size sections of a loop of unknown
  // trip count, moved once per run (atax's `A[i:1][0:N]` row in a `j` loop).
  // An iteration still reads and writes one element of it (the scalar
  // type's size, not the section's unit: a row); only the transfer is per run.
  double FixedBytes = 0.0, FixedTouch = 0.0;
  for (const ArrayRegion &R : V.Regions) {
    if (FlagFixedSections() && FromPlan && R.ConstUnits && !LI.TripCount) {
      const double Dirs = (R.Read ? 1.0 : 0.0) + (R.Written ? 1.0 : 0.0);
      FixedBytes += Dirs * R.ElemBytes * static_cast<double>(*R.ConstUnits);
      QualType T = R.Base->getType();
      while (true) {
        if (const clang::ArrayType *AT = Ctx.getAsArrayType(T))
          T = AT->getElementType();
        else if (T->isPointerType())
          T = T->getPointeeType();
        else
          break;
      }
      double Scalar = static_cast<double>(R.ElemBytes);
      if (!T->isIncompleteType() && !T->isFunctionType() && !T->isVoidType())
        Scalar = std::min<double>(
            Scalar, static_cast<double>(Ctx.getTypeSizeInChars(T).getQuantity()));
      FixedTouch += Dirs * Scalar;
      continue;
    }
    double Units = 1.0;
    if (FromPlan && R.ConstUnits && LI.TripCount && *LI.TripCount > 0)
      // Not floored at one unit: an inner loop touches one element of its
      // row (one unit) per run, not per iteration.
      Units = static_cast<double>(*R.ConstUnits) /
              static_cast<double>(*LI.TripCount);
    BytesPerIter += ((R.Read ? R.ElemBytes : 0) + (R.Written ? R.ElemBytes : 0)) *
                    Units;
  }

  // What the GPU transfers per iteration; BytesPerIter is what it touches.
  const double TransferPerIter = BytesPerIter;
  BytesPerIter += FixedTouch;

  V.Costs.BreakEvenIntensity = breakEvenIntensity();
  V.Costs.Intensity = BytesPerIter > 0.0 ? OpsPerIter / BytesPerIter
                      : OpsPerIter > 0.0 ? std::numeric_limits<double>::infinity()
                                         : 0.0;

  V.Reasons.push_back("ops/iteration: " + fmtNum(OpsPerIter) + " (body " +
                       fmtNum(V.OpsInBody) + ", callees " +
                       fmtNum(V.OpsInCallees) + ")");
  {
    std::string RegionsText;
    for (size_t I = 0; I < V.Regions.size(); ++I) {
      if (I)
        RegionsText += ", ";
      const ArrayRegion &R = V.Regions[I];
      RegionsText += R.Base->getNameAsString() + " (map(" +
                     R.mapKind().str() + ": " + R.listItem() + "), " +
                     std::to_string(R.ElemBytes) + " B/elem)";
    }
    V.Reasons.push_back("data/iteration: " + fmtNum(BytesPerIter) +
                         " B across " + std::to_string(V.Regions.size()) +
                         " region(s)" +
                         (RegionsText.empty() ? "" : ": " + RegionsText));
    if (FixedBytes > 0.0)
      V.Reasons.push_back("data/run: " + fmtNum(FixedBytes) +
                          " B in constant-size sections, once per run");
  }

  // Phase 3 (-symbolic-trips): the work an iteration does, inner loops of
  // unknown trip count counted by their ranges.
  WorkPoly Work;
  bool SymWork = false;
  if (Plan && (!Plan->InnerTrips.empty() || !Plan->CallTripCalls.empty()) &&
      !NoInnerTrips) {
    llvm::DenseSet<const FunctionDecl *> Active;
    WorkCounter WC(LoopOf, Plan->InnerTrips,
                   [this](const FunctionDecl *F) { return functionOps(F); },
                   Work, {}, 1.0, nullptr,
                   CallScope{Plan, nullptr, &Active, NoCallTripTexts});
    WC.TraverseStmt(const_cast<Stmt *>(LI.Loop->getBody()));
    SymWork = llvm::any_of(Work, [](const auto &T) { return !T.first.empty(); });
    if (SymWork)
      V.Reasons.push_back("work/iteration: " + polyText(Work) +
                          " ops (inner loops by their ranges)");
  }

  // Phase 3.2 (-strided): accesses moving a cache line or more per
  // innermost iteration, counted like the ops (StridedIter per iteration;
  // with symbolic work, Rho per op from the leading term). Each costs at
  // least the machine's column-walk time: the targets' times become
  // max(ops, bytes, accesses * that).
  // With column-length tables (StridedRowsNs), each access costs the
  // table's value at its rows (RegionPlan::StridedRows); StrSeq/StrAll are
  // then the average over the accesses, weighted by how often each runs
  // (in the leading terms, with symbolic work).
  double StrSeq = Machine.StridedAccessNs * 1e-3; // us
  double StrAll = Machine.StridedAccessAllNs * 1e-3; // us
  double StridedIter = 0.0, Rho = 0.0;
  if (Plan && !Plan->Strided.empty() && StrSeq > 0.0 && StrAll > 0.0) {
    static const llvm::DenseMap<const ForStmt *, TripFactor> NoTrips;
    WorkPoly SW;
    WorkCounter SC(LoopOf, SymWork ? Plan->InnerTrips : NoTrips,
                   [](const FunctionDecl *) { return 0.0; }, SW, {}, 1.0,
                   &Plan->Strided);
    SC.TraverseStmt(const_cast<Stmt *>(LI.Loop->getBody()));
    // The work's leading terms (most factors): what dominates at the
    // sizes a guard decides. Strided accesses only in lower terms (once
    // per outer iteration, around an inner loop) are amortized: Rho 0.
    size_t Lead = 0;
    for (const auto &[K, C] : Work)
      Lead = std::max(Lead, K.size());
    auto IsLead = [&](const std::vector<std::string> &K) {
      if (!SymWork)
        return true;
      auto It = Work.find(K);
      return K.size() == Lead && It != Work.end() && It->second > 0.0;
    };
    if (!SymWork) {
      for (const auto &[K, C] : SW)
        StridedIter += C;
    } else {
      for (const auto &[K, C] : Work)
        if (K.size() == Lead && C > 0.0)
          if (auto It = SW.find(K); It != SW.end())
            Rho = std::max(Rho, It->second / C);
    }
    std::string RowsText;
    double SeqNs = Machine.StridedAccessNs, AllNs = Machine.StridedAccessAllNs;
    const bool Tables = !Machine.StridedRowsNs.empty();
    if (Tables && (StridedIter > 0.0 || Rho > 0.0)) {
      // One count per column length, in order (-1, unknown, first).
      // Keyed by (rows, own columns); own only matters with an own table.
      const bool OwnTable = !Machine.StridedRowsOwnNs.empty();
      std::map<std::pair<double, bool>, llvm::DenseSet<const Expr *>> ByRows;
      for (const Expr *E : Plan->Strided) {
        auto It = Plan->StridedRows.find(E);
        ByRows[{It == Plan->StridedRows.end() ? -1.0 : It->second,
                OwnTable && Plan->StridedOwn.contains(E)}]
            .insert(E);
      }
      // Per term of the work: the walks' ns, so that with symbolic work
      // the average matches Rho (the most walks per op over the leading
      // terms): max over K of sum_g SW_g[K] * ns_g / Work[K], over Rho.
      std::map<std::vector<std::string>, double> KSeq, KAll;
      double W = 0.0, WSeq = 0.0, WAll = 0.0;
      for (const auto &[Key, Set] : ByRows) {
        const auto &[R, IsOwn] = Key;
        WorkPoly G;
        WorkCounter GC(LoopOf, SymWork ? Plan->InnerTrips : NoTrips,
                       [](const FunctionDecl *) { return 0.0; }, G, {}, 1.0,
                       &Set);
        GC.TraverseStmt(const_cast<Stmt *>(LI.Loop->getBody()));
        double N = 0.0;
        const double CSeq = Machine.stridedNs(false, R),
                     CAll = Machine.stridedNs(true, R, IsOwn);
        for (const auto &[K, C] : G)
          if (IsLead(K)) {
            N += C;
            KSeq[K] += C * CSeq;
            KAll[K] += C * CAll;
          }
        if (N <= 0.0)
          continue;
        W += N;
        WSeq += N * CSeq;
        WAll += N * CAll;
        RowsText += std::string(RowsText.empty() ? "" : ", ") +
                    (R < 0.0 ? std::string("unknown") : fmtNum(R)) +
                    (IsOwn ? " (own columns)" : "");
      }
      if (W > 0.0 && SymWork && Rho > 0.0) {
        double MSeq = 0.0, MAll = 0.0;
        for (const auto &[K, C] : Work)
          if (K.size() == Lead && C > 0.0) {
            if (auto It = KSeq.find(K); It != KSeq.end())
              MSeq = std::max(MSeq, It->second / C);
            if (auto It = KAll.find(K); It != KAll.end())
              MAll = std::max(MAll, It->second / C);
          }
        WSeq = MSeq / Rho;
        WAll = MAll / Rho;
        W = 1.0;
      }
      if (W > 0.0) {
        SeqNs = WSeq / W;
        AllNs = WAll / W;
        StrSeq = SeqNs * 1e-3;
        StrAll = AllNs * 1e-3;
      }
    }
    if (StridedIter > 0.0 || Rho > 0.0)
      V.Reasons.push_back(
          "strided: accesses moving >= 4 KiB per innermost iteration, " +
          (SymWork ? polyText(SW) + "/iteration, " + fmtNum(Rho) +
                         " per op in the work's leading term"
                   : fmtNum(StridedIter) + "/iteration") +
          (RowsText.empty() ? std::string()
                            : "; columns of " + RowsText + " rows") +
          "; each costs at least " + fmtNum(SeqNs) +
          " ns on one thread, " + fmtNum(AllNs) +
          " ns all threads together");
  }
  V.Reasons.push_back(
      "intensity: " + fmtNum(V.Costs.Intensity) +
      " flop/byte  (this machine's break-even: " +
      (std::isinf(V.Costs.BreakEvenIntensity)
           ? std::string("unreachable — aggregate CPU already >= GPU compute")
           : fmtNum(V.Costs.BreakEvenIntensity)) +
      " flop/byte)");
  if (Safety.InspectBytesPerIter > 0)
    V.Reasons.push_back("inspector: reads " +
                        fmtNum(Safety.InspectBytesPerIter) +
                        " B/iteration on one core before a parallel run (" +
                        fmtUs(inspectUsPerIter(Safety)) +
                        "/iter, in the cpu rate)");

  double CpuAggGFs = Machine.CpuThroughputGFs * Machine.CpuCores;
  // Phase 2.3: startup costs charged to this loop's runs, if any.
  StartupCharge Charge;
  if (auto It = Startup.find(LI.Loop); It != Startup.end())
    Charge = It->second;
  // Phase 3: a run's constant-size sections cost the GPU their transfer,
  // once per run. Not counted for the host: a section is a hull, often far
  // more than the run reads, and both host targets read what it does read.
  const double ThreadFixedUs = Machine.ThreadStartUs + Charge.CpuUs;
  const double LaunchFixedUs =
      Machine.KernelLaunchUs + Charge.GpuUs +
      FixedBytes * TransferScale * usPerByte(Machine.PcieBandwidthGBs);
  if (!Charge.Note.empty())
    V.Reasons.push_back(Charge.Note);
  if (!Machine.HasGpu)
    V.Reasons.push_back("no GPU on this machine (" + Machine.Name +
                        "): offload is not a choice");

  // A loop can lack a known TripCount for two different reasons (LoopInfo.h:
  // Kind and TripCount are independent facts), and only one of them leaves
  // anything safe to write into a runtime guard. VariableBound means the
  // *bound* itself is symbolic and LI.BoundText holds its printed source
  // text ("n") — that text is exactly the loop's trip count, since Start is
  // required to be known for this Kind. ConstantBound-with-no-TripCount
  // means the opposite: the bound folded to a compile-time constant, but
  // Start didn't (e.g. `for (int i = start; i < 8192; i++)` with `start` a
  // parameter) — LoopAnalysis.cpp never populates BoundText for this Kind
  // (there is nothing symbolic about the bound to print), so it reads as an
  // empty string here, not as "8192". Building `LI.BoundText + " >= " + T`
  // in that case does not fail to fold — it silently emits an if() clause
  // testing the empty left operand against T, which Clang correctly rejects
  // at compile time. Caught by an adversarial review of the Days 17-18
  // commit that first added a *second* path reachable through this same
  // defect (CpuGuardExpr, and the descending-loop CPU degrade, both built
  // on this same unchecked BoundText).
  //
  // There is no printed expression for "trip count" in the second case —
  // the actual count is `constant_bound - start`, and `start`'s source text
  // was never captured (LoopInfo only stores its folded *value*, when it
  // has one). Rather than reconstruct that expression textually (a real
  // fix, but a bigger one, deferred — see NOTES.md), this loop is priced no
  // further and declined here, the same way SafetyAnalyzer returns Unknown
  // rather than guess when it "cannot see this far": the ops/byte facts
  // already computed above stay in the report (they don't depend on Start),
  // but no Target needing a runtime guard is chosen, and neither GuardExpr
  // nor CpuGuardExpr is ever set from this path.
  if (!V.TripCount && LI.Kind != LoopKind::VariableBound) {
    V.Target = OffloadTarget::Sequential;
    V.Reasons.push_back(
        "-> SEQUENTIAL: trip count not statically known, and this loop's "
        "bound is a compile-time constant while its start value is not "
        "(e.g. a parameter) — there is no printable trip-count expression "
        "to guard a pragma on, so this loop is declined rather than one "
        "being fabricated");
    return V;
  }

  // Phase 3.3 (-gpu-occupancy): a kernel of P parallel iterations, P below
  // the machine's saturation S, runs at P / S of the device's rate: GPU
  // compute times S / P. P is the trip count (times the collapsed inner
  // loop's); each branch below applies it where it is known.
  const double Sat = FlagGpuOccupancy == Occupancy::On && Machine.HasGpu
                         ? Machine.GpuSaturationIters
                         : 0.0;
  std::optional<ParFactor> Par;
  if (Sat > 0.0)
    Par = parallelFactor(LI, Safety, Plan);
  // The outer loop's own count, when the trip count is symbolic: the
  // model's n is the bound text, P counts iterations: (n - start + [<=]) /
  // step, ascending loops with a constant start only (else not priced).
  // Plain: start 0, step 1, `<`: P's outer factor is n itself.
  bool OuterPlain = true;
  double OStart = 0.0, OStep = 1.0;
  if (Sat > 0.0 && Par && !V.TripCount) {
    if (!LI.Start || !LI.Step || *LI.Step <= 0 ||
        (LI.CmpOp != BO_LT && LI.CmpOp != BO_LE)) {
      Par.reset();
    } else {
      OStart = static_cast<double>(*LI.Start) - (LI.CmpOp == BO_LE ? 1.0 : 0.0);
      OStep = static_cast<double>(*LI.Step);
      OuterPlain = OStart == 0.0 && OStep == 1.0;
    }
  }
  const std::string SatText = fmtNum(std::ceil(Sat));
  const std::string ParUnknown =
      "occupancy: not priced: the parallel iteration count can't be written "
      "here (a collapsed inner loop's, or a descending or non-constant-start "
      "outer loop's), so the loop is priced as filling the device";
  // "P" as text, from the outer count's text.
  auto ParText = [&](const std::string &Outer) {
    std::string T = Outer;
    if (!OuterPlain) {
      T = "(" + Outer + (OStart > 0.0   ? " - " + coefText(OStart)
                         : OStart < 0.0 ? " + " + coefText(-OStart)
                                        : std::string()) +
          ")" + (OStep != 1.0 ? " / " + coefText(OStep) : "");
    }
    if (Par && Par->Const != 1.0)
      T += " * " + coefText(Par->Const);
    if (Par && !Par->Text.empty())
      T += " * " + Par->Text;
    return T;
  };

  if (SymWork) {
    // --- Phase 3: work per iteration is a polynomial in run-time sizes -----
    //
    // Compute-bound per operation (an inner loop reuses what the iteration
    // maps), so each target's time is n * W * (its time per op) plus fixed
    // costs; the GPU also moves the iteration's sections. Guards test the
    // loop's total work n * W against the crossover.
    const std::string N = V.TripCount ? std::to_string(*V.TripCount)
                                      : "(double)(" + LI.BoundText + ")";
    const std::string W = polyText(Work);
    const double Fs = std::max(usPerFlop(Machine.CpuThroughputGFs), Rho * StrSeq);
    const double Fc = std::max(usPerFlop(CpuAggGFs), Rho * StrAll);
    const double Fg = usPerFlop(Machine.GpuThroughputGFs);
    V.Reasons.push_back("total work n * W, n = " + N + "; per op seq=" +
                        fmtUs(Fs) + ", cpu=" + fmtUs(Fc) + ", gpu=" + fmtUs(Fg) +
                        ", fixed overhead launch=" + fmtUs(LaunchFixedUs) +
                        " vs thread-start=" + fmtUs(ThreadFixedUs));
    // A bound inspector reads on one core before the run, per iteration:
    // as ops, Ki of them come off each iteration's gain.
    const double Insp = inspectUsPerIter(Safety);
    if (Fs > Fc && std::isfinite(Insp / (Fs - Fc)) &&
        std::isfinite(ThreadFixedUs / (Fs - Fc))) {
      V.CpuBeatsSeq = true;
      const double Star = ThreadFixedUs / (Fs - Fc);
      const double Ki = Insp / (Fs - Fc);
      if (Star > 0.0 || Ki > 0.0)
        V.CpuGuardExpr =
            Ki > 0.0 ? N + " * (" + W + " - " + coefText(std::ceil(Ki)) + ") >= " +
                           std::to_string(Star > 0.0 ? nextPow2(Star) : 0)
                     : N + " * " + W + " >= " + std::to_string(nextPow2(Star));
      V.Reasons.push_back("cpu-vs-seq: threading pays off " +
                          (V.CpuGuardExpr ? "when (" + *V.CpuGuardExpr + ")"
                                          : std::string("unconditionally")) +
                          "; crossover at " + fmtNum(Star) + " ops");
    } else {
      V.Reasons.push_back("cpu-vs-seq: threading never beats sequential on "
                          "this machine model (per-op cost)");
    }
    // n * W * (Fc - Fg) - n * B * p >= Launch - Thread.
    const double PerIterTransfer =
        TransferPerIter * TransferScale * usPerByte(Machine.PcieBandwidthGBs);
    const double K = Fc > Fg ? PerIterTransfer / (Fc - Fg) : 0.0;
    const double T = Fc > Fg ? (LaunchFixedUs - ThreadFixedUs) / (Fc - Fg) : 0.0;
    if (Machine.HasGpu && Fc > Fg && std::isfinite(K) && std::isfinite(T)) {
      V.Target = OffloadTarget::GpuOffload;
      if (K > 0.0 || T > 0.0)
        V.GuardExpr = N + " * (" + W + " - " + coefText(std::ceil(K)) +
                      ") >= " + std::to_string(T > 0.0 ? nextPow2(T) : 0);
      // Phase 3.3: with P = n * m < S the GPU's compute is n * W * Fg * S/P
      // = W * Fg * S/m, so it wins when
      //   n * W * Fc - n * B * p - W * Fg * S/m >= Launch - Thread,
      // i.e. (over Fc) n * (W - Kc) - Sr * W [/ m] >= Tc. At P >= S the
      // old guard holds as it was; below, the capped one (which implies
      // it, up to rounding): the guard is (P >= S || capped) && old.
      if (Sat > 0.0 && !Par) {
        V.Reasons.push_back(ParUnknown);
      } else if (Sat > 0.0) {
        const std::string P = ParText(N);
        std::optional<double> PConst;
        if (V.TripCount && Par->Text.empty())
          PConst = static_cast<double>(*V.TripCount) * Par->Const;
        if (PConst && *PConst >= Sat) {
          V.Reasons.push_back("occupancy: " + fmtNum(*PConst) +
                              " parallel iterations, at least the device's " +
                              SatText + ": fills it");
        } else {
          // Rounded up: each term counts against the GPU.
          const double Sr = Sat * Fg / Fc / (OuterPlain ? Par->Const : 1.0);
          const double Kc = PerIterTransfer / Fc;
          const double Tc = (LaunchFixedUs - ThreadFixedUs) / Fc;
          const std::string Capped =
              N + " * (" + W + " - " + coefText(std::ceil(Kc)) + ") - " +
              coefText(ceilCoef(Sr)) +
              " * " + W +
              (!OuterPlain ? " * " + N + " / (" + P + ")"
               : Par->Text.empty() ? std::string()
                                   : " / " + Par->Text) +
              " >= " + std::to_string(Tc > 0.0 ? nextPow2(Tc) : 0);
          const std::string Below =
              PConst ? Capped
                     : "(" + P + " >= " + SatText + " || " + Capped + ")";
          V.GuardExpr = V.GuardExpr ? Below + " && " + *V.GuardExpr : Below;
          V.Reasons.push_back(
              "occupancy: the GPU pragma hands out " + P +
              " parallel iteration(s); below the device's " + SatText +
              " its compute runs at that fraction of the rate (x " + SatText +
              " / P), so the guard adds (" + Below + ")");
        }
      }
      V.Reasons.push_back("-> GPU_OFFLOAD" +
                          (V.GuardExpr ? " if (" + *V.GuardExpr + ")"
                                       : std::string(" unconditionally")) +
                          ": per-op cost below the host's; the guard subtracts "
                          "the iteration's transfer (" + fmtNum(K) +
                          " ops' worth) and needs the launch recovered");
    } else if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back("-> CPU_PARALLEL" +
                          (V.CpuGuardExpr ? " if (" + *V.CpuGuardExpr + ")"
                                          : std::string(" unconditionally")) +
                          ": threading beats sequential " +
                          (V.CpuGuardExpr ? "above that much work" : "at any size"));
    } else {
      V.Target = OffloadTarget::Sequential;
      V.Reasons.push_back("-> SEQUENTIAL: neither GPU offload nor host "
                          "threading beats running this loop sequentially");
    }
  } else if (V.TripCount) {
    // --- Concrete trip count: evaluate all three targets numerically -------
    int64_t N = *V.TripCount;
    // Span covers the mapped region [0, bound); equals the trip count when
    // stride is 1, wider than it otherwise — this is where stride overhead
    // is priced, with no separate gate needed (see header comment).
    int64_t Span = (LI.Kind == LoopKind::ConstantBound && LI.ConstBound)
                       ? *LI.ConstBound
                       : N;

    V.Costs.Flops = OpsPerIter * static_cast<double>(N);
    V.Costs.TouchedBytes = BytesPerIter * static_cast<double>(N);
    V.Costs.TransferBytes = BytesPerIter * static_cast<double>(Span);
    // Phase 2.1: the sections' own sizes, when constant (a descending loop's
    // bound is not its span, so this replaces Span there too).
    if (FromPlan) {
      bool AllKnown = true;
      double Bytes = 0.0;
      for (const ArrayRegion &R : V.Regions) {
        if (!R.ConstUnits) {
          AllKnown = false;
          break;
        }
        const llvm::StringRef K = R.mapKind();
        Bytes += static_cast<double>(*R.ConstUnits) * R.ElemBytes *
                 (K == "tofrom" ? 2 : 1);
      }
      V.Costs.TransferBytes =
          AllKnown ? Bytes : BytesPerIter * static_cast<double>(N);
    }

    const double Strided = StridedIter * static_cast<double>(N);
    V.Costs.SeqUs = std::max(
        {V.Costs.Flops * usPerFlop(Machine.CpuThroughputGFs),
         V.Costs.TouchedBytes *
             usPerByte(Machine.DramBandwidthGBs * Machine.SingleCoreDramShare),
         Strided * StrSeq});

    double CpuCompute = std::max(
        {V.Costs.Flops * usPerFlop(CpuAggGFs),
         V.Costs.TouchedBytes * usPerByte(Machine.DramBandwidthGBs),
         Strided * StrAll});
    V.Costs.CpuUs = CpuCompute + ThreadFixedUs +
                    static_cast<double>(N) * inspectUsPerIter(Safety);
    // Known unconditionally at this trip count: no CpuGuardExpr is needed
    // (or possible) — t_cpu vs t_seq was already decided numerically, not
    // symbolically, for this specific N.
    V.CpuBeatsSeq = V.Costs.CpuUs <= V.Costs.SeqUs;

    V.Costs.GpuLaunchUs = LaunchFixedUs;
    V.Costs.GpuTransferUs = V.Costs.TransferBytes * TransferScale *
                            usPerByte(Machine.PcieBandwidthGBs);
    V.Costs.GpuComputeUs =
        std::max(V.Costs.Flops * usPerFlop(Machine.GpuThroughputGFs),
                 V.Costs.TouchedBytes * usPerByte(Machine.GpuBandwidthGBs));
    // Phase 3.3: P = N * m parallel iterations below saturation.
    std::string OccNote;
    if (Sat > 0.0 && (!Par || !Par->Text.empty())) {
      OccNote = ParUnknown;
    } else if (Sat > 0.0) {
      const double P = static_cast<double>(N) * Par->Const;
      if (P >= 1.0 && P < Sat) {
        V.Costs.GpuComputeUs *= Sat / P;
        OccNote = "occupancy: " + fmtNum(P) + " parallel iteration(s), below "
                  "the device's " + SatText + ": GPU compute x " +
                  fmtNum(Sat / P);
      }
    }
    if (!OccNote.empty())
      V.Reasons.push_back(OccNote);
    V.Costs.GpuUs =
        V.Costs.GpuLaunchUs + V.Costs.GpuTransferUs + V.Costs.GpuComputeUs;
    if (!Machine.HasGpu)
      V.Costs.GpuUs = std::numeric_limits<double>::infinity();

    V.Reasons.push_back("trip count " + std::to_string(N) +
                         " (known): t_seq=" + fmtUs(V.Costs.SeqUs) +
                         ", t_cpu=" + fmtUs(V.Costs.CpuUs) +
                         ", t_gpu=" + fmtUs(V.Costs.GpuUs) + " (launch " +
                         fmtUs(V.Costs.GpuLaunchUs) + " + transfer " +
                         fmtUs(V.Costs.GpuTransferUs) + " + compute " +
                         fmtUs(V.Costs.GpuComputeUs) + ")");

    if (Machine.HasGpu && V.Costs.GpuUs <= V.Costs.CpuUs &&
        V.Costs.GpuUs <= V.Costs.SeqUs) {
      V.Target = OffloadTarget::GpuOffload;
      V.Reasons.push_back("-> GPU_OFFLOAD: cheapest of the three modelled times");
    } else if (V.Costs.CpuUs <= V.Costs.SeqUs) {
      V.Target = OffloadTarget::CpuParallel;
      std::string Why = !Machine.HasGpu ? std::string("threading beats sequential")
                        : V.Costs.GpuTransferUs > V.Costs.GpuComputeUs
                             ? "GPU is transfer-bound (" + fmtUs(V.Costs.GpuTransferUs) +
                                   " of " + fmtUs(V.Costs.GpuUs) + " is data movement)"
                             : "GPU's compute/launch cost doesn't beat threading on the host";
      V.Reasons.push_back("-> CPU_PARALLEL: " + Why);
    } else {
      V.Target = OffloadTarget::Sequential;
      V.Reasons.push_back(
          "-> SEQUENTIAL: trip count too small to recover thread-start overhead (" +
          fmtUs(ThreadFixedUs) + ") or kernel-launch overhead (" +
          fmtUs(LaunchFixedUs) + ")");
    }
  } else {
    // --- Symbolic trip count: compare per-element rates ------------------
    //
    // Flops(n) and bytes(n) are both proportional to n with a fixed ratio
    // (the intensity above), so whichever of the two candidate terms inside
    // each max() dominates is the same for every n > 0 — each side reduces
    // to one linear function of n, and the GPU-vs-CPU crossover has a closed
    // form rather than needing a numeric search.
    double GpuTransferRate =
        TransferPerIter * TransferScale * usPerByte(Machine.PcieBandwidthGBs);
    double GpuComputeRate =
        std::max(OpsPerIter * usPerFlop(Machine.GpuThroughputGFs),
                 BytesPerIter * usPerByte(Machine.GpuBandwidthGBs));
    double RateGpu = GpuTransferRate + GpuComputeRate;
    double RateCpu =
        std::max({OpsPerIter * usPerFlop(CpuAggGFs),
                  BytesPerIter * usPerByte(Machine.DramBandwidthGBs),
                  StridedIter * StrAll}) +
        inspectUsPerIter(Safety);
    // Single-core rate, for the same reason SeqUs uses SingleCoreDramShare
    // in the concrete-trip branch above: one core cannot saturate DRAM.
    double RateSeq =
        std::max({OpsPerIter * usPerFlop(Machine.CpuThroughputGFs),
                  BytesPerIter * usPerByte(Machine.DramBandwidthGBs *
                                           Machine.SingleCoreDramShare),
                  StridedIter * StrSeq});

    V.Reasons.push_back(
        "trip count symbolic (bound: " + LI.BoundText +
        "); per-element rate gpu=" + fmtUs(RateGpu) + "/iter, cpu=" +
        fmtUs(RateCpu) + "/iter, seq=" + fmtUs(RateSeq) +
        "/iter, fixed overhead launch=" + fmtUs(LaunchFixedUs) +
        " vs thread-start=" + fmtUs(ThreadFixedUs));

    // --- CPU-vs-sequential crossover, independent of the GPU decision below.
    //
    // t_seq(n) = RateSeq * n (no fixed overhead: nothing to start up)
    // t_cpu(n) = RateCpu * n + ThreadStartUs
    // Solving RateSeq*n = RateCpu*n + ThreadStartUs gives the same kind of
    // closed-form crossover as the GPU guard below, just against a different
    // pair of rates. When RateSeq <= RateCpu, threading is cheaper per
    // element *and* pays no fixed cost advantage to offset — sequential
    // already loses at every n, so CpuBeatsSeq holds unconditionally in that
    // case too; it is only when RateSeq is strictly cheaper than RateCpu
    // that ThreadStartUs can ever dominate, which is the case guarded below.
    if (RateSeq > RateCpu) {
      double NStarCpu = ThreadFixedUs / (RateSeq - RateCpu);
      V.CpuBeatsSeq = true;
      if (NStarCpu > 0.0) {
        int64_t TCpu = nextPow2(NStarCpu);
        V.CpuGuardExpr = LI.BoundText + " >= " + std::to_string(TCpu);
      }
      V.Reasons.push_back(
          "cpu-vs-seq: threading" +
          (V.CpuGuardExpr ? (" pays off when (" + *V.CpuGuardExpr + ")")
                          : std::string(" pays off unconditionally")) +
          "; crossover n* = " + fmtNum(NStarCpu) +
          (V.CpuGuardExpr ? ", rounded up to a power of two" : ""));
    } else {
      // RateSeq <= RateCpu: aggregate threading is not even cheaper per
      // element than one core alone on this machine model, so no fixed-cost
      // amortization at any n can make it pay. Distinct from the RateGpu <
      // RateCpu case below, and checked independently — a machine model
      // where GPU also loses to CPU (e.g. --cpu-cores=1) must not silently
      // fall through to a CPU_PARALLEL verdict the numbers themselves
      // contradict; that was a real gap this pass previously had, and
      // dividing by (RateCpu - RateSeq) here would additionally be a
      // divide-by-zero when they are equal.
      V.CpuBeatsSeq = false;
      V.Reasons.push_back(
          "cpu-vs-seq: threading never beats sequential on this machine "
          "model (rate_seq <= rate_cpu)");
    }

    if (Machine.HasGpu && RateGpu < RateCpu) {
      double NStar = (LaunchFixedUs - ThreadFixedUs) / (RateCpu - RateGpu);
      // Phase 3.3: below n = S/m the GPU's compute is GpuComputeRate * S/m
      // whatever n is, so it wins at
      //   n >= (Launch - Thread + S/m * rate) / (rate_cpu - transfer rate),
      // or else from S/m on, where the old crossover NStar (below it) holds.
      if (Sat > 0.0 && (!Par || !Par->Text.empty())) {
        V.Reasons.push_back(ParUnknown);
      } else if (Sat > 0.0) {
        // In the bound's units: P = (n - start) / step * m reaches S at
        // start + step * S / m.
        const double SatN = OStart + OStep * Sat / Par->Const;
        if (std::max(NStar, 0.0) < SatN) {
          double Below = SatN;
          if (RateCpu > GpuTransferRate)
            Below = std::min(SatN, (LaunchFixedUs - ThreadFixedUs +
                                    SatN * GpuComputeRate) /
                                       (RateCpu - GpuTransferRate));
          V.Reasons.push_back(
              "occupancy: the GPU pragma hands out " + ParText(LI.BoundText) +
              " parallel iteration(s); below the device's " + SatText +
              " its compute costs that of " + SatText + ": crossover n* = " +
              fmtNum(Below) + " (was " + fmtNum(NStar) + ")");
          NStar = Below;
        }
      }
      if (NStar <= 0.0) {
        V.Target = OffloadTarget::GpuOffload;
        V.Reasons.push_back(
            "-> GPU_OFFLOAD unconditionally: GPU's per-element cost is lower "
            "and its fixed overhead is already no worse");
      } else {
        int64_t T = nextPow2(NStar);
        V.Target = OffloadTarget::GpuOffload;
        V.GuardExpr = LI.BoundText + " >= " + std::to_string(T);
        V.Reasons.push_back(
            "-> GPU_OFFLOAD if (" + *V.GuardExpr +
            "): crossover solved from launch_us + rate_gpu*n = "
            "thread_start_us + rate_cpu*n, n* = " +
            fmtNum(NStar) + ", rounded up to a power of two");
      }
    } else if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back(
          "-> CPU_PARALLEL" +
          (V.CpuGuardExpr ? (" if (" + *V.CpuGuardExpr + ")")
                          : std::string(" unconditionally")) +
          (Machine.HasGpu
               ? ": GPU's per-element cost never falls below the host's, so "
                 "no n makes offload pay off, and threading beats sequential "
               : ": threading beats sequential ") +
          (V.CpuGuardExpr ? "above that guard" : "at every n"));
    } else {
      // Neither target's per-element rate beats the alternative that would
      // otherwise catch it: GPU loses to CPU threading, and CPU threading
      // itself never recovers its own fixed cost against running the loop
      // sequentially on this machine model. Previously this branch was
      // unreachable — CPU_PARALLEL was chosen unconditionally whenever GPU
      // lost, without ever checking CpuBeatsSeq — so a machine model where
      // aggregate CPU threading doesn't even beat one core (e.g.
      // --cpu-cores=1 --single-core-dram-share=1.0) produced a verdict the
      // model's own numbers contradicted.
      V.Target = OffloadTarget::Sequential;
      V.Reasons.push_back(
          "-> SEQUENTIAL: neither GPU offload nor host threading beats "
          "running this loop sequentially on this machine model");
    }
  }

  return V;
}

ProfitabilityVerdict
ProfitabilityAnalyzer::priceResident(const LoopInfo &LI,
                                     const LoopSafety &Safety,
                                     const RegionPlan &Plan, double Scale,
                                     bool NoTrips, bool NoCallTrips) {
  TransferScale = Scale;
  NoInnerTrips = NoTrips;
  NoCallTripTexts = NoCallTrips;
  ProfitabilityVerdict V = priceLoop(LI, Safety, &Plan);
  TransferScale = 1.0;
  NoInnerTrips = false;
  NoCallTripTexts = false;
  return V;
}

void ProfitabilityAnalyzer::setStartupCharge(const ForStmt *Loop,
                                             StartupCharge C) {
  Startup[Loop] = std::move(C);
}

void ProfitabilityAnalyzer::declineNested(const ForStmt *Loop,
                                          std::string Why) {
  Nested[Loop] = std::move(Why);
}

void ProfitabilityAnalyzer::hostOnlyNested(const ForStmt *Loop,
                                           std::string Why) {
  NestedHost[Loop] = std::move(Why);
}

namespace {
enum class OuterWins { On, Off };
}
static llvm::cl::opt<OuterWins> FlagOuterWinsOpt(
    "outer-wins",
    llvm::cl::desc("When a loop with a pragma calls a function whose loop "
                   "would get a target region, which one gives way (Phase 4)"),
    llvm::cl::values(
        clEnumValN(OuterWins::On, "on",
                   "the callee's loop loses the GPU, keeps host threads if "
                   "they pay (default)"),
        clEnumValN(OuterWins::Off, "off",
                   "the calling loop gets no pragma (ablation baseline)")),
    llvm::cl::init(OuterWins::On));

namespace {
enum class GpuChecks { On, Off };
}
static llvm::cl::opt<GpuChecks> FlagGpuAliasChecksOpt(
    "gpu-alias-checks",
    llvm::cl::desc("A GPU loop whose pointers are checked apart only at run "
                   "time runs as `if (check) <GPU loop> else <original "
                   "loop>` (Phase 3.2)"),
    llvm::cl::values(
        clEnumValN(GpuChecks::On, "on", "branch on the check (default)"),
        clEnumValN(GpuChecks::Off, "off",
                   "such loops stay on the host (ablation baseline)")),
    llvm::cl::init(GpuChecks::On));

bool gpuAliasChecksFromFlags() { return FlagGpuAliasChecksOpt == GpuChecks::On; }

ProfitabilityVerdict
ProfitabilityAnalyzer::analyzeLoop(const LoopInfo &LI, const LoopSafety &Safety,
                                   const RegionPlan *Plan) {
  ProfitabilityVerdict V = priceLoop(LI, Safety, Plan);
  applyPolicy(V);
  V.ScalarClauses = Safety.ScalarClauses;
  V.AliasGuard = Safety.AliasGuard;
  if (Plan) {
    V.Collapse2 = Safety.Collapse2;
    V.MapGuard = Plan->MapGuard;
    for (const clang::VarDecl *S : Safety.HostScalars)
      V.ScalarMaps += " map(tofrom: " + S->getNameAsString() + ")";
    // Reported next to the sections it protects.
    if (!V.MapGuard.empty() && Safety.Verdict == SafetyVerdict::Safe) {
      auto It = llvm::find_if(V.Reasons, [](const std::string &R) {
        return llvm::StringRef(R).starts_with("data/iteration: ");
      });
      V.Reasons.insert(It == V.Reasons.end() ? It : It + 1,
                       "map guard: " + V.MapGuard);
    }
  }

  // Phase 1.6: a false if(target:) still runs teams/parallel on the host,
  // and overlapping arrays can't be mapped as separate regions, so a loop
  // whose pointers are only checked apart at run time stays on the host.
  // Phase 3.2: unless the check selects between the GPU loop and the
  // original one in the source (OmpRewriter): the target construct, and its
  // maps, are then reached only when the bases are apart. Not for checks
  // calling the bound inspectors (CPU only, Phase 2.5).
  // The map() sections must be apart too (RegionPlan::SectionApart).
  const bool Apart = Plan && !Plan->SectionApart.empty();
  // Only with RegionPlanner's sections: SectionApart covers what is mapped
  // (under -maps=bound nothing tests the base[0:extent] sections).
  if (V.Target == OffloadTarget::GpuOffload && Plan &&
      (!V.AliasGuard.empty() || Apart) && gpuAliasChecksFromFlags() &&
      V.AliasGuard.find("p05_") == std::string::npos) {
    V.AliasBranch = true; // reported at the end, if still on the GPU
    V.BranchCheck = V.AliasGuard;
    if (Apart)
      for (const std::string &T : Plan->SectionApart)
        V.BranchCheck += (V.BranchCheck.empty() ? "" : " && ") + T;
  } else if (V.Target == OffloadTarget::GpuOffload &&
             (!V.AliasGuard.empty() || Apart)) {
    V.GuardExpr.reset();
    if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back("GPU offload declined: pointer disjointness is only "
                          "checked at run time -> CPU_PARALLEL, guarded by "
                          "the check");
    } else {
      V.Target = OffloadTarget::Sequential;
      V.CpuGuardExpr.reset();
      V.Reasons.push_back("GPU offload declined: pointer disjointness is only "
                          "checked at run time, and threading does not beat "
                          "sequential -> SEQUENTIAL");
    }
  }

  // Phase 2.5: code imported from another input runs on the device only
  // with `declare target` there, in a file this tool does not rewrite.
  if (V.Target == OffloadTarget::GpuOffload && !Safety.ForeignCallee.empty()) {
    const std::string Why = "GPU offload declined: it calls " +
                            Safety.ForeignCallee +
                            ", defined in another file, which would need "
                            "`declare target` there";
    V.GuardExpr.reset();
    if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back(Why + " -> CPU_PARALLEL");
    } else {
      V.Target = OffloadTarget::Sequential;
      V.CpuGuardExpr.reset();
      V.Reasons.push_back(Why + ", and threading does not beat sequential "
                                "-> SEQUENTIAL");
    }
  }

  // Phase 2.5: `ii++, iOff++` is not OpenMP's canonical loop form; the
  // loops around this one can still get a pragma.
  if (V.Target != OffloadTarget::Sequential && !LI.Linked.empty()) {
    V.Target = OffloadTarget::Sequential;
    V.GuardExpr.reset();
    V.CpuGuardExpr.reset();
    V.Reasons.push_back("declined: the header also steps '" +
                        LI.Linked.front().Var->getNameAsString() +
                        "', which OpenMP's canonical loop form doesn't "
                        "allow -> SEQUENTIAL");
  }

  // Interlock (Phase 1.3): every map() clause is `base[0:bound]`, which is
  // only the right region when each access is exactly `base[i]`. The
  // dependence tests now prove loops SAFE whose accesses are not
  // (`a[i] = b[i + 1]`, `m[i][j]`); offloading those would leave part of the
  // touched memory unmapped on the device. Decline GPU offload for them —
  // under either policy — until Phase 2.1 sizes regions from the affine
  // ranges. Host threading needs no map, so it stays available whenever the
  // cost model says threading beats sequential.
  // Phase 2.1 (Plan): every base needs a section RegionPlanner could prove,
  // and no callee may reach memory a map() can't name.
  const bool Mappable =
      Plan ? Plan->Mappable && Safety.CalleesMappable : Safety.GpuMappable;
  if (V.Target == OffloadTarget::GpuOffload && !Mappable && Plan) {
    std::string Why = Plan->Why.empty()
                          ? std::string("a callee reaches a global, or "
                                        "memory through a pointer that "
                                        "wasn't composed into the loop")
                          : Plan->Why.front();
    V.GuardExpr.reset();
    if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back("GPU offload declined: no map() section: " + Why +
                          " -> CPU_PARALLEL, which needs no map");
    } else {
      V.Target = OffloadTarget::Sequential;
      V.CpuGuardExpr.reset();
      V.Reasons.push_back("GPU offload declined: no map() section: " + Why +
                          ", and threading does not beat sequential -> "
                          "SEQUENTIAL");
    }
  }
  if (V.Target == OffloadTarget::GpuOffload && !Mappable) {
    V.GuardExpr.reset();
    if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back(
          "GPU offload declined: map() regions are only sized correctly when "
          "every access is exactly base[i] (range-based maps are Phase 2.1) "
          "-> CPU_PARALLEL, which needs no map");
    } else {
      V.Target = OffloadTarget::Sequential;
      V.CpuGuardExpr.reset();
      V.Reasons.push_back(
          "GPU offload declined: map() regions are only sized correctly when "
          "every access is exactly base[i] (range-based maps are Phase 2.1), "
          "and threading does not beat sequential -> SEQUENTIAL");
    }
  }
  if (auto It = NestedHost.find(LI.Loop);
      It != NestedHost.end() && V.Evaluated &&
      V.Target == OffloadTarget::GpuOffload) {
    V.GuardExpr.reset();
    if (V.CpuBeatsSeq) {
      V.Target = OffloadTarget::CpuParallel;
      V.Reasons.push_back(It->second + " -> CPU_PARALLEL");
    } else {
      V.Target = OffloadTarget::Sequential;
      V.CpuGuardExpr.reset();
      V.Reasons.push_back(It->second +
                          ", and threading does not beat sequential -> "
                          "SEQUENTIAL");
    }
  }
  if (auto It = Nested.find(LI.Loop);
      It != Nested.end() && V.Evaluated &&
      V.Target != OffloadTarget::Sequential) {
    V.Target = OffloadTarget::Sequential;
    V.GuardExpr.reset();
    V.CpuGuardExpr.reset();
    V.Reasons.push_back(It->second);
  }
  if (V.AliasBranch) {
    V.AliasBranch = V.Target == OffloadTarget::GpuOffload;
    if (!V.AliasBranch)
      V.BranchCheck.clear();
    if (V.AliasBranch)
      V.Reasons.push_back("GPU behind the run-time overlap check: if (check) "
                          "the GPU loop, else the original loop");
  }
  return V;
}

bool naiveHostThreadsFromFlags() { return FlagNaiveHost == NaiveHost::Threads; }

/// Phase 3.2 (-naive-host=threads): if the GPU is declined for this naive
/// loop later on, it falls back to unguarded threads, not to the cost
/// model's threads-vs-sequential decision.
static void naiveHostThreads(ProfitabilityVerdict &V) {
  if (FlagNaiveHost != NaiveHost::Threads)
    return;
  V.CpuGuardExpr.reset(); // no cost guard on the fallback either
  if (V.CpuBeatsSeq)
    return;
  // CpuBeatsSeq now means "host threads allowed", as under all-cpu.
  V.CpuBeatsSeq = true;
  V.Reasons.push_back("naive policy: if the GPU is declined, host threads, "
                      "unguarded (the cost model's threads-vs-sequential "
                      "decision is not consulted)");
}

void ProfitabilityAnalyzer::applyPolicy(ProfitabilityVerdict &V) {
  if (PolicyMode == Policy::AllCpu) {
    if (!V.Evaluated) // never overrides the safety gate
      return;
    V.Reasons.push_back("all-cpu policy (testing): overriding " +
                        toString(V.Target).str() +
                        " -- CPU parallel for on every SAFE loop");
    V.Target = OffloadTarget::CpuParallel;
    V.GuardExpr.reset();
    V.CpuGuardExpr.reset();
    V.CpuBeatsSeq = true;
    return;
  }
  if (PolicyMode != Policy::Naive)
    return;

  // Naive never overrides the safety gate -- an unevaluated loop (UNSAFE,
  // UNKNOWN, or ConstantBound-with-unknown-start, see the "no printable
  // trip-count expression" branch above) stays unevaluated under every
  // policy. That gate is a correctness fact, not a profitability opinion.
  if (!V.Evaluated)
    return;

  // Every region needs a real map() extent to offload onto; a loop that
  // priceLoop declined before ever computing one (the ConstantBound path
  // with an unknown Start, see the "-> SEQUENTIAL: trip count not
  // statically known" branch) leaves V.Target == Sequential and V.Regions
  // populated with empty ExtentText -- nothing here to overwrite that with
  // a valid pragma, so leave it declined rather than emit map(kind: base[0:])
  // with a blank extent.
  for (const ArrayRegion &R : V.Regions) {
    if (R.ExtentText.empty() && R.SectionText.empty()) {
      V.Reasons.push_back(
          "naive policy: declined -- no printable map() extent for this "
          "loop (see the SEQUENTIAL reason above), same as the gated policy");
      return;
    }
  }

  if (V.Target == OffloadTarget::GpuOffload && !V.GuardExpr) {
    // Already unconditional GPU offload -- naive and gated agree here, and
    // there's nothing to override. Still worth a line: it says the
    // agreement was checked, not assumed.
    V.Reasons.push_back(
        "naive policy: agrees with the gated policy (unconditional "
        "GPU_OFFLOAD already)");
    naiveHostThreads(V);
    return;
  }

  V.Reasons.push_back(
      "naive policy: overriding gated verdict " + toString(V.Target).str() +
      (V.GuardExpr ? (" if (" + *V.GuardExpr + ")") : std::string()) +
      " -- offloading unconditionally because this loop is SAFE, without "
      "consulting the cost model's decision");
  V.Target = OffloadTarget::GpuOffload;
  V.GuardExpr.reset();
  V.CpuGuardExpr.reset();
  naiveHostThreads(V);
  // Under -naive-host=gated (the old naive),
  // V.CpuBeatsSeq is deliberately left as priceLoop computed it: OmpRewriter
  // consults it independently (e.g. to decide whether a descending GPU loop
  // may degrade to a CPU pragma instead of being declined outright), and
  // forcing it true here would let this pass emit a pragma the cost model
  // itself contradicts -- exactly the invariant OmpRewriter.h documents and
  // enforces for the gated policy already.
}

const FunctionDecl *functionOf(ASTContext &Ctx, const Stmt *S) {
  DynTypedNodeList Ps = Ctx.getParents(*S);
  while (!Ps.empty()) {
    if (const auto *F = Ps[0].get<FunctionDecl>())
      return F->getCanonicalDecl();
    Ps = Ctx.getParents(Ps[0]);
  }
  return nullptr;
}

llvm::DenseSet<const FunctionDecl *> reachableFrom(CallResolver &Resolver,
                                                   const LoopInfo &Loop) {
  llvm::DenseSet<const FunctionDecl *> Out;
  for (const FunctionDecl *C : Loop.Callees) {
    Out.insert(C->getCanonicalDecl());
    for (const ResolvedCallee &RC : Resolver.getReachable(C).Reachable)
      Out.insert(RC.Callee->getCanonicalDecl());
  }
  return Out;
}

std::vector<int> constructKinds(const SourceManager &SM,
                                const std::vector<LoopInfo> &Loops,
                                const std::vector<ProfitabilityVerdict> &Vs) {
  std::vector<int> Out(Loops.size(), 0);
  for (size_t K = 0; K < Loops.size(); ++K) {
    const ProfitabilityVerdict &V = Vs[K];
    bool Under = false;
    for (int A = Loops[K].Parent; A >= 0; A = Loops[A].Parent)
      Under |= Out[A] != 0;
    if (Under || !V.Evaluated ||
        !SM.isWrittenInMainFile(Loops[K].Loop->getBeginLoc()))
      continue;
    if (V.Target == OffloadTarget::GpuOffload)
      Out[K] = 2;
    else if (V.Target == OffloadTarget::CpuParallel && V.CpuBeatsSeq)
      Out[K] = 1;
  }
  return Out;
}

void declineNestedConstructs(
    ProfitabilityAnalyzer &Profit, ASTContext &Ctx, CallResolver &Resolver,
    const std::vector<LoopInfo> &Loops, const std::vector<LoopSafety> &Safety,
    const std::vector<std::optional<RegionPlan>> &Plans,
    std::vector<ProfitabilityVerdict> &Verdicts) {
  const size_t N = Loops.size();
  std::vector<const FunctionDecl *> Fn(N);
  std::vector<llvm::DenseSet<const FunctionDecl *>> Reach(N);
  for (size_t K = 0; K < N; ++K) {
    Fn[K] = functionOf(Ctx, Loops[K].Loop);
    Reach[K] = reachableFrom(Resolver, Loops[K]);
  }
  std::vector<bool> Declined(N, false), HostOnly(N, false);
  for (bool Changed = true; Changed;) {
    Changed = false;
    const std::vector<int> Kind =
        constructKinds(Ctx.getSourceManager(), Loops, Verdicts);
    for (size_t K = 0; K < N; ++K) {
      if (!Kind[K] || Declined[K])
        continue;
      for (size_t J = 0; J < N; ++J) {
        // Phase 2.5: another input's loops are decided in its own run, so
        // any of them may get a target region there.
        if (!(Kind[J] == 2 || Loops[J].Foreign) || !Fn[J] ||
            !Reach[K].count(Fn[J]))
          continue;
        // Phase 4 (-outer-wins): the callee's loop gives way instead (once:
        // should it still be a target, the caller is declined after all).
        if (FlagOuterWinsOpt == OuterWins::On && !Loops[J].Foreign &&
            !HostOnly[J]) {
          const SourceManager &SM = Ctx.getSourceManager();
          HostOnly[J] = Changed = true;
          Profit.hostOnlyNested(
              Loops[J].Loop,
              "GPU offload declined: '" + Fn[J]->getNameAsString() +
                  "' is called from the loop at line " +
                  std::to_string(
                      SM.getSpellingLineNumber(Loops[K].Loop->getBeginLoc())) +
                  ", which gets a pragma of its own, and a target region "
                  "can't run inside another construct");
          Verdicts[J] = Profit.analyzeLoop(Loops[J], Safety[J],
                                           Plans[J] ? &*Plans[J] : nullptr);
          continue;
        }
        Declined[K] = Changed = true;
        Profit.declineNested(
            Loops[K].Loop,
            Loops[J].Foreign
                ? "declined: it calls " + foreignLabel(Fn[J]) +
                      ", defined in another file, whose loops may get a "
                      "target region there, and one can't run inside "
                      "another construct -> SEQUENTIAL"
                : "declined: it calls '" + Fn[J]->getNameAsString() +
                      "', which has a target region of its own, and one "
                      "can't run inside another construct -> SEQUENTIAL");
        Verdicts[K] = Profit.analyzeLoop(Loops[K], Safety[K],
                                         Plans[K] ? &*Plans[K] : nullptr);
        break;
      }
    }
  }
}

std::string chargeStartup(ProfitabilityAnalyzer &Profit,
                          const MachineModel &Machine, ASTContext &Ctx,
                          CallResolver &Resolver,
                          const std::vector<LoopInfo> &Loops,
                          const std::vector<LoopSafety> &Safety,
                          const std::vector<std::optional<RegionPlan>> &Plans,
                          std::vector<ProfitabilityVerdict> &Verdicts) {
  if (Machine.CpuInitUs <= 0.0 && Machine.GpuInitUs <= 0.0)
    return "";
  std::string Costs = "runtime " + fmtUs(Machine.CpuInitUs);
  if (Machine.HasGpu)
    Costs += ", device " + fmtUs(Machine.GpuInitUs);
  const FunctionDecl *Main = nullptr;
  for (const Decl *D : Ctx.getTranslationUnitDecl()->decls())
    if (const auto *F = dyn_cast<FunctionDecl>(D))
      if (F->isMain() && F->doesThisDeclarationHaveABody())
        Main = F;
  if (!Main)
    return "startup costs (" + Costs + ") not priced: no main() in this "
           "file, so how many constructs share them can't be seen";

  const SourceManager &SM = Ctx.getSourceManager();
  const size_t N = Loops.size();
  // Runs per entry of the function: constant trips of the loops around.
  std::vector<double> Runs(N, 1.0);
  for (size_t K = 0; K < N; ++K)
    for (int A = Loops[K].Parent; A >= 0; A = Loops[A].Parent)
      if (Loops[A].TripCount && *Loops[A].TripCount > 0)
        Runs[K] *= static_cast<double>(*Loops[A].TripCount);

  // Only constructs main() can reach run, so only they share the costs.
  llvm::DenseSet<const FunctionDecl *> Live{Main->getCanonicalDecl()};
  for (const ResolvedCallee &RC : Resolver.getReachable(Main).Reachable)
    Live.insert(RC.Callee->getCanonicalDecl());
  std::vector<bool> Runs1(N);
  for (size_t K = 0; K < N; ++K)
    Runs1[K] = Live.count(functionOf(Ctx, Loops[K].Loop)) > 0;
  auto Kind = [&](const std::vector<ProfitabilityVerdict> &Vs) {
    std::vector<int> Out = constructKinds(SM, Loops, Vs);
    for (size_t K = 0; K < N; ++K)
      if (!Runs1[K])
        Out[K] = 0;
    return Out;
  };

  std::vector<int> Cur = Kind(Verdicts);
  for (size_t Round = 0; Round <= N + 1; ++Round) {
    unsigned NCpu = 0, NGpu = 0;
    for (int C : Cur) {
      NCpu += C == 1;
      NGpu += C == 2;
    }
    std::vector<ProfitabilityVerdict> Next;
    for (size_t K = 0; K < N; ++K) {
      // The loop itself counted in, whichever target it ends up on.
      const unsigned ShCpu = NCpu - (Cur[K] == 1) + 1;
      const unsigned ShGpu = NGpu - (Cur[K] == 2) + 1;
      ProfitabilityAnalyzer::StartupCharge C;
      C.CpuUs = Machine.CpuInitUs / ShCpu / Runs[K];
      C.GpuUs = Machine.HasGpu ? Machine.GpuInitUs / ShGpu / Runs[K] : 0.0;
      C.Note = "startup (main() in this file): runtime " +
               fmtUs(Machine.CpuInitUs) + " / " + std::to_string(ShCpu) +
               " construct(s)";
      if (Machine.HasGpu)
        C.Note += ", device " + fmtUs(Machine.GpuInitUs) + " / " +
                  std::to_string(ShGpu);
      C.Note += ", over " + fmtNum(Runs[K]) + " run(s): +" +
                fmtUs(C.CpuUs) + " on t_cpu" +
                (Machine.HasGpu ? ", +" + fmtUs(C.GpuUs) + " on t_gpu" : "");
      Profit.setStartupCharge(Loops[K].Loop, std::move(C));
      const RegionPlan *P = Plans[K] ? &*Plans[K] : nullptr;
      Next.push_back(Profit.analyzeLoop(Loops[K], Safety[K], P));
    }
    std::vector<int> NextKind = Kind(Next);
    Verdicts = std::move(Next);
    if (NextKind == Cur)
      break;
    Cur = std::move(NextKind);
  }
  return "startup costs (" + Costs + ") priced: main() is in this file";
}

void printProfitabilityReport(llvm::raw_ostream &OS,
                              const ProfitabilityVerdict &V) {
  OS << "  profitability : " << toString(V.Target);
  if (V.GuardExpr)
    OS << " if (" << *V.GuardExpr << ")";
  else if (V.Target == OffloadTarget::CpuParallel && V.CpuGuardExpr)
    OS << " if (" << *V.CpuGuardExpr << ")";
  OS << "\n";
  for (const std::string &Reason : V.Reasons)
    OS << "    - " << Reason << "\n";
  OS << "\n";
}

} // namespace p05
