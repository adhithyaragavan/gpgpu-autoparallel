#include "analysis/FieldAllocs.h"
#include "analysis/AliasAnalysis.h" // wholeProgramFromFlags()
#include "analysis/Profitability.h" // optionCategory()

#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <vector>

using namespace clang;

namespace p05 {

static llvm::cl::opt<bool> FlagFieldAllocs(
    "field-allocs",
    llvm::cl::desc("With -whole-program, struct pointer fields that only "
                   "ever hold their own fresh allocations point into "
                   "disjoint objects (Phase 3.2; default on)"),
    llvm::cl::init(true), llvm::cl::cat(optionCategory()));

bool fieldAllocsFromFlags() { return FlagFieldAllocs; }

namespace {

enum class Src { Alloc, Null, Call, Field, Unknown };

struct Source {
  Src K = Src::Unknown;
  std::string Name; ///< the callee (Call) or field key (Field)
  std::string Why;  ///< Unknown: what it was
};

/// Where a void or char pointer's value may come from: origins ("rec:K",
/// a pointer to record K, which has pointer fields; "field:F", a pointer
/// field of an unnamed record; "opaque:why") and other nodes whose values
/// it gets.
struct RawNode {
  std::set<std::string> Origins;
  std::set<std::string> Next;
};

struct Sink {
  RawNode From;
  std::string What;
  std::string Callee; ///< a call's sink: dropped if Callee has a body
  std::string FnType; ///< a call through a pointer: its function type
};

struct State {
  bool Scanned = false;
  bool Broken = false;
  bool Finished = false;
  std::string BrokenWhy;
  /// Field key -> the values assigned to it.
  llvm::StringMap<std::vector<Source>> FieldSources;
  /// Field key -> why it is in no class (first reason).
  llvm::StringMap<std::string> Unknown;
  /// Function name -> what its return statements return.
  llvm::StringMap<std::vector<Source>> Returns;
  /// Functions with a body in some input; functions whose address is taken.
  llvm::StringSet<> Defined, AddrTaken;
  /// Function types of address-taken functions without a body here (by
  /// name; "" for one without a prototype, which any call may reach).
  llvm::StringMap<std::set<std::string>> AddrTakenTypes;
  /// Raw-pointer provenance: node -> its values.
  std::map<std::string, RawNode> Raw;
  /// Record key -> its pointer fields (records reached as "rec:K").
  std::map<std::string, std::set<std::string>> RecFields;
  std::vector<Sink> Sinks;
  /// Resolved: field key -> class id (only fields with a class).
  llvm::StringMap<unsigned> ClassOf;
  llvm::StringMap<std::string> WhyNot;
};

State &state() {
  static State S;
  return S;
}

bool active() {
  const State &S = state();
  return fieldAllocsFromFlags() && wholeProgramFromFlags() && S.Finished &&
         !S.Broken;
}

std::string recordKey(const RecordDecl *RD) {
  if (const RecordDecl *Def = RD->getDefinition())
    RD = Def;
  if (const IdentifierInfo *I = RD->getIdentifier())
    return std::string(RD->isUnion() ? "union " : "struct ") +
           I->getName().str();
  if (const TypedefNameDecl *T = RD->getTypedefNameForAnonDecl())
    return "typedef " + T->getName().str();
  return "";
}

std::string fieldKey(const FieldDecl *FD) {
  if (!FD->getIdentifier())
    return "";
  const std::string R = recordKey(FD->getParent());
  return R.empty() ? "" : R + "::" + FD->getName().str();
}

/// A pointer to an object (not to a function).
bool dataPointer(QualType T) {
  return T->isPointerType() && !T->getPointeeType()->isFunctionType();
}

/// The data-pointer fields of an object of type T, nested records and
/// arrays of them included ("" for an unnamed one).
void pointerFields(QualType T, std::vector<std::string> &Keys,
                   unsigned Depth = 0) {
  if (Depth > 8)
    return;
  T = T.getCanonicalType();
  while (const auto *AT = dyn_cast<ArrayType>(T.getTypePtr()))
    T = AT->getElementType().getCanonicalType();
  const auto *RT = T->getAs<RecordType>();
  if (!RT)
    return;
  const RecordDecl *RD = RT->getDecl()->getDefinition();
  if (!RD)
    return;
  for (const FieldDecl *FD : RD->fields()) {
    if (dataPointer(FD->getType()))
      Keys.push_back(fieldKey(FD));
    else
      pointerFields(FD->getType(), Keys, Depth + 1);
  }
}

/// void or a character type: raw memory.
bool rawType(QualType T) {
  T = T.getCanonicalType().getUnqualifiedType();
  return T->isVoidType() || T->isCharType();
}

bool rawPointer(QualType T) {
  return T->isPointerType() && rawType(T->getPointeeType());
}

const FunctionDecl *directCallee(const CallExpr *CE) {
  return CE ? CE->getDirectCallee() : nullptr;
}

std::string calleeName(const FunctionDecl *FD) {
  return FD && FD->getIdentifier() ? FD->getName().str() : "";
}

bool isAllocatorName(llvm::StringRef N) {
  return N == "malloc" || N == "calloc" || N == "aligned_alloc" ||
         N == "valloc" || N == "strdup" || N == "strndup";
}

/// The C library's allocator itself (a program's own function of that
/// name is analysed like any other).
bool isAllocator(const FunctionDecl *FD) {
  return FD && !FD->hasBody() && FD->isExternC() &&
         isAllocatorName(calleeName(FD));
}

/// A function type as calls through pointers see it ("" when it has no
/// prototype: any call may reach it, or reach anything).
std::string fnType(QualType T) {
  T = T.getCanonicalType();
  if (const auto *PT = T->getAs<PointerType>())
    T = PT->getPointeeType().getCanonicalType();
  if (!T->getAs<FunctionProtoType>())
    return "";
  return T.getAsString();
}

std::string ptrKey(const void *P) {
  std::string S;
  llvm::raw_string_ostream(S) << P;
  return S;
}

class Scanner : public RecursiveASTVisitor<Scanner> {
public:
  explicit Scanner(ASTContext &Ctx) : Ctx(Ctx), S(state()) {}

