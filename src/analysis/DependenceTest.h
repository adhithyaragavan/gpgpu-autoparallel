// DependenceTest — Phase 1.3: can two different iterations of a loop touch
// the same array element, with at least one of them writing it?
//
// Input is AffineAccess's per-loop access list. For every pair of accesses to
// the same base where at least one writes (each writing access is also paired
// with itself), the subscripts of the two accesses are equated dimension by
// dimension, with the analyzed loop's variable as two different unknowns i1
// != i2, each inner loop's variable as two independent unknowns, and
// symbols / enclosing loops' variables shared (they are fixed while the loop
// runs). The pair is independent if, in either iteration order (i1 < i2 or
// i1 > i2), some dimension has no solution. Tests, cheapest first:
//
//   ZIV      no loop variable in the dimension: the two sides are fixed and
//            must be provably different.
//   GCD      the gcd of all coefficients must divide the constant term.
//   Strong   a*i + c1 vs a*i + c2 (no inner variables): an exact iteration
//   SIV      distance (c2 - c1) / a, which must be a nonzero multiple of the
//            step and smaller than the iteration span.
//   Banerjee the extreme values of the equation's left-hand side over the
//            variables' ranges must straddle zero. Ranges are affine in
//            symbols (`0 <= i <= n - 1`), and the sign of a symbolic extreme
//            is decided using the fact that the loop has at least two
//            iterations (so `a[i]` vs `a[i + n]` with `i < n` is independent).
//
// Outcome per pair, and for the loop as the worst over its pairs:
//   Independent  proven by one of the tests above;
//   Dependent    proven to exist (an exact distance, or the same element on
//                every iteration): the loop is UNSAFE;
//   Unknown      neither proven nor disproven (non-affine subscripts, unknown
//                bases, symbolic terms that don't cancel, ...): UNKNOWN.
//
// Assumptions inherited from AffineAccess (no signed overflow, strict
// aliasing). Accesses through two DIFFERENTLY NAMED bases are not compared
// element by element: whether the two objects can overlap at all is asked of
// an AliasOracle (Phase 1.6, AliasAnalysis.h), and each pair it cannot prove
// disjoint is returned in AliasPairs for a run-time check. With no oracle
// (-alias=assume, the pre-1.6 ablation) differently named bases are assumed
// never to overlap. Ranges
// treat every integer in [Lo, Hi] as a possible value, ignoring the step,
// which only adds solutions, so it is sound for proving independence.

#ifndef P05_ANALYSIS_DEPENDENCETEST_H
#define P05_ANALYSIS_DEPENDENCETEST_H

#include "analysis/AffineAccess.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace p05 {

enum class DepOutcome { Independent, Unknown, Dependent };

/// Why two differently named bases cannot overlap, or that they might.
enum class AliasProof {
  Distinct,  ///< two different objects (named arrays, locals, globals)
  Types,     ///< incompatible element types (strict aliasing)
  Restrict,  ///< a `restrict` pointer parameter
  Callers,   ///< every call of the function passes disjoint objects
  Lifetime,  ///< Phase 3.2: an object created inside each iteration vs a
             ///< field path loaded from memory the loop doesn't change
  Allocation, ///< Phase 3.2 (-field-allocs): pointer fields that only hold
               ///< allocations of their own (FieldAllocs.h)
  Unproven,  ///< may overlap: needs a run-time check
};

llvm::StringRef toString(AliasProof P);

using AliasOracle =
    std::function<AliasProof(const clang::ValueDecl *, const clang::ValueDecl *)>;

/// Two differently named bases, at least one written in the loop, that the
/// oracle had to answer for (anything but Distinct).
struct AliasPair {
  const clang::ValueDecl *A = nullptr, *B = nullptr;
  AliasProof Proof = AliasProof::Unproven;
};

struct LoopDependence {
  /// Worst outcome over all pairs (Independent when there are none).
  DepOutcome Outcome = DepOutcome::Independent;
  /// One line per Dependent / Unknown pair (or unanalyzable access).
  std::vector<Reason> Reasons;

  unsigned PairsTested = 0;
  unsigned IndependentByZIV = 0, IndependentByGCD = 0, IndependentBySIV = 0,
           IndependentByBanerjee = 0;
  /// Phase 2.5: pairs with a non-affine access whose ranges (accessBounds)
  /// don't meet in some dimension.
  unsigned IndependentByRange = 0;
  /// Phase 2.5: pairs whose accesses touch objects of scalar types C's
  /// strict-aliasing rule keeps apart (`s->n` vs `a[i]` of doubles), on any
  /// bases (-field-bases).
  unsigned IndependentByType = 0;
  /// Pairs skipped because their base is declared inside the loop (private
  /// to each iteration).
  unsigned PrivatePairsSkipped = 0;
  /// Phase 3.2: reads of unnamed memory accepted because the loop writes
  /// only objects created inside each iteration (FreshWritesOnly).
  unsigned FreshUnknownReads = 0;
  /// Phase 3.2 (-typed-reads): reads of unnamed memory accepted because no
  /// write in the loop has a type that may alias theirs.
  unsigned TypedUnknownReads = 0;

