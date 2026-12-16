// AffineAccess — Phase 1.2: every array/pointer access in a loop's body,
// with each subscript expressed as an affine function of the loop nest's
// induction variables, or marked non-affine with a reason.
//
// This is the input Phase 1.3's dependence tests consume. It replaces the
// hackathon rule "every subscript must be exactly the induction variable"
// (SafetyAnalysis.cpp's BodyDependenceVisitor) with a representation that can
// say *how* a subscript depends on each loop: `m[i][j]`, `a[i - 1]`,
// `a[i * n + j]`. On its own it makes no verdict: a non-affine subscript here
// means "the dependence tests cannot reason about this access", which 1.3
// turns into UNKNOWN, never SAFE.
//
// What counts as affine:
//   subscript = sum(c_k * IV_k) + sum(d_s * symbol_s) + const
// with integer c_k, d_s, const. IV_k are the induction variables of the
// recognized loops enclosing the access (LoopInfo::NestIVs). A symbol is any
// other integer variable that provably does not change while the analyzed
// loop runs (see isInvariantIn below). Products of an IV and a symbol (the
// `i * n` in a linearized 2D access) are only accepted through
// delinearization, which turns `a[i * n + j]` into the 2D access `a[i][j]`
// when the inner index provably stays in [0, n).
//
// The rule everything rests on: a variable is an induction variable at an
// access only if a recognized loop enclosing that access binds it AND nothing
// writes it except that loop's own header; a symbol only if nothing in the
// loop can write it at all (by name, through a pointer of an aliasing type, or
// through a call when it is global or address-taken). Every write is recorded
// with its exact statement, so "an inner loop's j++" is legitimate inside that
// inner loop and a write everywhere else. If the analyzed loop's own variable
// (or an enclosing loop's) is written inside it, every access is non-affine:
// the iteration space itself is unknown.
//
// Assumptions and limits (the first two can make a form wrong if violated;
// the rest only lose precision):
//   - Signed integer overflow in subscript arithmetic does not happen, and
//     unsigned arithmetic does not wrap past its range (same assumption as
//     LoopInfo's trip counts). NOT assumed away, because they are explicit:
//     narrowing or sign-changing casts, unsigned constants that encode a
//     negative offset (`u + -1`), and negating an unsigned value. Those make a
//     subscript non-affine.
//   - Pointer substitution never crosses a conversion that changes the
//     element type (a `void *` round-trip, GNU `void *` arithmetic).
//   - C's strict-aliasing rule holds: a write through `long *` cannot change
//     an `int` symbol. Code compiled with -fno-strict-aliasing violates this.
//   - A local is forward-substituted only if it is non-static, declared in the
//     analyzed loop with an initializer, and never written again or
//     address-taken; likewise a pointer declared in the loop as `P + e`,
//     `P - e` or `&P[e]` is replaced by P with the offset folded in.
//   - Only the delinearization pattern `X * N + j + c` is recognized (c
//     constant, possibly peeled from outside), with j a clean induction
//     variable whose whole range shifted by c provably stays in [0, N - 1]
//     and N fixed for as long as j's loop runs. Each delinearized access
//     records its row lengths; accesses with different ones are different
//     shapes.
//   - Subscripts stay inside the object's declared bounds (ISO C: `m[i][j+1]`
//     past the end of a row is undefined behaviour, and is treated as if it
//     can't reach the next row).
//   - A local pointer set outside the loop is replaced by what it points
//     into when it is initialized once with a constant offset; otherwise it is
//     marked BaseMayAlias. Parameters and globals keep the no-alias
//     assumption (DependenceTest.h).
//   - A pointer passed to a call (`f(a)`, `f(a + i)`) is not an access here;
//     each call's arguments are recorded in the same terms (CallSite), and
//     what the callee does with them is Phase 1.5's summaries (Summaries.h).
//   - Operands of sizeof/alignof are not accesses (they are not evaluated).
//   - Phase 2.5: a base reached through struct fields (`s->a[i]`) is a
//     FieldPath while the loop can't change what the path loads; a write of
//     `p->buf[i]` (an array member) is then not also a write of all of *p.

