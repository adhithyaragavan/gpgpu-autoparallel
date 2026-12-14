// DataRegions — Phase 2.1: map() sections from the subscripts' ranges.
//
// Until Phase 2.0 every GPU loop mapped `base[0:bound]`, right only when each
// access is exactly `base[i]` (Phase 1.3 kept every other loop off the GPU),
// and wrong for a descending loop (priced and mapped as [0:0]). A write-only
// array was mapped `from` even when the loop writes only some of its elements
// (`if (c[i]) y[i] = v`), which copies uninitialized device memory over the
// unwritten ones.
//
// Here each base the loop (or a callee, through Phase 1.5's composed
// accesses) touches gets the section its subscripts can reach: the smallest
// and largest index over the loop's and inner loops' ranges (DependenceTest's
// subscriptBounds), along the outermost dimension. Mapping copies every
// element of the section, so each must be memory the program owns:
//
//   Object   an array declared with constant extents (global, static or
//            local): the section is clamped to [0, extent).
//   Pointer  anything else (pointer parameters, pointers to rows): the ends
//            of the section must be elements the loop surely touches. Only
//            exact accesses define them: ones that run on every iteration
//            (no if, ?:, &&/||, switch or while on the way; no break,
//            continue, goto or non-final return in any loop or callee around
//            them) with every loop variable in their subscript stepping by
//            +-1 (IVRange::Exact). Any other access must lie, by a constant
//            offset, inside what the exact ones span. Both ends are reached
//            only if every loop involved runs at least once, and the lowest
//            index must not be negative: those conditions go into MapGuard,
//            which joins the GPU pragma's if(target:) (false runs the region
//            on the host, where nothing is copied).
//
// Shapes: a pointer subscripted once maps p[lo:len]; a delinearized pointer
// (`a[i*n + j]`) maps the linear range, all of its accesses exact; an array or
// a pointer to arrays (`double m[N][M]`, a parameter `double a[][M]`) maps
// whole rows, m[lo:len][0:M], relying on C's rule that each subscript stays
// inside its own dimension.
//
// Direction: `to` if only read, `from` only if never read and one exact
// write covers every element of the section (a single loop variable with
// coefficient +-1 in the outer subscript, each inner subscript running over
// its whole row), else `tofrom`.
//
// -maps=bound keeps the pre-2.1 regions and pricing (ablation baseline).

#ifndef P05_ANALYSIS_DATAREGIONS_H
#define P05_ANALYSIS_DATAREGIONS_H

#include "analysis/AffineAccess.h"
#include "analysis/AliasAnalysis.h"
#include "analysis/LoopInfo.h"

#include "clang/AST/ASTContext.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p05 {

enum class MapMode { Ranges, Bound };
MapMode mapModeFromFlags();
/// Phase 3: price inner loops of unknown trip count by their ranges.
bool symbolicTripsFromFlags();
/// Phase 4: price loops inside callees by their ranges at each call.
bool calleeTripsFromFlags();
/// Phase 3.2: -gpu-alias-checks (defined in Profitability.cpp).
bool gpuAliasChecksFromFlags();

/// One array or pointer the loop touches, with everything codegen needs to
/// emit a map clause for it.
///
/// Built by the profitability pass's region walk (-maps=bound) or by
/// RegionPlanner (-maps=ranges): the model has to know the data volume
/// anyway, and the volume and the map clause are the same fact asked two
/// ways.
struct ArrayRegion {
  const clang::ValueDecl *Base = nullptr;
  bool Read = false;
  bool Written = false;

  /// Size of one unit of the mapped section's outermost dimension: an
  /// element for a 1-D or linearized section, a whole row for m[lo:len][0:M].
  uint64_t ElemBytes = 0;

  /// -maps=bound: length of the mapped section, as source text: "65536",
  /// "n". Always starting from index 0.
  std::string ExtentText;

  /// -maps=ranges: the whole list item, e.g. "a[1:n]", "m[0:n][0:512]".
  std::string SectionText;
  /// -maps=ranges: units mapped, when that is a constant.
  std::optional<int64_t> ConstUnits;
  /// -maps=ranges: `from` was proven (a write covers the whole section).
  bool WriteCovers = false;
  /// -maps=ranges, for hulls of several sections (Phase 2.2): the first and
  /// last unit of the outermost dimension (or linear index) as text, the
  /// inner dimensions' "[0:M]..." suffix, and an Object's outer extent.
  std::string StartText, LastText, LenText, Suffix;
  std::optional<int64_t> ObjectExtent;
  /// The same ends as affine expressions, when each is a single one.
  std::optional<AffineExpr> StartE, LastE;

  /// The OpenMP map kind this region implies: "to", "from", or "tofrom".
  llvm::StringRef mapKind() const {
    if (!SectionText.empty())
      return !Written ? "to" : (!Read && WriteCovers) ? "from" : "tofrom";
    if (Read && Written)
      return "tofrom";
    return Written ? "from" : "to";
  }

  /// The map() list item: SectionText, or base[0:ExtentText].
  std::string listItem() const;
};

/// Phase 3: an inner loop's trip count when it isn't a constant: the C
/// text of its range's length (`(double)(nk)`), times Scale (1/|step|).
/// Only for the cost model: an estimate, evaluated once before the loop.
struct TripFactor {
  std::string Text;
  double Scale = 1.0;
};