  /// The loop runs at most one iteration (constant span smaller than the
  /// step), so no dependence can be carried.
  bool SingleIteration = false;

  /// Every access is a 1-D subscript that is exactly the loop's own variable
  /// on a named, non-substituted base declared outside the loop: the only
  /// shape today's `map(... [0:bound])` clauses size correctly. False means
  /// GPU offload must be declined until map regions are computed from the
  /// affine ranges (Phase 2.1); CPU threading needs no maps.
  bool GpuMappable = true;

  /// Phase 1.6: pairs of bases whose disjointness is proven (not Distinct)
  /// or not (Unproven), in order of first appearance.
  std::vector<AliasPair> AliasPairs;
};

/// RootStep: the analyzed loop's step (LoopInfo::Step), used to reject
/// distances that are not a multiple of it.
/// Alias: null assumes differently named bases never overlap (pre-1.6).
/// FreshWritesOnly (Phase 3.2, -iter-locals): the caller vouches that the
/// loop writes no memory outside A.Accesses but its own non-address-taken
/// scalars (callees write no globals, their pointer writes are composed into
/// A, the root variable's address isn't taken). Then, when every write in A
/// is to an object created inside the iteration, a read of memory the
/// analysis can't name can't meet another iteration's write: no pointer
/// formed outside an iteration reaches an object created in it, and the
/// objects of other iterations are not alive when it runs.
/// TypesApart (Phase 3.2, -typed-reads; needs FreshWritesOnly): may a
/// write and a read of these types touch the same memory? Strict aliasing:
/// a read of unnamed memory whose type no write in A may alias can't see
/// another iteration's write.
using TypesApartFn =
    std::function<bool(const ArrayAccess &Write, const ArrayAccess &Read)>;
LoopDependence testLoopDependences(const LoopAccesses &A, int64_t RootStep,
                                   const AliasOracle *Alias = nullptr,
                                   bool FreshWritesOnly = false,
                                   const TypesApartFn *TypesApart = nullptr);

/// -typed-reads (Phase 3.2, default on).
bool typedReadsFromFlags();

/// Phase 3.2: V is an object (not a pointer) with automatic storage declared
/// inside the analyzed loop: each iteration has its own.
bool freshObject(const clang::ValueDecl *V, const LoopAccesses &A);

/// -iter-locals (Phase 3.2, default on).
bool iterLocalsFromFlags();

/// Smallest and largest value S takes while the analyzed loop runs, with the
/// loop's own and inner loops' variables at the ends of their ranges, in
/// terms fixed while it runs (symbols, enclosing loops' variables). False
/// when a needed range is unknown. Widen=false: only ranges usableRange has
/// (no -tri-ranges/-sibling-ranges widening), for tight bounds.
bool subscriptBounds(const AffineExpr &S, const LoopAccesses &A,
                     AffineExpr &Lo, AffineExpr &Hi, bool Widen = true);

/// Phase 2.5: a range containing every value V takes while the analyzed
/// loop runs (DependenceTest.cpp); never Exact unless usableRange's.
IVRange boundingRange(const LoopAccesses &A, const clang::VarDecl *V,
                      unsigned Depth = 0);

/// Phase 2.5: smallest and largest value of a non-affine subscript's
/// ValueBound while the analyzed loop runs (affine leaves through
/// subscriptBounds). False when some part has no bound.
bool valueBounds(const ValueBound &V, const LoopAccesses &A, AffineExpr &Lo,
                 AffineExpr &Hi);

/// Phase 2.5: the dimensions accessBounds answers for: an affine access's
/// subscripts, otherwise ArrayAccess::Rank.
size_t accessRank(const ArrayAccess &X);

/// Phase 2.5: bounds on dimension Dim of X's subscript while the analyzed
/// loop runs: subscriptBounds for an affine access, valueBounds for a
/// bounded non-affine one, and only when those give none, [0, extent - 1]
/// from a declared extent (never for `&a[k]`, which may point one past the
/// end, or a delinearized access, whose dimensions aren't the declared ones).
bool accessBounds(const ArrayAccess &X, size_t Dim, const LoopAccesses &A,
                  AffineExpr &Lo, AffineExpr &Hi);

/// One summary line, e.g. "4 pair(s): 4 independent (2 SIV, 1 GCD, 1
/// Banerjee)".
std::string dependenceSummary(const LoopDependence &D);

} // namespace p05

#endif // P05_ANALYSIS_DEPENDENCETEST_H