#ifndef P05_ANALYSIS_AFFINEACCESS_H
#define P05_ANALYSIS_AFFINEACCESS_H

#include "analysis/LoopInfo.h"
#include "analysis/Rejection.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace p05 {

/// sum(IVTerms) + sum(SymTerms) + Const. Terms with a zero coefficient are
/// never stored. MapVector keeps insertion order, so printing is stable.
struct AffineExpr {
  llvm::MapVector<const clang::VarDecl *, int64_t> IVTerms;
  llvm::MapVector<const clang::ValueDecl *, int64_t> SymTerms;
  int64_t Const = 0;

  /// Coefficient of IV, 0 if absent.
  int64_t coeff(const clang::VarDecl *IV) const;
  bool isConstant() const { return IVTerms.empty() && SymTerms.empty(); }
  std::string str() const;
};

enum class AccessKind {
  Read,
  Write,
  ReadWrite,    ///< compound assignment or ++/--
  AddressTaken, ///< `&a[i]`: what happens through it is the callee's business
};

llvm::StringRef toString(AccessKind K);

/// Phase 2.5: what a subscript that is not affine still says about its value
/// (`i % 3`, `idx[i] & 7`, `i / 2`, `j * j`, `k + i % 4`): a small tree whose
/// leaves are affine expressions. DependenceTest's
/// valueBounds turns it into an inclusive [Lo, Hi] using the loop ranges,
/// or fails. Rules (C99 semantics, the operation's own type):
///   x % c   |result| <= |c| - 1; [0, |c| - 1] when x is unsigned or
///           provably >= 0. x need not be bounded (or even built).
///   x & c   c >= 0: [0, c], whatever x is.
///   x / c   c > 0, x bounded: [lo / c, hi / c] for constant ends;
///           [0 or lo / c, hi] when lo is a constant >= 0.
///   x >> c  as x / 2^c, only when lo is a constant >= 0.
///   x * y   both ends of both operands constant: the corner products.
///   x + y, x - y, c * x, -x: interval arithmetic.
struct ValueBound {
  enum class Op { Affine, Add, Scale, Mul, Rem, Div, Shr, And };
  Op K = Op::Affine;
  AffineExpr E;            ///< Affine
  int64_t C = 0;           ///< Scale factor; Rem/Div/Shr/And constant
  bool Unsigned = false;   ///< Rem: computed in an unsigned type
  std::vector<ValueBound> Ops; ///< operands (Rem: empty if x isn't built)
};

/// Phase 2.5 ablation flags (-value-bounds=off, -size-bounds=off,
/// -field-bases=off).
bool valueBoundsFromFlags();
bool sizeBoundsFromFlags();
bool fieldBasesFromFlags();
/// -bound-checks (Phase 2.5; default on): BoundAssumption.
bool boundChecksFromFlags();
/// -box-offsets (Phase 3.2; default on): the offset form of an inspected
/// inner loop, `v = S; v < S + X` (BoundAssumption).
bool boxOffsetsFromFlags();
/// -field-scalars (Phase 2.5; default on): FieldPath::Scalar symbols.
bool fieldScalarsFromFlags();
/// -row-args (Phase 4; default on): CallArg::RowOf.
bool rowArgsFromFlags();
/// -tri-ranges / -sibling-ranges (Phase 2.5; default on): boundingRange.
bool triRangesFromFlags();
bool siblingRangesFromFlags();

struct LoopAccesses;
/// Phase 2.5: can a check placed before the loop Acc describes write the
/// symbol V: a scalar field path needs every pointer it loads to be one the
/// loop's condition loads anyway, and its root nameable.
bool symbolEvaluable(const clang::ValueDecl *V, const LoopAccesses &Acc,
                     llvm::function_ref<bool(const clang::ValueDecl *)> Nameable);