  bool shouldVisitImplicitCode() const { return false; }

  bool TraverseFunctionDecl(FunctionDecl *FD) {
    const FunctionDecl *Saved = Fn;
    if (FD->doesThisDeclarationHaveABody()) {
      Fn = FD;
      S.Defined.insert(calleeName(FD));
    }
    const bool R = RecursiveASTVisitor::TraverseFunctionDecl(FD);
    Fn = Saved;
    return R;
  }

  bool VisitDeclRefExpr(DeclRefExpr *DRE) {
    // A function named other than as the callee: its address is taken.
    const auto *FD = dyn_cast<FunctionDecl>(DRE->getDecl());
    if (!FD)
      return true;
    const Expr *E = DRE;
    for (DynTypedNodeList Ps = Ctx.getParents(*E); !Ps.empty();
         Ps = Ctx.getParents(*E)) {
      const auto *P = Ps[0].get<Expr>();
      if (!P || !(isa<ParenExpr>(P) || isa<ImplicitCastExpr>(P)))
        break;
      E = P;
    }
    DynTypedNodeList Ps = Ctx.getParents(*E);
    const auto *Call = Ps.empty() ? nullptr : Ps[0].get<CallExpr>();
    if (!Call || Call->getCallee() != E) {
      S.AddrTaken.insert(calleeName(FD));
      S.AddrTakenTypes[calleeName(FD)].insert(fnType(FD->getType()));
    }
    return true;
  }

  bool VisitVarDecl(VarDecl *VD) {
    if (rawPointer(VD->getType()) && VD->getInit() && !isa<ParmVarDecl>(VD))
      trace(VD->getInit(), S.Raw[varNode(VD)]);
    return true;
  }

  bool VisitBinaryOperator(BinaryOperator *BO) {
    if (BO->isAssignmentOp())
      charStore(BO->getLHS());
    if (BO->getOpcode() != BO_Assign)
      return true;
    const Expr *L = BO->getLHS()->IgnoreParenImpCasts();
    if (const FieldDecl *FD = ptrField(L)) {
      addSources(FD, classify(BO->getRHS()));
      if (rawPointer(FD->getType()))
        trace(BO->getRHS(), S.Raw[fieldNode(FD)]);
    } else if (const auto *DRE = dyn_cast<DeclRefExpr>(L)) {
      if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl());
          VD && rawPointer(VD->getType()))
        trace(BO->getRHS(), S.Raw[varNode(VD)]);
    }
    return true;
  }

