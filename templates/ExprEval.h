// -*- c++ -*-

/*

 Copyright 2019-2022 Alain Dargelas

 Licensed under the Apache License, Version 2.0 (the "License");
 you may not use this file except in compliance with the License.
 You may obtain a copy of the License at

 http://www.apache.org/licenses/LICENSE-2.0

 Unless required by applicable law or agreed to in writing, software
 distributed under the License is distributed on an "AS IS" BASIS,
 WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 See the License for the specific language governing permissions and
 limitations under the License.
 */

/*
 * File:   ExprEval.h
 * Author: alaindargelas
 *
 * Created on July 3, 2021, 8:03 PM
 */

/// \file ExprEval.h
/// Constant folding and expression utilities: reduce expressions to constants,
/// compute bit sizes, read the value of constants, resolve names and
/// hierarchical paths, and evaluate constant functions. Include it to fold the
/// parameters and other constant expressions of a design, standalone on a UHDM
/// tree (typically the elaborated one) or from a front end such as Surelog.
#ifndef UHDM_EXPREVAL_H
#define UHDM_EXPREVAL_H

#include <uhdm/containers.h>
#include <uhdm/uhdm_forward_decl.h>

#include <functional>
#include <iostream>
#include <map>
#include <sstream>

namespace UHDM {
class Serializer;
#ifndef SWIG
/// Client name lookup: the object `name` denotes, seen from scope `inst` and
/// expression `pexpr`, or nullptr when unknown. Installed with
/// ExprEval::setGetObjectFunctor(), setGetValueFunctor() or
/// setGetTypespecFunctor().
typedef std::function<any*(std::string_view name, const any* inst,
                           const any* pexpr)>
    GetObjectFunctor;

/// Client task/function lookup: the task or function `name` seen from scope
/// `inst`, or nullptr. Installed with ExprEval::setGetTaskFuncFunctor().
typedef std::function<task_func*(std::string_view name, const any* inst)>
    GetTaskFuncFunctor;
#endif
/* This UHDM extension offers expression reduction and other utilities that can
 be operating either:
 - standalone using UHDM fully elaborated tree
 - as a utility in a greater context, example: Surelog elaboration */

/// Expression evaluator: folds UHDM expressions into constants.
///
/// Make one ExprEval and call reduceExpr() on an expression, with the scope
/// (`inst`: a module_inst, package, gen_scope, design, ...) its names are
/// looked up in. Names are resolved in the param_assigns, parameters,
/// variables, nets and typespecs of that scope and of its VpiParent() chain;
/// `pkg::name` is resolved in the packages of the design. A client can add its
/// own lookup with the setGet...Functor() hooks.
///
/// Conventions shared by most members:
/// - `invalidValue` is an in/out flag: initialize it to false. It is set to
///   true when a value cannot be computed (unknown name, x/z bits, too wide,
///   ...). get_value() and get_uvalue() return 0 when it is already true.
/// - `inst` is the lookup scope; `pexpr` the expression or statement the
///   expression appears in, used to find function formals, locals and loop
///   variables. Either may be nullptr.
/// - `muteError`/`muteErrors` silences, for one call, the reports sent to the
///   Serializer's error handler.
/// - New objects (folded constants, ...) are made in the Serializer that owns
///   the input object, and are owned by it. Some inputs are updated in place
///   (e.g. a typespec attached to an assignment-pattern operation).
class ExprEval {
 public:
  /// \param muteError when true, this evaluator never reports errors to the
  /// Serializer's error handler, whatever the per-call arguments say.
  ExprEval(bool muteError = false) : m_muteError(muteError) {}
#ifndef SWIG
  /// True when nothing under typespec `tps` (nullptr included) is a name
  /// reference: no ref_obj, bit, part or var select, or hier_path.
  bool isFullySpecified(const typespec* tps);
  /* Computes the size in bits of an object {typespec, var, net, operation...}.
   */
  /// Size in bits of a typespec, or of the type of an object (variable, net,
  /// expression, ...). With `full` false only the last range is counted; with
  /// `full` true all ranges are. Returns 0 for nullptr; sets `invalidValue`
  /// when the size cannot be computed.
  uint64_t size(
      const any* typespec, bool& invalidValue, const any* inst,
      const any* pexpr,
      bool full /* false: use only last range size, true: use all ranges */,
      bool muteError = false);
#endif

