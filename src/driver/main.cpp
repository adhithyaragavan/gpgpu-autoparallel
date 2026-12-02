// p05tool driver — wiring only.
//
// The tool parses a translation unit, runs the loop analysis over it, and
// prints a report. All actual analysis lives in src/analysis/; codegen will
// live in src/codegen/. Keep this file free of analysis logic.
//
// Build:
//   cmake -G Ninja -S . -B build -DCMAKE_PREFIX_PATH=<path to LLVM/Clang cmake config>
//   ninja -C build
// Run:
//   ./build/p05tool benchmarks/example.c --

#include "analysis/AffineAccess.h"
#include "analysis/CallResolver.h"
#include "analysis/CrossTU.h"
#include "analysis/DataRegions.h"
#include "analysis/FieldAllocs.h"
#include "analysis/Hoisting.h"
#include "analysis/LoopAnalysis.h"
#include "analysis/Profitability.h"
#include "analysis/Rejection.h"
#include "analysis/SafetyAnalysis.h"
#include "analysis/ScalarAnalysis.h"
#include "analysis/Summaries.h"
#include "codegen/OmpRewriter.h"

#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Rewrite/Core/Rewriter.h"
#include "clang/Tooling/CommonOptionsParser.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>

using namespace clang;
using namespace clang::tooling;

namespace {

llvm::cl::opt<bool>
    RewriteFlag("rewrite",
               llvm::cl::desc("Emit a sibling <name>.omp.c with OpenMP "
                              "target-offload pragmas for GPU_OFFLOAD loops "
                              "and #pragma omp parallel for for "
                              "CPU_PARALLEL loops"),
               llvm::cl::init(false), llvm::cl::cat(p05::optionCategory()));

llvm::cl::opt<std::string> RewriteOutputPath(
    "o",
    llvm::cl::desc("Output path for -rewrite (default: <input>.omp.c)"),
    llvm::cl::init(""), llvm::cl::cat(p05::optionCategory()));

/// Derives the -rewrite output path: RewriteOutputPath if given, else the
/// input path with its extension replaced by ".omp.c".
std::string rewriteOutputPath(StringRef InputFile) {
  if (!RewriteOutputPath.empty())
    return RewriteOutputPath;
  llvm::SmallString<256> Path(InputFile);
  llvm::sys::path::replace_extension(Path, ".omp.c");
  return std::string(Path);
}

/// Phase 2.5 (-cross-tu): the index of every input, and the inputs whose
/// imports failed validation (analysed again without, with the reason).
struct CrossTUState {
  p05::CrossTUIndex *Index = nullptr;
  std::map<std::string, std::string> Dropped;
  bool Rerun = false; ///< this run is the one without imports
};

class LoopAnalysisConsumer : public ASTConsumer {
public:
  LoopAnalysisConsumer(p05::MachineModel Machine, p05::Policy PolicyMode,
                       std::string InputFile, FileManager &Files,
                       CrossTUState &CTU)
      : Machine(Machine), PolicyMode(PolicyMode),
        InputFile(std::move(InputFile)), Files(Files), CTU(CTU) {}