  bool VisitUnaryOperator(UnaryOperator *UO) {
    if (UO->isIncrementDecrementOp())
      charStore(UO->getSubExpr());
    if (UO->getOpcode() == UO_AddrOf)
      if (const FieldDecl *FD = ptrField(UO->getSubExpr()))
        unknown(fieldKey(FD), "its address is taken");
    return true;
  }

  bool VisitInitListExpr(InitListExpr *ILE) {
    if (ILE->isSyntacticForm() && ILE->getSemanticForm())
      return true; // the semantic form is visited too
    const auto *RT = ILE->getType()->getAs<RecordType>();
    if (!RT)
      return true;
    const RecordDecl *RD = RT->getDecl()->getDefinition();
    if (!RD || RD->isUnion())
      return true; // a union's pointer members are unknown anyway
    unsigned I = 0;
    for (const FieldDecl *FD : RD->fields()) {
      if (I >= ILE->getNumInits())
        break;
      const Expr *Init = ILE->getInit(I++);
      if (!dataPointer(FD->getType()))
        continue;
      addSources(FD, classify(Init));
      if (rawPointer(FD->getType()))
        trace(Init, S.Raw[fieldNode(FD)]);
    }
    return true;
  }

  bool VisitFieldDecl(FieldDecl *FD) {
    // A union's pointer member (or one nested in it) can be written
    // through another member.
    if (FD->getParent()->isUnion()) {
      std::vector<std::string> Keys;
      if (dataPointer(FD->getType()))
        Keys.push_back(fieldKey(FD));
      else
        pointerFields(FD->getType(), Keys);
      for (const std::string &K : Keys)
        unknown(K, "it is in a union");
    }
    return true;
  }

  bool VisitCallExpr(CallExpr *CE) {
    const FunctionDecl *Callee = directCallee(CE);
    const std::string N = calleeName(Callee);
    const auto *FPT = CE->getCallee()
                          ->getType()
                          ->getPointeeOrArrayElementType()
                          ->getAs<FunctionProtoType>();
    for (unsigned I = 0; I < CE->getNumArgs(); ++I) {
      const Expr *Arg = CE->getArg(I);
      const bool InParams = (Callee && I < Callee->getNumParams()) ||
                            (!Callee && FPT && I < FPT->getNumParams());
      const QualType PT = !InParams ? Arg->getType()
                          : Callee ? Callee->getParamDecl(I)->getType()
                                   : FPT->getParamType(I);
      // Values flowing into a parameter.
      if (InParams && rawPointer(PT)) {
        if (Callee)
          trace(Arg, S.Raw["param:" + N + "#" + std::to_string(I)]);
        else
          trace(Arg, S.Raw["fnptr#" + std::to_string(I)]);
      }
      // Writes by a function without a body here (decided at the end: it
      // may have one in another input): through a non-const pointer it may
      // store anything into the object's pointer fields. A call through a
      // pointer may reach a library function whose address is taken
      // (decided at the end too).
      if (!Callee && InParams && dataPointer(PT) &&
          !PT->getPointeeType().isConstQualified()) {
        Sink K;
        K.What = "argument " + std::to_string(I + 1) + " of a call through "
                 "a pointer";
        K.Callee = "*indirect*";
        K.FnType = fnType(CE->getCallee()->getType());
        trace(Arg, K.From);
        S.Sinks.push_back(std::move(K));
      }
      if (!Callee || Callee->hasBody())
        continue;
      if (N == "free" || N == "realloc" || N == "memset" || N == "bzero")
        continue;
      const bool Writes =
          !InParams
              ? ((llvm::StringRef(N).contains("scanf") ||
                  !Callee->hasPrototype()) &&
                 Arg->IgnoreParenImpCasts()->getType()->isPointerType())
              : dataPointer(PT) && !PT->getPointeeType().isConstQualified();
      if (!Writes)
        continue;
      Sink K;
      K.What = "argument " + std::to_string(I + 1) + " of '" + N + "'";
      K.Callee = N;
      trace(Arg, K.From);
      S.Sinks.push_back(std::move(K));
    }
    return true;
  }