  /// Same as the object overload, from VPI handles (`inst` and `pexpr` may be
  /// null). This is the overload SWIG exposes.
  uint64_t size(
      const vpiHandle typespec, bool& invalidValue, const vpiHandle inst,
      const vpiHandle pexpr,
      bool full /* false: use only last range size, true: use all ranges */,
      bool muteError = false);

#ifndef SWIG
  /// Operation types (vpiOpType values, e.g. vpiConcatOp) that reduceExpr()
  /// must leave as written: such an operation is returned unchanged. Replaces
  /// the previous list.
  void reduceExceptions(const std::vector<int32_t> operationTypes) {
    m_skipOperationTypes = operationTypes;
  }
  /* Tries to reduce any expression into a constant, returns the orignal
     expression if fails. If an invalid value is found in the process,
     invalidValue will be set to true */
  /// Folds `object` into a constant when it can (the central entry point).
  /// Returns a constant, usually a new one, on success. Otherwise returns the
  /// original expression or a partly reduced one, cast to expr*: test
  /// UhdmType() == uhdmconstant before reading a value. Returns nullptr when
  /// `object` is nullptr, and when the evaluation is abandoned (recursion too
  /// deep), with `invalidValue` set.
  expr* reduceExpr(const any* object, bool& invalidValue, const any* inst,
                   const any* pexpr, bool muteErrors = false);

  /// `reduced`, the fold of `orig`, at `orig`'s self-determined width, for a
  /// concatenation or replication operand (IEEE 1800-2017 11.6.1).  A left
  /// shift folds with every bit kept (`1'b1 << 8` is 9 bits, 256), but its
  /// self-determined width is its left operand's: 1 bit, 0.  Returns
  /// `reduced` unchanged otherwise.
  expr* atSelfDeterminedWidth(Serializer& s, const any* orig, expr* reduced,
                              const any* inst, const any* pexpr,
                              bool muteErrors = false);

  /* Reduce a constant function's condition / return expression.  Reduces
     with NO parent statement first (the cheap, historical lookup) and only
     retries with the statement when that produced no constant -- see
     reduceStmtExpr's comment in ExprEval.cpp. */
  /// reduceExpr() for the condition or return expression of a statement of a
  /// constant function: reduces with no parent first, and retries with `stmt`
  /// as parent only when the expression holds a hier_path and did not fold (so
  /// a member of a struct formal resolves).
  expr* reduceStmtExpr(const any* object, bool& invalidValue, const any* inst,
                       const any* stmt, bool muteErrors = false);

  /// Width in bits of one element of the type of `exp` (the element of a packed
  /// or unpacked array, the width of an integer type, ...), as used to index
  /// bit selects. 1 when unknown or when `exp` is nullptr.
  uint64_t getWordSize(const expr* exp, const any* inst, const any* pexpr);

  /// Unsigned value of a constant, parsed from its VpiValue(). 0 for nullptr, a
  /// non-constant or a value that does not parse; there is no validity flag, so
  /// prefer get_value() or get_uvalue().
  uint64_t getValue(const UHDM::expr* expr);

  /// The bits of constant `c` as a string of binary digits, most significant
  /// first (a binary constant is zero-extended to VpiSize()). Empty for
  /// nullptr.
  std::string toBinary(const UHDM::constant* c);

  /// The value of `name` seen from scope `inst`: looked up in the
  /// param_assigns, parameters and enum literals of `inst` and of its parents
  /// (`pkg::name` in package pkg), then reduced with reduceExpr() when it is an
  /// expression. Falls back to the value functor. Returns nullptr when not
  /// found, or when `inst` and `pexpr` are both nullptr. `checkLoop` is a loop
  /// guard: nullptr is returned when the value found is that object.
  any* getValue(std::string_view name, const any* inst, const any* pexpr,
                bool muteError = false, const any* checkLoop = nullptr);

  /// The object `name` declares, seen from `pexpr` then `inst`: first the
  /// variables, io_decls, parameters and loop variables of `pexpr` and its
  /// parents (class members and base classes included), then the nets,
  /// variables, param_assigns, typespecs and sub-scopes of `inst` and its
  /// parents up to the enclosing module_inst, then getValue(). Falls back to
  /// the object functor; nullptr when not found.
  any* getObject(std::string_view name, const any* inst, const any* pexpr,
                 bool muteError = false);

  /// Signed 64-bit value of a constant, an enum_var or a parameter. Sets
  /// `invalidValue` for any other object (nullptr included), for a constant
  /// wider than 64 bits and for a value that does not parse. With `strict`
  /// false, a binary constant that does not parse (e.g. x or z bits) is not
  /// flagged.
  int64_t get_value(bool& invalidValue, const UHDM::expr* expr,
                    bool strict = true);

  /// Unsigned 64-bit value of a constant or an enum_var; same rules as
  /// get_value().
  uint64_t get_uvalue(bool& invalidValue, const UHDM::expr* expr,
                      bool strict = true);

