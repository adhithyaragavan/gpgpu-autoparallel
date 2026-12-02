// Phase 3.2: field-sensitive allocation classes (-field-allocs).
//
// Under -whole-program every assignment to a struct's pointer field is in
// the inputs. A pointer field whose every value is a fresh allocation
// (malloc and the like, or a call of a function that only ever returns
// one), null, or the value of another such field, points only into the
// allocations of its class: the fields it is copied to and from. Two field
// paths whose last pointer fields are in different classes never overlap,
// and neither overlaps a named object (allocations are never variables).
//
// A field is in no class (unknown) when any value it gets is something else
// (a local or global pointer, an address, a parameter, an assignment to
// anything but another pointer field, a call of a function without a
// visible body or one returning something else), when its address is
// taken, when it is a union member, or when an object holding it may be
// written by code that doesn't name it: the destination of a char store
// through a pointer; of a non-const pointer argument of a function without
// a body (other than free, realloc, memset and bzero), of the pointer
// arguments of a scanf or an unprototyped function, or of a call through a
// pointer when a function of its type without a body has its address
// taken; or of a conversion of a record or raw pointer to a pointer to
// pointers (`*(double **)s = p`, which C allows for a first member). Each
// destination is traced back through casts, locals, parameters (every
// call, and every indirect call for a function whose address is taken),
// void/char pointer fields, globals and returns; reaching a pointer to a
// record makes its fields unknown (every record of that name). A
// destination that can't be traced makes the analysis give no answers.
//
// Assumed, as Clang's and GCC's struct-path type-based alias analysis
// assume: an object of one struct type is never accessed through a member
// of another (a pointer converted to void * and back to another struct
// type's pointer is never used on the wrong kind of object). Field keys are
// record and field names, so the classes span every input; two records
// with one name in different files share their facts (only ever coarser).
#ifndef P05_ANALYSIS_FIELDALLOCS_H
#define P05_ANALYSIS_FIELDALLOCS_H

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"

#include <optional>
#include <string>

namespace p05 {

/// -field-allocs (Phase 3.2; default on). Only with -whole-program.
bool fieldAllocsFromFlags();

/// Add one input's facts (every function body and initializer in Ctx). An
/// input with errors makes the analysis give no answers.
void scanFieldAllocs(clang::ASTContext &Ctx);

/// An input could not be parsed: no answers.
void markFieldAllocsBroken();

/// Resolve the classes once every input is scanned. Until then (and with
/// the flag off, or without -whole-program) nothing has a class.
void finishFieldAllocs();

/// The class of the allocations FD's values point into, or nullopt.
std::optional<unsigned> fieldAllocClass(const clang::FieldDecl *FD);

/// Why FD has no class (for the report), or empty.
std::string fieldAllocWhy(const clang::FieldDecl *FD);

} // namespace p05

#endif