  /// A conversion of a pointer to a record or to raw memory into a pointer
  /// to pointers (`(double **)s`, `*(T **)d = p`): stores through it may
  /// change the object's pointer fields without naming them (C allows it
  /// for a struct's first member). Strict aliasing rules out stores of
  /// other types, and the struct-path assumption casts to other records.
  bool VisitCastExpr(CastExpr *CE) {
    if (CE->getCastKind() != CK_BitCast)
      return true;
    const QualType To = CE->getType(), From = CE->getSubExpr()->getType();
    if (!To->isPointerType() || !From->isPointerType())
      return true;
    QualType P = To->getPointeeType().getCanonicalType();
    while (const auto *AT = dyn_cast<ArrayType>(P.getTypePtr()))
      P = AT->getElementType().getCanonicalType();
    if (!P->isPointerType())
      return true;
    const QualType FP = From->getPointeeType().getCanonicalType();
    if (!rawType(FP) && !FP->isRecordType() && !FP->isArrayType())
      return true;
    Sink K;
    K.What = "a conversion to '" + To.getAsString() + "'";
    trace(CE->getSubExpr(), K.From);
    S.Sinks.push_back(std::move(K));
    return true;
  }

  bool VisitReturnStmt(ReturnStmt *RS) {
    if (!Fn || !RS->getRetValue())
      return true;
    if (rawPointer(Fn->getReturnType()))
      trace(RS->getRetValue(), S.Raw["ret:" + calleeName(Fn)]);
    if (!dataPointer(Fn->getReturnType()))
      return true;
    std::vector<Source> &Out = S.Returns[calleeName(Fn)];
    const Expr *V = RS->getRetValue()->IgnoreParenCasts();
    if (const auto *DRE = dyn_cast<DeclRefExpr>(V))
      if (const auto *Y = dyn_cast<VarDecl>(DRE->getDecl());
          Y && Y->hasLocalStorage() && !isa<ParmVarDecl>(Y)) {
        for (Source &X : localSources(Y))
          Out.push_back(std::move(X));
        return true;
      }
    for (Source &X : classify(RS->getRetValue()))
      Out.push_back(std::move(X));
    return true;
  }

private:
  /// E (parens and implicit casts aside) is `x.f` / `x->f` with f a
  /// data-pointer field.
  const FieldDecl *ptrField(const Expr *E) const {
    const auto *ME = dyn_cast<MemberExpr>(E->IgnoreParenImpCasts());
    if (!ME)
      return nullptr;
    const auto *FD = dyn_cast<FieldDecl>(ME->getMemberDecl());
    return FD && dataPointer(FD->getType()) ? FD : nullptr;
  }

  std::string varNode(const VarDecl *VD) const {
    VD = VD->getCanonicalDecl();
    if (const auto *P = dyn_cast<ParmVarDecl>(VD))
      if (const auto *F = dyn_cast<FunctionDecl>(P->getDeclContext()))
        return "param:" + calleeName(F) + "#" +
               std::to_string(P->getFunctionScopeIndex());
    if (VD->hasGlobalStorage() && !VD->isStaticLocal() &&
        VD->isExternallyVisible())
      return "global:" + VD->getName().str();
    return "local:" + ptrKey(VD);
  }

  std::string fieldNode(const FieldDecl *FD) const {
    const std::string K = fieldKey(FD);
    return K.empty() ? "unnamed-field" : "field:" + K;
  }

  static void opaque(RawNode &Into, const std::string &Why) {
    Into.Origins.insert("opaque:" + Why);
  }