  /// Value of a constant as a long double: a real constant is parsed, any other
  /// constant goes through get_value(). Sets `invalidValue` for a non-constant.
  long double get_double(bool& invalidValue, const UHDM::expr* expr);

  /// Rewrites an assignment pattern assigned to struct type `tps` (or to an
  /// array of it) into a new pattern with one operand per struct member, in
  /// member order: member keys, `default:` and positional entries are resolved
  /// and nested patterns flattened. Both arms of a `?:` are processed in place.
  /// Returns `assignExpr` unchanged when it is not such a pattern or when an
  /// argument is nullptr. New objects are made in `s`.
  expr* flattenPatternAssignments(Serializer& s, const typespec* tps,
                                  expr* assignExpr);

  /// Writes `tree` as SystemVerilog-like source text to `out`, indented by
  /// `indent` spaces. Only some object kinds are printed; nothing for nullptr.
  void prettyPrint(Serializer& s, const any* tree, uint32_t indent,
                   std::ostream& out);

  /// The prettyPrint() text of `handle`; "NULL HANDLE" for nullptr.
  std::string prettyPrint(const UHDM::any* handle);

  /// Folds comparison operation `op` into a 1-bit constant when its operands
  /// reduce to constants; returns `op` otherwise.
  expr* reduceCompOp(operation* op, bool& invalidValue, const any* inst,
                     const any* pexpr, bool muteError = false);

  /// Bit `index_val` of the folded value of `op`, as a new 1-bit constant;
  /// nullptr when `op` does not fold to a constant.
  expr* reduceBitSelect(expr* op, uint32_t index_val, bool& invalidValue,
                        const any* inst, const any* pexpr,
                        bool muteError = false);

  /* Bit `index` of the packed value of a STRUCT assignment pattern (operands
     in member order, MSB member first -- or LSB first once
     reorderAssignmentPattern has reversed them, VpiReordered), as a 1-bit
     constant; nullptr when it cannot be folded. */
  /// Bit `index` of the packed value of struct assignment pattern `op`
  /// (operands in member order), as a new 1-bit constant; nullptr when it
  /// cannot be folded.
  constant* reduceStructPatternBitSelect(const operation* op, uint64_t index,
                                         const any* inst, const any* pexpr,
                                         bool muteError = false);

  /* The whole packed value of a STRUCT assignment pattern as a bit string,
     MSB first (same operand conventions as reduceStructPatternBitSelect);
     false when a member cannot be folded to known bits. */
  /// The packed value of struct assignment pattern `op` as a bit string, most
  /// significant bit first, in `bits`; false when a member does not fold to
  /// known bits.
  bool structPatternBits(const operation* op, std::string& bits,
                         const any* inst, const any* pexpr,
                         bool muteError = false);

  /// Helper of flattenPatternAssignments(): appends the operands of `ordered`
  /// to `flattened`, expanding nested patterns according to `fieldTypes`.
  void recursiveFlattening(Serializer& s, VectorOfany* flattened,
                           const VectorOfany* ordered,
                           std::vector<const typespec*> fieldTypes);

  /// What decodeHierPath() and hierarchicalSelector() return for a path: its
  /// VALUE, its TYPESPEC, or the MEMBER object it names.
  enum class ReturnType { VALUE, TYPESPEC, MEMBER };
  /// Resolves hierarchical path `path` (`a.b[2].c`): the first element with
  /// getObject(), the rest with hierarchicalSelector(). Returns what
  /// `returnType` asks for, or nullptr with `invalidValue` set when it cannot.
  any* decodeHierPath(hier_path* path, bool& invalidValue, const any* inst,
                      const any* pexpr, ReturnType returnType,
                      bool muteError = false);

  /// Follows the elements of `select_path` from index `level` on, starting at
  /// `object` (struct members, array elements, ...). Returns what `returnType`
  /// asks for; nullptr when `object` is nullptr or a step fails.
  any* hierarchicalSelector(std::vector<std::string>& select_path,
                            uint32_t level, UHDM::any* object,
                            bool& invalidValue, const any* inst,
                            const UHDM::any* pexpr, ReturnType returnType,
                            bool muteError = false);

  /// Scope stack used by evalFunc() and evalStmt().
  typedef std::vector<const instance*> Scopes;

  /// Evaluates a call of constant function `func` with arguments `args`,
  /// seen from scope `inst`, and returns its result, usually a constant.
  /// Returns nullptr with `invalidValue` set when `func` is nullptr or the call
  /// cannot be evaluated. The locals live in a scratch module_inst made in the
  /// Serializer of `func`.
  UHDM::expr* evalFunc(UHDM::function* func, std::vector<UHDM::any*>* args,
                       bool& invalidValue, const any* inst, UHDM::any* pexpr,
                       bool muteError = false);