/// Phase 2.5: a base reached through struct fields: a root variable, then
/// `.f` / `->f` links, ending in a pointer field (`s->atoms->r[i]`,
/// `SD.grid[i]`) or an array member (`p->buf[i]`). Each distinct path is one
/// synthetic VarDecl, named by the path's spelling and typed by its last
/// field, so bases still compare by pointer; fieldPath() tells it apart.
///
/// A path is a base only while the loop can't change what it loads: the
/// root isn't written in the loop, and nothing the loop or its callees
/// write may alias a field it loads (C's strict-aliasing rule, as for
/// everything else here). AffineAccess checks the loop's own writes when it
/// makes the base; invalidateFieldPaths() checks the composed accesses of
/// callees after Summaries ran. A path never crosses a subscript, a union or
/// a volatile or atomic field.
struct FieldPath {
  const clang::VarDecl *Root = nullptr;
  /// Each field, and whether it is reached with `->`.
  std::vector<std::pair<const clang::FieldDecl *, bool>> Links;
  std::string Spelling;
  /// Keys (pathKey) of the prefixes evaluating the path dereferences: the
  /// one before every `->`.
  std::vector<std::string> DerefKeys;
  /// The types of the values the path loads: every field but an array
  /// member at the end (its address is computed, not loaded), and every
  /// record it goes through by `.`.
  std::vector<clang::QualType> LoadedTypes;
  const clang::VarDecl *Decl = nullptr;
  /// Phase 2.5: an integer field (`s->boxes->nLocalBoxes`) the loop can't
  /// change, used as a symbol: a check may name it only where the loop's
  /// condition loads it (LoopAccesses::CondDerefs).
  bool Scalar = false;
};

/// The path Base stands for, or null when Base is an ordinary variable.
const FieldPath *fieldPath(const clang::ValueDecl *Base);

/// The synthetic base some loop's analysis made for the field path E
/// (`s->r` in `s->r[i]`), or null.
const clang::VarDecl *knownFieldPath(const clang::Expr *E);

/// One access in the loop body, e.g. `m[i][j] = ...`.
struct ArrayAccess {
  const clang::Expr *E = nullptr;
  std::string Text;
  AccessKind Kind = AccessKind::Read;

  /// The array or pointer variable accessed. Null when the base is opaque
  /// (a struct member, a pointer loaded from memory, a call result), in which
  /// case Affine is false.
  const clang::ValueDecl *Base = nullptr;

  /// True when every subscript is affine.
  bool Affine = false;

  /// Why not, when Affine is false.
  std::string NonAffineReason;

  /// Number of subscripts as written (1 for `p[i]`, `*(p + i)` and a
  /// linearized `a[i * n + j]`); 0 when unknown (no named base). An access
  /// composed from a callee keeps the callee's: its argument has the
  /// parameter's type (Summaries.cpp's usableArg).
  unsigned Rank = 0;

  /// Phase 2.5: for a non-affine access, a ValueBound for every dimension
  /// (affine ones as Affine leaves, the base offset folded into the first),
  /// or empty when some dimension has none. DimExtents is kept with them.
  std::vector<ValueBound> Bounds;

  /// Phase 2.5: the declared extent of each of the Rank dimensions, 0 when
  /// unknown: a constant array type, or for a pointer parameter's first
  /// dimension the size of the array variable every visible call passes
  /// (AliasAnalyzer::assignExtents). None for a base some affine access
  /// provably indexes outside it. C's rule that a subscript stays inside
  /// its object makes [0, extent - 1] a bound on any access but `&a[k]`.
  std::vector<int64_t> Extents;

  /// One entry per dimension, outermost first. 1 entry for `p[i]` / `*(p+i)`.
  std::vector<AffineExpr> Subscripts;

  /// Extent of each dimension as source text, aligned with Subscripts; empty
  /// when unknown (always the case for the outermost dimension of a pointer).
  std::vector<std::string> DimExtents;

  /// Set when Subscripts came from delinearizing a 1-D linearized subscript.
  bool Delinearized = false;