  void HandleTranslationUnit(ASTContext &Context) override {
    p05::beginTranslationUnit(Context);
    p05::ImportResult Imports;
    if (CTU.Index)
      CTU.Index->beginFile(Context, InputFile);
    if (CTU.Index && !CTU.Rerun) {
      Imports = CTU.Index->importInto(Context, Files, InputFile);
      if (!Imports.Conflict.empty()) {
        // Nothing printed yet: the driver analyses this file again,
        // without imports, and says why.
        CTU.Dropped[InputFile] = Imports.Conflict;
        return;
      }
    }

    // Phase 3.2 (-field-allocs): a single input is the whole program.
    if (!CTU.Index && p05::wholeProgramFromFlags() &&
        p05::fieldAllocsFromFlags()) {
      p05::scanFieldAllocs(Context);
      p05::finishFieldAllocs();
    }

    p05::LoopCollector Collector(Context);
    Collector.TraverseDecl(Context.getTranslationUnitDecl());

    p05::CallResolver Resolver(Context);
    p05::SafetyAnalyzer Safety(Resolver);
    p05::AffineAnalyzer Affine(Context, Collector.getLoops());
    p05::ScalarAnalyzer Scalars(Context, p05::fpReductionsFromFlags());
    p05::SummaryAnalyzer Summaries(Affine);
    p05::AliasAnalyzer Alias(Context, p05::wholeProgramFromFlags());
    if (p05::aliasModeFromFlags() == p05::AliasMode::Check)
      Safety.setAliasAnalyzer(&Alias);
    const bool UseSummaries =
        p05::ipaModeFromFlags() == p05::IpaMode::Summaries;
    p05::ProfitabilityAnalyzer Profitability(Resolver, Context, Machine,
                                             PolicyMode);
    const bool RangeMaps = p05::mapModeFromFlags() == p05::MapMode::Ranges;
    p05::RegionPlanner Regions(Context, Collector.getLoops());
    if (p05::aliasModeFromFlags() == p05::AliasMode::Check)
      Regions.setAliasAnalyzer(&Alias);
    if (RangeMaps)
      Profitability.setLoops(Collector.getLoops());

    Rewriter Rewrite(Context.getSourceManager(), Context.getLangOpts());
    p05::OmpRewriter OmpCodegen(Rewrite, Resolver, Context);

    const std::vector<p05::LoopInfo> &Loops = Collector.getLoops();
    // Phase 2.5: loops imported from another input are analysed there.
    const size_t Own = llvm::count_if(
        Loops, [](const p05::LoopInfo &LI) { return !LI.Foreign; });
    llvm::outs() << "Analyzed " << Own << " loop(s).\n";
    if (!Imports.Imported.empty()) {
      llvm::outs() << "cross-file : imported ";
      for (size_t I = 0; I < Imports.Imported.size(); ++I)
        llvm::outs() << (I ? ", " : "") << Imports.Imported[I];
      llvm::outs() << "\n";
    }
    if (CTU.Rerun && CTU.Dropped.count(InputFile))
      llvm::outs() << "cross-file : nothing imported: "
                   << CTU.Dropped[InputFile] << "\n";
    // Day 21: only printed for a non-default policy, so every -policy=gated
    // (and every pre-Day-21 invocation, which had no -policy at all) run's
    // report is byte-identical to yesterday's -- see NOTES.md's Day 21
    // entry and the regression sweep it's checked against.
    if (PolicyMode == p05::Policy::Naive)
      llvm::outs() << (p05::naiveHostThreadsFromFlags()
                           ? "policy: naive (offload every SAFE loop, host "
                             "threads where the GPU is declined; cost model "
                             "computed but not consulted)\n"
                           : "policy: naive (offload every SAFE loop; cost "
                             "model computed but not consulted)\n");
    if (!Machine.Source.empty())
      llvm::outs() << "machine: " << Machine.Name << " (" << Machine.Source
                   << ")\n";
    llvm::outs() << "\n";
    // Every loop's accesses and safety first: whether a loop can collapse
    // with its child depends on the child's verdict (Phase 2.1).
    std::vector<p05::LoopAccesses> AllAccesses;
    std::vector<p05::LoopSafety> AllSafety;
    for (const p05::LoopInfo &LI : Loops) {
      if (LI.Foreign) {
        p05::LoopSafety Skip;
        Skip.Verdict = p05::SafetyVerdict::Unknown;
        AllAccesses.emplace_back();
        AllSafety.push_back(std::move(Skip));
        continue;
      }
      p05::LoopAccesses Accesses = Affine.analyzeLoop(&LI - Loops.data());
      p05::CallEffects CallFx;
      if (UseSummaries)
        CallFx = Summaries.composeCalls(Accesses);
      if (p05::fieldBasesFromFlags())
        p05::invalidateFieldPaths(Accesses, Context, UseSummaries);
      if (p05::sizeBoundsFromFlags())
        Alias.assignExtents(Alias.enclosingFunction(LI.Loop), Accesses);
      p05::LoopSafety S = Safety.analyzeLoop(
          LI, Accesses, Scalars.analyzeLoop(LI),
          UseSummaries ? &CallFx : nullptr);
      // Phase 2.5: not SAFE as it stands, but maybe with the inner ranges
      // an inspector before the loop can confirm (BoundAssumption).
      if (S.Verdict != p05::SafetyVerdict::Safe &&
          !Accesses.Assumptions.empty() &&
          p05::aliasModeFromFlags() == p05::AliasMode::Check) {
        p05::LoopAccesses With = Accesses;
        With.Assumed = true;
        for (const p05::BoundAssumption &BA : With.Assumptions)
          With.Ranges[BA.IV] = BA.Range;
        p05::LoopSafety S2 = Safety.analyzeLoop(
            LI, With, Scalars.analyzeLoop(LI),
            UseSummaries ? &CallFx : nullptr);
        std::string Why;
        if (S2.Verdict == p05::SafetyVerdict::Safe)
          if (std::optional<std::string> Check = Alias.boundChecks(
                  Alias.enclosingFunction(LI.Loop), LI.Loop->getBeginLoc(),
                  With, Why)) {
            S2.AliasGuard =
                *Check + (S2.AliasGuard.empty() ? "" : " && " + S2.AliasGuard);
            // Each inspector call reads one element per iteration.
            size_t Calls = 0;
            for (size_t At = S2.AliasGuard.find("p05_");
                 At != std::string::npos;
                 At = S2.AliasGuard.find("p05_", At + 1))
              ++Calls;
            S2.InspectBytesPerIter =
                static_cast<double>(Calls) *
                static_cast<double>(
                    Context
                        .getTypeSizeInChars(
                            With.Assumptions.front().Bound->getType())
                        .getQuantity());
            // Phase 3.2 (-box-work): the inner loops' average trips, for
            // the cost model; each sum reads the bound once more.
            if (p05::boxWorkFromFlags())
              for (p05::BoundAssumption &BA : With.Assumptions) {
                std::string MeanWhy;
                if (std::optional<std::string> Mean = Alias.boundMeanTrips(
                        Alias.enclosingFunction(LI.Loop),
                        LI.Loop->getBeginLoc(), With, BA, MeanWhy)) {
                  BA.MeanTrips = *Mean;
                  S2.InspectBytesPerIter += static_cast<double>(
                      Context.getTypeSizeInChars(BA.Bound->getType())
                          .getQuantity());
                }
              }
            for (const p05::BoundAssumption &BA : With.Assumptions)
              S2.AliasNotes.push_back(
                  "'" + BA.IV->getNameAsString() + "' stays below " +
                  (BA.Range.Lo->isConstant()
                       ? std::to_string(BA.Range.Hi->Const + 1)
                       : "its start + " +
                             std::to_string(BA.Range.Hi->Const -
                                            BA.Range.Lo->Const + 1)) +
                  ": its loop's bound checked at run time");
            S = std::move(S2);
            Accesses = std::move(With);
          }
      }
      // Phase 3.2 (-box-work): a loop SAFE without its assumptions still
      // has its inner loops priced by their trips, when the sum may read
      // the bounds before the loop (the conditions an inspector needs).
      if (S.Verdict == p05::SafetyVerdict::Safe && !Accesses.Assumed &&
          p05::boxWorkFromFlags())
        for (p05::BoundAssumption &BA : Accesses.Assumptions) {
          std::string MeanWhy;
          if (std::optional<std::string> Mean = Alias.boundMeanTrips(
                  Alias.enclosingFunction(LI.Loop), LI.Loop->getBeginLoc(),
                  Accesses, BA, MeanWhy)) {
            BA.MeanTrips = *Mean;
            S.InspectBytesPerIter += static_cast<double>(
                Context.getTypeSizeInChars(BA.Bound->getType()).getQuantity());
          }
        }
      AllSafety.push_back(std::move(S));
      AllAccesses.push_back(std::move(Accesses));
    }
    if (RangeMaps)
      p05::markCollapsible(Loops, AllAccesses, AllSafety);

    // Then every loop's sections and verdict: hoisting (Phase 2.2) decides
    // across loops, and may change the verdicts of the loops it keeps data
    // on the device for.
    std::vector<std::optional<p05::RegionPlan>> AllPlans;
    std::vector<p05::ProfitabilityVerdict> AllVerdicts;
    for (const p05::LoopInfo &LI : Loops) {
      const size_t K = &LI - Loops.data();
      std::optional<p05::RegionPlan> Plan;
      if (RangeMaps)
        Plan = Regions.plan(LI, AllAccesses[K],
                            Alias.enclosingFunction(LI.Loop));
      AllVerdicts.push_back(Profitability.analyzeLoop(LI, AllSafety[K],
                                                      Plan ? &*Plan : nullptr));
      AllPlans.push_back(std::move(Plan));
    }
    // Phase 2.3: once-per-process startup costs, split across the
    // constructs that pay them (before hoisting, which prices with them).
    p05::declineNestedConstructs(Profitability, Context, Resolver, Loops,
                                 AllSafety, AllPlans, AllVerdicts);
    const std::string Startup =
        p05::chargeStartup(Profitability, Machine, Context, Resolver, Loops,
                           AllSafety, AllPlans, AllVerdicts);
    // Startup charges can move targets: check nesting again.
    p05::declineNestedConstructs(Profitability, Context, Resolver, Loops,
                                 AllSafety, AllPlans, AllVerdicts);
    std::vector<p05::DataRegion> Hoisted;
    if (RangeMaps && p05::hoistModeFromFlags() == p05::HoistMode::On) {
      p05::HoistPlanner Hoist(
          Context, Loops, Resolver, Safety,
          p05::aliasModeFromFlags() == p05::AliasMode::Check ? &Alias
                                                             : nullptr,
          Profitability, PolicyMode);
      Hoisted = Hoist.plan(AllSafety, AllPlans, AllVerdicts);
    }

    if (!Startup.empty())
      llvm::outs() << Startup << "\n\n";
    // Phase 2.5: -reasons appends one record per loop (JSON Lines), so
    // several inputs or runs can share a file.
    std::unique_ptr<llvm::raw_fd_ostream> Records;
    if (!p05::reasonsPathFromFlags().empty()) {
      std::error_code EC;
      Records = std::make_unique<llvm::raw_fd_ostream>(
          p05::reasonsPathFromFlags(), EC, llvm::sys::fs::OF_Append);
      if (EC) {
        llvm::errs() << "p05tool: cannot open "
                     << p05::reasonsPathFromFlags() << ": " << EC.message()
                     << "\n";
        Records.reset();
      }
    }
    for (const p05::LoopInfo &LI : Loops) {
      const size_t K = &LI - Loops.data();
      if (LI.Foreign)
        continue;
      p05::printLoopReport(llvm::outs(), LI, Loops);
      p05::printCallChains(llvm::outs(), LI, Resolver);
      p05::printAccessReport(llvm::outs(), AllAccesses[K]);
      p05::printSafetyReport(llvm::outs(), AllSafety[K]);
      p05::printProfitabilityReport(llvm::outs(), AllVerdicts[K]);
      if (Records) {
        // The real file and line, not a #line directive's: hint edits are
        // offsets into the real file, and check_hints.py matches the two.
        const SourceManager &SM = Context.getSourceManager();
        const SourceLocation L = SM.getExpansionLoc(LI.Loop->getBeginLoc());
        const FunctionDecl *F = Alias.enclosingFunction(LI.Loop);
        p05::LoopRecord R;
        R.File = L.isValid() ? SM.getFilename(L).str() : InputFile;
        R.Line = L.isValid() ? SM.getExpansionLineNumber(L) : 0;
        R.Col = L.isValid() ? SM.getExpansionColumnNumber(L) : 0;
        R.Function = F ? F->getNameAsString() : "";
        R.Safety = p05::toString(AllSafety[K].Verdict).str();
        R.Target = p05::toString(AllVerdicts[K].Target).str();
        R.Reasons = &AllSafety[K].Reasons;
        p05::writeRecord(*Records, R);
      }

      if (RewriteFlag)
        OmpCodegen.rewriteLoop(LI, AllVerdicts[K]);
    }

    if (!RewriteFlag)
      return;
    OmpCodegen.emitRegions(Hoisted);
    OmpCodegen.finalize();
    p05::printRewriteReport(llvm::outs(), OmpCodegen.summary());

    const llvm::RewriteBuffer *Buffer = Rewrite.getRewriteBufferFor(
        Context.getSourceManager().getMainFileID());
    if (!Buffer) {
      llvm::outs() << "rewrite: nothing annotated, no output file written\n";
      return;
    }
    std::string OutPath = rewriteOutputPath(InputFile);
    std::error_code EC;
    llvm::raw_fd_ostream Out(OutPath, EC, llvm::sys::fs::OF_None);
    if (EC) {
      llvm::errs() << "rewrite: failed to write " << OutPath << ": "
                  << EC.message() << "\n";
      return;
    }
    Buffer->write(Out);
    llvm::outs() << "rewrite: wrote " << OutPath << "\n";
  }

private:
  p05::MachineModel Machine;
  p05::Policy PolicyMode;
  std::string InputFile;
  FileManager &Files;
  CrossTUState &CTU;
};

class LoopAnalysisAction : public ASTFrontendAction {
public:
  LoopAnalysisAction(p05::MachineModel Machine, p05::Policy PolicyMode,
                     CrossTUState &CTU)
      : Machine(Machine), PolicyMode(PolicyMode), CTU(CTU) {}

  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI,
                                                 StringRef File) override {
    return std::make_unique<LoopAnalysisConsumer>(
        Machine, PolicyMode, File.str(), CI.getFileManager(), CTU);
  }

private:
  p05::MachineModel Machine;
  p05::Policy PolicyMode;
  CrossTUState &CTU;
};