struct RegionPlan {
  /// Phase 3 (-symbolic-trips): inner loops of unknown trip count whose
  /// range's length can be written before the loop, and the names that
  /// text uses (a guard built from them must see them unchanged).
  llvm::DenseMap<const clang::ForStmt *, TripFactor> InnerTrips;
  std::vector<const clang::ValueDecl *> WorkNames;
  /// Phase 4 (-callee-trips): loops inside the callees of a call in the
  /// loop (keyed by that call, the outermost one in the loop's own body),
  /// whose length is known in the loop's terms through the call's
  /// arguments: `dot(a, b, n)` with `for (k = 0; k < m; k++)` runs n times.
  /// A text needs -symbolic-trips and its names are in CallWorkNames
  /// (apart from WorkNames: a hoisted region that can't name them drops
  /// only these texts, not the inner loops' trips).
  llvm::DenseMap<std::pair<const clang::CallExpr *, const clang::ForStmt *>,
                 TripFactor>
      CallTrips;
  /// The calls CallTrips has a loop for.
  llvm::DenseSet<const clang::CallExpr *> CallTripCalls;
  std::vector<const clang::ValueDecl *> CallWorkNames;
  /// Phase 3.2 (-box-work): some InnerTrips text sums a table at run time
  /// (BoundAssumption::MeanTrips): never part of a hoisted region's
  /// condition, which is re-evaluated while the region holds data.
  bool InspectedWork = false;
  /// Every base got a section.
  bool Mappable = true;
  /// Why not, one line per base that didn't.
  std::vector<std::string> Why;
  /// Phase 2.5: some base is a field path (never mapped); Regions is then
  /// incomplete, and profitability counts the loop's bytes itself.
  bool HasPath = false;
  std::vector<ArrayRegion> Regions;
  /// Conditions the sections need at run time ("n >= 1", ...), joined with
  /// &&; empty when none. A safety condition: kept under every policy.
  std::string MapGuard;
  /// Every declaration the sections and MapGuard name (bases included):
  /// what must stay unchanged for them to mean the same thing elsewhere.
  std::vector<const clang::ValueDecl *> Names;
  /// Phase 3.2: one test per pair of sections that may overlap (bases not
  /// proven apart statically), each true when the two are apart. The map()
  /// clauses are only valid when all hold: the GPU loop runs behind them
  /// (ProfitabilityVerdict::BranchCheck), and never in a target data region.
  std::vector<std::string> SectionApart;
  /// Phase 3.2 (-strided): the accesses (ArrayAccess::E) whose address
  /// moves a page or more per iteration of the innermost loop around them,
  /// over a long run (gemm's B[k][j] under k): the cost model prices each
  /// execution at the machine's measured column-walk cost. Empty without a
  /// plan (-maps=bound).
  llvm::DenseSet<const clang::Expr *> Strided;
  /// Phase 3.2: for each of Strided, the rows its walk covers -- the
  /// innermost loop's constant trip count, else the declared extent of the
  /// dimension it walks (over the coefficient); -1 when neither is known.
  /// A column-length table in the -machine file prices by it.
  llvm::DenseMap<const clang::Expr *, double> StridedRows;
  /// Phase 3.2: those of Strided whose column the loop's own counter picks
  /// (another dimension's subscript mentions it, and the walk is an inner
  /// loop's): when the loop runs on threads, each walks its own columns
  /// (adi's u[j][i] under i), priced by the machine's own-column table.
  llvm::DenseSet<const clang::Expr *> StridedOwn;
};

/// Phase 3.2: is -strided on (the default)?
bool stridedFromFlags();

/// Phase 2.2: one section covering every section in Regs (all of one base,
/// from loops that map it with the same shape): an Object whole, a pointer
/// from the lowest first unit to the highest last one. Every unit in
/// between belongs to the same object as the ends, each of which a loop
/// touches when its map guard holds. Empty, with Why, on a shape mismatch.
struct Section {
  std::string Base, Start, Len, Suffix;
  bool empty() const { return Base.empty(); }
  std::string text() const { return Base + "[" + Start + ":" + Len + "]" + Suffix; }
};
Section hullSection(const std::vector<const ArrayRegion *> &Regs,
                    std::string &Why);

class RegionPlanner {
public:
  RegionPlanner(clang::ASTContext &Ctx, const std::vector<LoopInfo> &Loops);

  /// Bases that are only read must also be proven apart (null: -alias=
  /// assume, where differently named bases are assumed apart anyway).
  void setAliasAnalyzer(AliasAnalyzer *A) { Alias = A; }

  /// Sections for loop LI, from its accesses A (composed with callees'),
  /// with names written just before the loop in F.
  RegionPlan plan(const LoopInfo &LI, const LoopAccesses &A,
                  const clang::FunctionDecl *F);

  /// Phase 3.2: RegionPlan::Strided and StridedRows for A, into P.
  void stridedAccesses(const LoopAccesses &A, RegionPlan &P) const;

private:
  clang::ASTContext &Ctx;
  const std::vector<LoopInfo> &Loops;
  AliasAnalyzer *Alias = nullptr;
  llvm::DenseMap<const clang::ForStmt *, const LoopInfo *> LoopOf;
};

} // namespace p05

#endif // P05_ANALYSIS_DATAREGIONS_H