  /// The origins of pointer value E (raw, or a typed pointer becoming
  /// one), into Into.
  void trace(const Expr *E, RawNode &Into, unsigned Depth = 0) const {
    if (Depth > 16) {
      opaque(Into, "too deep");
      return;
    }
    E = E->IgnoreParens();
    const QualType T = E->getType();
    auto Record = [&](QualType R) {
      std::vector<std::string> Keys;
      pointerFields(R, Keys);
      if (Keys.empty())
        return; // nothing a raw write could put a pointer into
      R = R.getCanonicalType();
      while (const auto *AT = dyn_cast<ArrayType>(R.getTypePtr()))
        R = AT->getElementType().getCanonicalType();
      const auto *RT = R->getAs<RecordType>();
      const std::string K = RT ? recordKey(RT->getDecl()) : "";
      if (K.empty()) {
        for (const std::string &F : Keys)
          if (!F.empty())
            Into.Origins.insert("field:" + F);
        return;
      }
      S.RecFields[K].insert(Keys.begin(), Keys.end());
      Into.Origins.insert("rec:" + K);
    };
    if (T->isArrayType()) {
      // An array object (decaying): its elements.
      Record(T);
      return;
    }
    if (E->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNull))
      return;
    if (!T->isPointerType()) {
      opaque(Into, std::string("a ") + E->getStmtClassName());
      return;
    }
    if (!rawType(T->getPointeeType())) {
      // A typed pointer: what it points to, by type (strict aliasing).
      Record(T->getPointeeType());
      return;
    }
    if (const auto *CE = dyn_cast<CastExpr>(E))
      return trace(CE->getSubExpr(), Into, Depth + 1);
    if (const auto *DRE = dyn_cast<DeclRefExpr>(E)) {
      if (const auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
        Into.Next.insert(varNode(VD));
        return;
      }
      opaque(Into, DRE->getDecl()->getNameAsString());
      return;
    }
    if (const auto *ME = dyn_cast<MemberExpr>(E))
      if (const auto *FD = dyn_cast<FieldDecl>(ME->getMemberDecl())) {
        Into.Next.insert(fieldNode(FD));
        return;
      }
    if (const auto *Call = dyn_cast<CallExpr>(E)) {
      const FunctionDecl *Callee = directCallee(Call);
      if (!Callee) {
        opaque(Into, "the result of an indirect call");
        return;
      }
      if (isAllocator(Callee))
        return;
      Into.Next.insert("ret:" + calleeName(Callee));
      // Without a body here (a library function, or one in another
      // input): its result may point into any pointer it was given.
      if (!Callee->hasBody())
        for (const Expr *A : Call->arguments()) {
          const QualType AT = A->IgnoreParenImpCasts()->getType();
          if (AT->isPointerType() || AT->isArrayType())
            trace(A, Into, Depth + 1);
        }
      return;
    }
    if (const auto *BO = dyn_cast<BinaryOperator>(E)) {
      if (BO->isAdditiveOp()) {
        trace(BO->getLHS()->getType()->isPointerType() ? BO->getLHS()
                                                       : BO->getRHS(),
              Into, Depth + 1);
        return;
      }
      if (BO->getOpcode() == BO_Assign || BO->getOpcode() == BO_Comma) {
        trace(BO->getRHS(), Into, Depth + 1);
        return;
      }
    }
    if (const auto *CO = dyn_cast<AbstractConditionalOperator>(E)) {
      trace(CO->getTrueExpr(), Into, Depth + 1);
      trace(CO->getFalseExpr(), Into, Depth + 1);
      return;
    }
    if (const auto *UO = dyn_cast<UnaryOperator>(E)) {
      if (UO->getOpcode() == UO_AddrOf) {
        const Expr *Sub = UO->getSubExpr()->IgnoreParens();
        if (const auto *ASE = dyn_cast<ArraySubscriptExpr>(Sub)) {
          trace(ASE->getBase(), Into, Depth + 1);
          return;
        }
        // The address of a char object: no pointer fields there.
        if (rawType(Sub->getType()))
          return;
        Record(Sub->getType());
        return;
      }
      if (UO->isIncrementDecrementOp()) {
        trace(UO->getSubExpr(), Into, Depth + 1);
        return;
      }
    }
    opaque(Into, std::string("a ") + E->getStmtClassName());
  }

  /// A store through a char lvalue (`*p = c`, `p[i] = c`): a raw write.
  void charStore(const Expr *L) {
    L = L->IgnoreParens();
    if (!L->getType()->isCharType())
      return;
    const Expr *Base = nullptr;
    if (const auto *UO = dyn_cast<UnaryOperator>(L);
        UO && UO->getOpcode() == UO_Deref)
      Base = UO->getSubExpr();
    else if (const auto *ASE = dyn_cast<ArraySubscriptExpr>(L))
      Base = ASE->getBase();
    if (!Base)
      return;
    Sink K;
    K.What = "a char store";
    trace(Base, K.From);
    S.Sinks.push_back(std::move(K));
  }

  void unknown(const std::string &Key, const std::string &Why) {
    if (!Key.empty())
      S.Unknown.try_emplace(Key, Why);
  }

  void addSources(const FieldDecl *FD, std::vector<Source> Xs) {
    const std::string K = fieldKey(FD);
    if (K.empty())
      return;
    std::vector<Source> &Out = S.FieldSources[K];
    for (Source &X : Xs)
      Out.push_back(std::move(X));
  }

  /// What value E can be: a fresh allocation, null, a call's result, a
  /// field's value (with pointer arithmetic), or something else.
  std::vector<Source> classify(const Expr *E, unsigned Depth = 0) const {
    E = E->IgnoreParenCasts();
    if (Depth > 8)
      return {{Src::Unknown, "", "too deep"}};
    if (isa<ImplicitValueInitExpr>(E) ||
        E->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNull))
      return {{Src::Null, "", ""}};
    if (const auto *CE = dyn_cast<CallExpr>(E)) {
      const FunctionDecl *Callee = directCallee(CE);
      if (!Callee)
        return {{Src::Unknown, "", "a call through a pointer"}};
      const std::string N = calleeName(Callee);
      if (isAllocator(Callee))
        return {{Src::Alloc, N, ""}};
      if (!Callee->hasBody() && Callee->isExternC() && N == "realloc" &&
          CE->getNumArgs() > 0) {
        // The old object, or a fresh one.
        std::vector<Source> Out = classify(CE->getArg(0), Depth + 1);
        for (Source &X : Out)
          if (X.K == Src::Null)
            X.K = Src::Alloc;
        return Out;
      }
      return {{Src::Call, N, ""}};
    }
    if (const FieldDecl *FD = ptrField(E)) {
      const std::string K = fieldKey(FD);
      if (K.empty())
        return {{Src::Unknown, "", "an unnamed field"}};
      return {{Src::Field, K, ""}};
    }
    if (const auto *BO = dyn_cast<BinaryOperator>(E)) {
      if (BO->isAdditiveOp()) {
        if (BO->getLHS()->getType()->isPointerType())
          return classify(BO->getLHS(), Depth + 1);
        if (BO->getRHS()->getType()->isPointerType())
          return classify(BO->getRHS(), Depth + 1);
      }
      if (BO->getOpcode() == BO_Comma)
        return classify(BO->getRHS(), Depth + 1);
      // `a = b`'s value is what a now holds: a field's (joining the two),
      // or a variable's, which isn't followed.
      if (BO->getOpcode() == BO_Assign) {
        if (const FieldDecl *FD = ptrField(BO->getLHS()))
          if (const std::string K = fieldKey(FD); !K.empty())
            return {{Src::Field, K, ""}};
        return {{Src::Unknown, "", "an assignment's value"}};
      }
    }
    if (const auto *UO = dyn_cast<UnaryOperator>(E))
      if (UO->getOpcode() == UO_AddrOf)
        if (const auto *ASE = dyn_cast<ArraySubscriptExpr>(
                UO->getSubExpr()->IgnoreParens()))
          if (ASE->getBase()->getType()->isPointerType())
            return classify(ASE->getBase(), Depth + 1);
    if (const auto *CO = dyn_cast<AbstractConditionalOperator>(E)) {
      std::vector<Source> Out = classify(CO->getTrueExpr(), Depth + 1);
      for (Source &X : classify(CO->getFalseExpr(), Depth + 1))
        Out.push_back(std::move(X));
      return Out;
    }
    std::string What = E->getStmtClassName();
    if (const auto *DRE = dyn_cast<DeclRefExpr>(E))
      What = DRE->getDecl()->getNameAsString();
    return {{Src::Unknown, "", "'" + What + "'"}};
  }

  /// The values a local pointer Y of Fn holds: its initializer and every
  /// plain assignment to it in Fn; unknown if its address is taken.
  std::vector<Source> localSources(const VarDecl *Y) const {
    if (Y->isStaticLocal() || !Fn || !Fn->getBody())
      return {{Src::Unknown, "", "a static local"}};
    std::vector<Source> Out;
    if (const Expr *Init = Y->getInit())
      Out = classify(Init);
    struct Finder : RecursiveASTVisitor<Finder> {
      const VarDecl *Y;
      const Scanner &Sc;
      std::vector<Source> &Out;
      Finder(const VarDecl *Y, const Scanner &Sc, std::vector<Source> &Out)
          : Y(Y), Sc(Sc), Out(Out) {}
      bool isY(const Expr *E) const {
        const auto *D = dyn_cast<DeclRefExpr>(E->IgnoreParenImpCasts());
        return D && D->getDecl() == Y;
      }
      bool VisitBinaryOperator(BinaryOperator *BO) {
        if (BO->getOpcode() == BO_Assign && isY(BO->getLHS()))
          for (Source &X : Sc.classify(BO->getRHS()))
            Out.push_back(std::move(X));
        return true;
      }
      bool VisitUnaryOperator(UnaryOperator *UO) {
        if (UO->getOpcode() == UO_AddrOf && isY(UO->getSubExpr()))
          Out.push_back({Src::Unknown, "", "a local whose address is taken"});
        return true;
      }
    } F(Y, *this, Out);
    F.TraverseStmt(Fn->getBody());
    if (Out.empty())
      Out.push_back({Src::Unknown, "", "an uninitialized local"});
    return Out;
  }

  ASTContext &Ctx;
  State &S;
  const FunctionDecl *Fn = nullptr;
};

} // namespace