  /// Evaluates one statement of the body of constant function `funcName` for
  /// evalFunc(), updating the values of the locals in `scopes`. The continue,
  /// break and return flags report control flow to the caller.
  void evalStmt(std::string_view funcName, Scopes& scopes, bool& invalidValue,
                bool& continue_flag, bool& break_flag, bool& return_flag,
                const any* inst, const UHDM::any* stmt,
                std::map<std::string, const typespec*>& local_vars,
                bool muteError = false);

  // Helper for begin/named_begin scope handling.  Variables declared in
  // the inner block must SHADOW any same-named outer variable for the
  // duration of the block: existing `param_assigns` entries are saved
  // and removed on entry, fresh ones are created by the body, then the
  // inner entries are wiped and the saved outer ones restored on exit.
  // Without this, `func[8:6] = y` in `const_func_shadow.v` reads the
  // innermost `y` value instead of the enclosing scope's `y`.
  /// Evaluates the statements of a begin or named_begin block for evalStmt();
  /// the block's variables shadow outer ones of the same name while it runs.
  void evalBlock_(std::string_view funcName, Scopes& scopes, bool& invalidValue,
                  bool& continue_flag, bool& break_flag, bool& return_flag,
                  VectorOfvariables* variables, VectorOfany* stmts,
                  std::map<std::string, const typespec*>& local_vars,
                  bool muteError);

  /// Constant-function helper: reduces `rhsexp` and stores it as the value of
  /// variable `lhs` (the name of `lhsexp` when `lhs` is empty) in the
  /// param_assigns of scope `inst`. `opType` is vpiAddOp, vpiSubOp, vpiMultOp
  /// or vpiDivOp for a compound assignment. Returns `invalidValue`.
  bool setValueInInstance(std::string_view lhs, any* lhsexp, expr* rhsexp,
                          bool& invalidValue, Serializer& s, const any* inst,
                          const any* scope_exp,
                          std::map<std::string, const typespec*>& local_vars,
                          int opType, bool muteError);
  /// Design whose packages resolve `pkg::name` lookups. Also set
  /// automatically when the VpiParent() chain of the lookup scope ends at a
  /// design.
  void setDesign(design* des) { m_design = des; }
  /* For Surelog or other UHDM clients to use the UHDM expr evaluator in their
   * context */
  /// Fallback of getObject(), called when UHDM's own lookup finds nothing.
  void setGetObjectFunctor(GetObjectFunctor func) { getObjectFunctor = func; }
  /// Fallback of getValue(), called when UHDM's own lookup finds nothing.
  void setGetValueFunctor(GetObjectFunctor func) { getValueFunctor = func; }
  /* Resolves a name to its DECLARED typespec (not its value). Used to navigate
   * struct/packed member layouts of parameters whose value is a typespec-less
   * assignment-pattern operation. Kept separate from getValue to avoid
   * polluting value resolution. */
  /// Lookup of the declared typespec of a name (not its value), used for the
  /// struct layout of parameters whose value carries no typespec.
  void setGetTypespecFunctor(GetObjectFunctor func) {
    getTypespecFunctor = func;
  }
  /// Lookup consulted first by getTaskFunc().
  void setGetTaskFuncFunctor(GetTaskFuncFunctor func) {
    getTaskFuncFunctor = func;
  }

  /// The task or function `name` (`pkg::name` included) visible from scope
  /// `inst`: the task/function functor first, then the Task_funcs() of `inst`
  /// and its parents. nullptr when not found or when `inst` is nullptr.
  UHDM::task_func* getTaskFunc(std::string_view name, const any* inst);

  /// Splits `str` at each occurrence of `multichar_separator` (e.g. "::"). The
  /// views point into `str`. Empty for an empty `str`.
  std::vector<std::string_view> tokenizeMulti(
      std::string_view str, std::string_view multichar_separator);
#endif
 private:
  GetObjectFunctor getObjectFunctor = nullptr;
  GetObjectFunctor getValueFunctor = nullptr;
  GetObjectFunctor getTypespecFunctor = nullptr;
  GetTaskFuncFunctor getTaskFuncFunctor = nullptr;
  const UHDM::design* m_design = nullptr;
  bool m_muteError = false;
  // Name of the block (or function) a `disable` statement inside a constant
  // function being evaluated targets; non-empty while it unwinds to it.
  std::string m_disableTarget;
  std::vector<int32_t> m_skipOperationTypes;
};

#ifndef SWIG
/// Debug helper: prints the ExprEval::prettyPrint() text of `handle` to
/// std::cout and returns it; "NULL HANDLE" for nullptr.
std::string vPrint(UHDM::any* handle);
#endif

}  // namespace UHDM

#endif