  /// Set when the pointer written in the source was a local declared in the
  /// loop (`double *q = a + k; q[i]`) and was replaced by the pointer it is
  /// computed from: Base is then `a`, and the subscript includes the offset.
  bool BaseSubstituted = false;

  /// Induction variables of the inner loops (strictly inside the analyzed
  /// loop) that enclose this access, outermost first. A fact about one of
  /// those loops ("it runs") may only be used for this access.
  std::vector<const clang::VarDecl *> InnerIVs;

  /// For a delinearized access: the row-length variable N of each inner
  /// dimension. Two delinearized accesses have the same shape only if these
  /// match exactly.
  std::vector<const clang::VarDecl *> RowLengths;

  /// Part of a `.field` access (`s[i].x`): the analysis is field-insensitive,
  /// so two such accesses to one element may still touch different fields.
  bool ViaMember = false;

  /// Base is a local pointer set outside the loop to something this analysis
  /// could not resolve: it may point into any other array.
  bool BaseMayAlias = false;

  /// Phase 2.5: a subscript is non-affine because it loads a value, and
  /// whether that value can change between iterations (`a[idx[i]]`, or
  /// `k = idx[i]; a[k]`: an indirect subscript) or not (`a[i * m->stride]`).
  /// None when not known: no load, or an access composed from a callee.
  enum class SubscriptLoad { None, Invariant, Varying };
  SubscriptLoad Load = SubscriptLoad::None;

  /// Phase 2.1: for an access composed from a callee's summary (E is then
  /// the call in the analyzed code), the expressions it came from, deepest
  /// first: the access in the deepest callee, then each call on the way back
  /// up. Empty for the analyzed code's own accesses.
  std::vector<const clang::Expr *> Within;
};

/// Inclusive range of an induction variable, as affine bounds. Each bound may
/// mention symbols and enclosing loops' induction variables (fixed while the
/// analyzed loop runs); a bound that mentions the analyzed loop's or another
/// inner loop's variable (a triangular nest) is reported as given and is the
/// dependence test's job to treat as unknown. Missing = unbounded on that
/// side (could not be expressed, or `!=` loops).
struct IVRange {
  std::optional<AffineExpr> Lo, Hi;
  /// Phase 2.1: the variable takes every integer in [Lo, Hi] on each run of
  /// its loop (step +1 or -1, and nothing in the loop's body can leave it or
  /// skip ahead: no break, continue, goto or return), so both ends are
  /// actually reached whenever Lo <= Hi.
  bool Exact = false;
};

/// One argument of a call, in the same affine terms as the accesses around
/// it (Phase 1.5): what Summaries.h substitutes for the callee's parameter.
struct CallArg {
  enum class Kind {
    Value,   ///< integer-typed: Offset is its value when Affine
    Pointer, ///< pointer-typed: Base plus Offset (elements) when Affine
    Other,   ///< anything else (floating point, struct by value, ...)
  };
  Kind K = Kind::Other;
  std::string Text;
  bool Affine = false;
  /// Why not, when Affine is false.
  std::string Why;
  /// Pointer: the object it points into (null when it can't be named), and
  /// whether that is a pointer that may point anywhere (as for accesses).
  const clang::VarDecl *Base = nullptr;
  bool BaseMayAlias = false;
  AffineExpr Offset;
  /// Pointer to the start of a row, `&P[X * N]` / `P + X * N`: RowIndex is X
  /// and RowLength N (a variable fixed in the loop); Offset holds any other
  /// (affine) part of the offset.
  std::optional<AffineExpr> RowIndex;
  const clang::VarDecl *RowLength = nullptr;
  /// Phase 4 (-row-args): a pointer into a true multi-dimensional array
  /// Base: into a row, `A[X]`, `&A[X][c]`, or to rows, `A`, `&A[e]` (any
  /// of them plus or minus integers). The callee's p[e][...] is then
  /// Base[RowOf...][Offset + e][...], the access the caller would get by
  /// writing `A[X][e]` itself. Set when RowDims is not empty (with Affine
  /// false when a subscript or offset isn't affine): RowOf holds
  /// the subscripts that pick the row (none for a pointer to rows), RowDims
  /// the extent of each of Base's dimensions as text (as
  /// ArrayAccess::DimExtents) and RowExtents as numbers (every dimension
  /// but the first is constant).
  std::vector<AffineExpr> RowOf;
  std::vector<std::string> RowDims;
  std::vector<int64_t> RowExtents;
};