/// Factory binding the MachineModel (read from cl::opt flags once, after
/// CommonOptionsParser has parsed argv) into every LoopAnalysisAction the
/// tool creates — one per input file.
class LoopAnalysisActionFactory : public FrontendActionFactory {
public:
  LoopAnalysisActionFactory(p05::MachineModel Machine, p05::Policy PolicyMode,
                            CrossTUState &CTU)
      : Machine(Machine), PolicyMode(PolicyMode), CTU(CTU) {}

  std::unique_ptr<FrontendAction> create() override {
    return std::make_unique<LoopAnalysisAction>(Machine, PolicyMode, CTU);
  }

private:
  p05::MachineModel Machine;
  p05::Policy PolicyMode;
  CrossTUState &CTU;
};

} // namespace

int main(int argc, const char **argv) {
  // All of this tool's own flags — -rewrite, -o, and every MachineModel
  // override — are registered against p05::optionCategory(). Passing that
  // same category here, rather than a second tool-local one, is what keeps
  // them visible in --help at all: CommonOptionsParser hides every cl::opt
  // not in the category it's given, so a second category would silently
  // bury both today's new flags and Days 11-13's nine machine-model
  // overrides — the ones the profitability model's own header comment calls
  // "the honest mitigation" for its parameters not being measured.
  auto ExpectedParser =
      CommonOptionsParser::create(argc, argv, p05::optionCategory());
  if (!ExpectedParser) {
    llvm::errs() << ExpectedParser.takeError();
    return 1;
  }
  CommonOptionsParser &OptionsParser = ExpectedParser.get();
  std::vector<std::string> Sources = OptionsParser.getSourcePathList();

  if (!RewriteOutputPath.empty() && Sources.size() > 1) {
    llvm::errs() << "p05tool: -o names a single file and cannot be used "
                    "with more than one input; drop -o and let each file "
                    "get its own <name>.omp.c, or run one input at a time\n";
    return 1;
  }

  ClangTool Tool(OptionsParser.getCompilations(), Sources);

  llvm::Expected<p05::MachineModel> Machine = p05::machineModelFromFlags();
  if (!Machine) {
    llvm::errs() << "p05tool: " << llvm::toString(Machine.takeError()) << "\n";
    return 1;
  }
  // Phase 2.5: with several inputs, each gets the others' definitions.
  CrossTUState CTU;
  p05::CrossTUIndex Index;
  // -whole-program needs it too: callers in the other inputs.
  if ((p05::crossTUFromFlags() || p05::wholeProgramFromFlags()) &&
      Sources.size() > 1) {
    Index.build(Tool);
    CTU.Index = &Index;
    // Phase 3.2 (-field-allocs): every input's assignments to pointer
    // fields, before any loop is analysed.
    if (p05::wholeProgramFromFlags() && p05::fieldAllocsFromFlags()) {
      Index.forEachUnit([](clang::ASTContext *Ctx) {
        if (Ctx)
          p05::scanFieldAllocs(*Ctx);
        else
          p05::markFieldAllocsBroken();
      });
      p05::finishFieldAllocs();
    }
  }
  LoopAnalysisActionFactory Factory(*Machine, p05::policyFromFlags(), CTU);
  int Status = Tool.run(&Factory);
  if (CTU.Dropped.empty())
    return Status;
  std::vector<std::string> Again;
  for (const auto &[File, Why] : CTU.Dropped)
    Again.push_back(File);
  CTU.Rerun = true;
  ClangTool Retry(OptionsParser.getCompilations(), Again);
  return std::max(Status, Retry.run(&Factory));
}