void scanFieldAllocs(ASTContext &Ctx) {
  State &S = state();
  if (!fieldAllocsFromFlags() || !wholeProgramFromFlags())
    return;
  S.Scanned = true;
  if (Ctx.getDiagnostics().hasErrorOccurred()) {
    S.Broken = true;
    S.BrokenWhy = "an input has errors";
    return;
  }
  Scanner(Ctx).TraverseDecl(Ctx.getTranslationUnitDecl());
}

void markFieldAllocsBroken() {
  state().Scanned = true;
  state().Broken = true;
  state().BrokenWhy = "an input did not parse";
}

void finishFieldAllocs() {
  State &S = state();
  if (!S.Scanned || S.Finished)
    return;
  S.Finished = true;
  const bool Debug = std::getenv("P05_FIELD_ALLOCS_DEBUG") != nullptr;

  // Raw writes: what their destinations may point into. A parameter of a
  // function whose address is taken also gets every indirect call's
  // argument in its position (whether or not any direct call passes one).
  // Can a call through a pointer of type T reach a function without a
  // body here (only one whose address is taken, of type T)?
  auto LibraryByPointer = [&](const std::string &T) {
    return llvm::any_of(S.AddrTakenTypes, [&](const auto &E) {
      return !S.Defined.contains(E.first()) &&
             (T.empty() || E.second.count("") || E.second.count(T));
    });
  };
  if (Debug)
    for (const auto &E : S.AddrTaken)
      if (!S.Defined.contains(E.first()))
        llvm::errs() << "field-allocs: address taken, no body: " << E.first()
                     << "\n";
  for (const Sink &K : S.Sinks) {
    if (K.Callee == "*indirect*") {
      if (!LibraryByPointer(K.FnType))
        continue; // every function it may call has its body scanned
    } else if (!K.Callee.empty() && S.Defined.contains(K.Callee))
      continue; // its body's own writes are scanned
    std::set<std::string> Origins = K.From.Origins, Seen;
    std::vector<std::string> Work(K.From.Next.begin(), K.From.Next.end());
    while (!Work.empty()) {
      const std::string N = Work.back();
      Work.pop_back();
      if (!Seen.insert(N).second)
        continue;
      if (llvm::StringRef(N).starts_with("param:")) {
        const auto [Name, Index] =
            llvm::StringRef(N).drop_front(6).rsplit('#');
        if (S.AddrTaken.contains(Name))
          Work.push_back("fnptr#" + Index.str());
      }
      auto It = S.Raw.find(N);
      if (It == S.Raw.end())
        continue; // nothing flows into it in the program
      Origins.insert(It->second.Origins.begin(), It->second.Origins.end());
      Work.insert(Work.end(), It->second.Next.begin(), It->second.Next.end());
    }
    for (const std::string &O : Origins) {
      const llvm::StringRef OR(O);
      const std::string Why =
          "an object holding it may be written as raw memory (" + K.What + ")";
      if (OR.starts_with("opaque:")) {
        if (!S.Broken) {
          S.Broken = true;
          S.BrokenWhy = K.What + " may write anywhere (its destination is " +
                        OR.drop_front(7).str() + ")";
        }
      } else if (OR.starts_with("rec:")) {
        for (const std::string &F : S.RecFields[OR.drop_front(4).str()])
          if (!F.empty())
            S.Unknown.try_emplace(F, Why);
      } else if (OR.starts_with("field:")) {
        S.Unknown.try_emplace(OR.drop_front(6).str(), Why);
      }
    }
  }
  if (S.Broken) {
    if (Debug)
      llvm::errs() << "field-allocs: no answers: " << S.BrokenWhy << "\n";
    return;
  }

  // Fresh functions: every return is a fresh allocation, null, or a call
  // of a fresh function (greatest fixed point).
  llvm::StringSet<> Fresh;
  for (const auto &E : S.Returns)
    if (S.Defined.contains(E.first()) &&
        llvm::all_of(E.second, [](const Source &X) {
          return X.K == Src::Alloc || X.K == Src::Null || X.K == Src::Call;
        }))
      Fresh.insert(E.first());
  for (bool Changed = true; Changed;) {
    Changed = false;
    std::vector<std::string> Drop;
    for (const auto &E : Fresh)
      if (llvm::any_of(S.Returns[E.first()], [&](const Source &X) {
            return X.K == Src::Call && !Fresh.contains(X.Name);
          }))
        Drop.push_back(E.first().str());
    for (const std::string &N : Drop) {
      Fresh.erase(N);
      Changed = true;
    }
  }

  // Classes: fields joined with the fields (and non-fresh functions'
  // results) their values come from.
  llvm::StringMap<std::string> Parent; // union-find over keys
  std::function<std::string(const std::string &)> Find =
      [&](const std::string &K) -> std::string {
    auto It = Parent.find(K);
    if (It == Parent.end() || It->second == K)
      return K;
    const std::string R = Find(It->second);
    Parent[K] = R;
    return R;
  };
  llvm::StringMap<std::string> Bad = S.Unknown;
  auto Node = [&](const std::string &K) { Parent.try_emplace(K, K); };
  auto Join = [&](const std::string &A, const std::string &B) {
    Node(A);
    Node(B);
    const std::string RA = Find(A), RB = Find(B);
    if (RA != RB)
      Parent[std::max(RA, RB)] = std::min(RA, RB);
  };
  auto Feed = [&](const std::string &Into, const Source &X) {
    Node(Into);
    switch (X.K) {
    case Src::Alloc:
    case Src::Null:
      return;
    case Src::Field:
      Join(Into, X.Name);
      return;
    case Src::Call:
      if (Fresh.contains(X.Name))
        return;
      if (!S.Defined.contains(X.Name)) {
        Bad.try_emplace(Into, "it gets the result of '" + X.Name +
                                  "', which has no body here");
        return;
      }
      Join(Into, "ret:" + X.Name);
      return;
    case Src::Unknown:
      Bad.try_emplace(Into, "it gets " + X.Why);
      return;
    }
  };
  for (const auto &E : S.FieldSources)
    for (const Source &X : E.second)
      Feed(E.first().str(), X);
  for (const auto &E : S.Returns)
    if (!Fresh.contains(E.first()))
      for (const Source &X : E.second)
        Feed("ret:" + E.first().str(), X);
  for (const auto &E : S.Unknown)
    Node(E.first().str());

  // A class is good when none of its members is bad. Deterministic: keys
  // and reasons in sorted order.
  std::vector<std::string> Keys;
  for (const auto &E : Parent)
    Keys.push_back(E.first().str());
  llvm::sort(Keys);
  std::map<std::string, std::string> LeaderBad;
  for (const std::string &K : Keys)
    if (auto B = Bad.find(K); B != Bad.end())
      LeaderBad.try_emplace(Find(K), K + ": " + B->second);
  std::map<std::string, unsigned> Ids;
  for (const std::string &K : Keys) {
    if (llvm::StringRef(K).starts_with("ret:"))
      continue;
    const std::string Leader = Find(K);
    if (auto B = LeaderBad.find(Leader); B != LeaderBad.end()) {
      auto Own = Bad.find(K);
      S.WhyNot[K] = Own != Bad.end() ? Own->second
                                     : "it shares values with " + B->second;
      continue;
    }
    S.ClassOf[K] = Ids.try_emplace(Leader, Ids.size()).first->second;
  }
  if (Debug)
    for (const std::string &K : Keys) {
      if (auto C = S.ClassOf.find(K); C != S.ClassOf.end())
        llvm::errs() << "field-allocs: " << K << " class " << C->second
                     << "\n";
      else if (auto W = S.WhyNot.find(K); W != S.WhyNot.end())
        llvm::errs() << "field-allocs: " << K << " none: " << W->second
                     << "\n";
    }
}

std::optional<unsigned> fieldAllocClass(const FieldDecl *FD) {
  if (!active() || !FD || !dataPointer(FD->getType()))
    return std::nullopt;
  const State &S = state();
  // A field never assigned anywhere has no class either.
  auto It = S.ClassOf.find(fieldKey(FD));
  if (It == S.ClassOf.end())
    return std::nullopt;
  return It->second;
}

std::string fieldAllocWhy(const FieldDecl *FD) {
  if (!active() || !FD)
    return "";
  const State &S = state();
  auto It = S.WhyNot.find(fieldKey(FD));
  return It == S.WhyNot.end() ? "" : It->second;
}

} // namespace p05