/// A direct call inside the analyzed code, with its arguments.
struct CallSite {
  const clang::CallExpr *Call = nullptr;
  /// Null for a call through a function pointer.
  const clang::FunctionDecl *Callee = nullptr;
  std::vector<CallArg> Args;
  /// Inner induction variables enclosing the call (as ArrayAccess::InnerIVs).
  std::vector<const clang::VarDecl *> InnerIVs;
};

/// Phase 2.5: what a run-time check before the loop (an inspector) could
/// let it assume about an inner loop whose bound is loaded
/// (`for (... ii = 0; ii < s->nAtoms[b]; ...)`, b the analyzed loop's
/// variable): Bound <= Limit for every b the loop runs, so the inner
/// variable stays in Range. Limit is Start plus the smallest stride the
/// analyzed loop's variable has in a subscript next to the inner one
/// (`MAXATOMS * b + ii`): a box then never spills into the next.
struct BoundAssumption {
  const clang::VarDecl *IV = nullptr;
  const clang::ForStmt *Inner = nullptr;
  /// The bound, `B[b + k]`; its read is one of the loop's accesses.
  const clang::ArraySubscriptExpr *Bound = nullptr;
  int64_t Start = 0;
  int64_t Limit = 0;
  /// Phase 3.2: the inner loop runs max(B[b + k] - TripBase, 0) times.
  int64_t TripBase = 0;
  /// Phase 3.2 (-box-work): AliasAnalyzer::boundMeanTrips' text, set once
  /// the inspector is in place; empty when it couldn't be written.
  std::string MeanTrips;
  IVRange Range;
  /// Field paths every first iteration of the inner loop dereferences: a
  /// check may evaluate them behind a test that some box isn't empty
  /// (some B[b] > Start).
  llvm::DenseSet<const clang::VarDecl *> InnerEager;
};

struct LoopAccesses {
  std::vector<ArrayAccess> Accesses;
  /// Every call in the analyzed code, in source order.
  std::vector<CallSite> Calls;

  /// The analyzed loop's induction variable (canonical); null when the loop
  /// is unrecognized.
  const clang::VarDecl *RootIV = nullptr;
  /// Induction variables of enclosing recognized loops, outermost first: they
  /// hold one value for the whole run of the analyzed loop.
  std::vector<const clang::VarDecl *> OuterIVs;
  /// Ranges of RootIV and of every inner recognized loop's variable. A
  /// variable bound by two different loops inside gets an empty range.
  llvm::DenseMap<const clang::VarDecl *, IVRange> Ranges;
  /// Phase 2.5: for a variable bound by several loops inside (sibling loops
  /// reusing a counter), each binding loop's range, in traversal order. Only
  /// for bounds (DependenceTest.h boundingRange), never exact.
  llvm::DenseMap<const clang::VarDecl *, std::vector<IVRange>> SiblingRanges;
  /// Phase 4 (-callee-trips): for each call Summaries composed, its callees'
  /// loop-variable ranges in the loop's terms, as substituted for that call
  /// (Ranges holds them merged: one callee called with two different
  /// arguments has no single range there).
  llvm::DenseMap<const clang::CallExpr *,
                 llvm::DenseMap<const clang::VarDecl *, IVRange>>
      CallRanges;
  /// Variables declared inside the analyzed loop (body or header clauses):
  /// an array among them is private to each iteration.
  llvm::DenseSet<const clang::VarDecl *> DeclaredInLoop;
  /// Phase 3.2: RootIV is declared outside the loop and its address is
  /// taken somewhere in the function (a pointer could read it).
  bool RootIVAddressTaken = false;
  /// The analyzed loop's iteration space can't be trusted (its variable, or
  /// an enclosing one, is written inside it): every access is non-affine.
  bool Poisoned = false;
  /// Phase 2.5: field-path bases whose every dereference the loop makes
  /// anyway once it runs (in its condition, or in its first iteration before
  /// anything that could jump or call): a run-time check may evaluate them
  /// before the loop, behind a test that the loop runs.
  llvm::DenseSet<const clang::VarDecl *> EagerPaths;
  /// Phase 2.5: inner bounds an inspector could check (BoundAssumption);
  /// Assumed when Ranges already use them (the copy main.cpp analyses
  /// again when the loop isn't SAFE without).
  std::vector<BoundAssumption> Assumptions;
  bool Assumed = false;
  /// Phase 2.5: keys (pathKey) of what the analyzed loop's condition
  /// dereferences: evaluated whenever the loop is reached.
  llvm::StringSet<> CondDerefs;

  unsigned numAffine() const;
};

/// Phase 2.5: after Summaries composed the callees' accesses into A, turn
/// every access through a field path that a write in A (the loop's own or a
/// callee's) may change into one with an unknown base. Without Composed
/// (-ipa=coarse) any call may change every path.
void invalidateFieldPaths(LoopAccesses &A, clang::ASTContext &Ctx,
                          bool Composed);

/// Phase 2.5: the type of the object X reads or writes (for an access
/// composed from a callee, the callee's access), or a null type when it has
/// no expression.
clang::QualType accessedType(const ArrayAccess &X);

/// Phase 2.5: does X read or write one field (`p->n`) rather than an
/// element of its base?
bool isMemberAccess(const ArrayAccess &X);

/// Phase 2.5: does strict aliasing describe what X touches? Not for a
/// bit-field (it shares a memory location with its neighbours) or anything
/// reached through a union member (read through another member).
bool strictlyTyped(const ArrayAccess &X);

/// Phase 2.5: can objects of types A and B overlap under C's strict-aliasing
/// rule? Only scalar types are ever kept apart: integers of different sizes,
/// different floating types, an integer and a floating or pointer type. Any
/// character, record, union, array or vector type may alias anything, as
/// may two pointer types, and a type behind a may_alias typedef.
bool scalarTypesMayAlias(clang::QualType A, clang::QualType B,
                         clang::ASTContext &Ctx);

class AffineAnalyzer {
public:
  /// Loops is LoopCollector's flat vector; nest facts (NestIVs, Parent) are
  /// read from it.
  AffineAnalyzer(clang::ASTContext &Ctx, const std::vector<LoopInfo> &Loops);

  /// Every access in Loops[Index]'s body, including inside nested loops.
  LoopAccesses analyzeLoop(size_t Index);

  /// Every access in a whole function body (Phase 1.5's callee summaries).
  /// There is no analyzed loop: RootIV is null and every recognized loop in
  /// the body is an inner loop with a range. A symbol is a variable fixed for
  /// the whole call (in practice an unmodified parameter); an induction
  /// variable only has to be clean within its own loop.
  LoopAccesses analyzeFunction(const clang::FunctionDecl *FD);

private:
  friend class AccessCollector;

  clang::ASTContext &Ctx;
  const std::vector<LoopInfo> &Loops;
  llvm::DenseMap<const clang::ForStmt *, size_t> IndexOf;
};

void printAccessReport(llvm::raw_ostream &OS, const LoopAccesses &A);

/// Phase 2.5: the rejection category of a non-affine access (Rejection.h),
/// from the reason this file wrote for it: an unnamed base, a subscript that
/// reads a value that changes with the loop (also through a substituted
/// local, `k = idx[i]`; for an access composed from a callee, any load), a
/// modified induction variable, or any other non-affine subscript.
RejectCategory nonAffineCategory(const ArrayAccess &X);

} // namespace p05

#endif // P05_ANALYSIS_AFFINEACCESS_H
