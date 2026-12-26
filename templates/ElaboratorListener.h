// -*- c++ -*-

/*

 Copyright 2019-2020 Alain Dargelas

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
 * File:   ElaboratorListener.h
 * Author: alaindargelas
 *
 * Created on May 6, 2020, 10:03 PM
 */

/// \file ElaboratorListener.h
/// UHDM's full elaboration. ElaboratorListener walks a design and gives each
/// instance of the TopModules() tree its own copy of what its definition
/// contains, binding names to the instance's nets, parameters, tasks and
/// functions. ElaboratorContext wraps it as the CloneContext that clone_tree()
/// and DeepClone() need. Include it to elaborate a design, or to clone.
#ifndef UHDM_ELABORATORLISTENER_H
#define UHDM_ELABORATORLISTENER_H

#include <uhdm/BaseClass.h>
#include <uhdm/VpiListener.h>

#include <map>
#include <unordered_set>
#include <vector>

namespace UHDM {

class ElaboratorContext;
class ElaboratorListener;
class Serializer;

/// VpiListener that elaborates a design in place.
///
/// Its constructor is private: make an ElaboratorContext and use its
/// m_elaborator member.
/// \code
/// ElaboratorContext context(&serializer, /*debug=*/false);
/// context.m_elaborator.listenDesigns(designs);   // vpiElaborated is now 1
/// \endcode
/// The definitions (AllModules()) are recorded by name. For each instance under
/// TopModules(), the contents of its definition (processes, continuous
/// assignments, tasks and functions, ...) are deep-cloned into the instance,
/// and the references in the clones are bound in instance scope. Packages and
/// classes are elaborated the same way. When the walk leaves the design, its
/// VpiElaborated() is set. New objects are made in, and owned by, the
/// Serializer.
class ElaboratorListener final : public VpiListener {
  friend function;
  friend task;
  friend gen_scope_array;

 public:
  /// The ElaboratorContext passed to DeepClone() while elaborating. The
  /// ElaboratorContext constructor sets it.
  void setContext(ElaboratorContext* context) { context_ = context; }
  /// When true (the default), each clone gets its own copies of typespecs (and
  /// of constants); when false, clones point at the original typespecs.
  void uniquifyTypespec(bool uniquify) { uniquifyTypespec_ = uniquify; }
  /// Whether typespecs are copied per clone; see uniquifyTypespec(bool).
  bool uniquifyTypespec() { return uniquifyTypespec_; }
  // Point every instance at its package's ONE elaborated copy of an imported
  // package task/function instead of deep-cloning it into each instance.
  // A package subroutine binds in package scope only, so the copies are
  // identical; on OpenTitan top_earlgrey they were 570k clones of 278
  // functions.  Off by default (keeps the historical model).
  /// When true, each instance points at its package's one elaborated copy of
  /// an imported package task or function instead of a clone of its own. Off by
  /// default.
  void sharePackageTaskFuncs(bool share) { sharePackageTaskFuncs_ = share; }
  /// Whether package tasks and functions are shared; off by default.
  bool sharePackageTaskFuncs() const { return sharePackageTaskFuncs_; }
  // The package-elaborated copy of a package task/function, if any.
  /// The package-elaborated copy of `tf` (the original or the copy itself), or
  /// nullptr when there is none (not a package subroutine, or the package is
  /// not elaborated yet).
  task_func* packageTaskFuncClone(const task_func* tf) const {
    auto it = packageTaskFuncClones_.find(tf);
    return it == packageTaskFuncClones_.end() ? nullptr : it->second;
  }
  /// When true, only bind references: definition contents are not cloned into
  /// instances (nor package tasks and functions). Default false.
  void bindOnly(bool bindOnly) { clone_ = !bindOnly; }
  /// Whether the elaborator only binds; see bindOnly(bool).
  bool bindOnly() { return !clone_; }
  /// Whether `name`, seen from the current scopes or in the class of the
  /// class_var `prefix` refers to, is a function (false for a task). True when
  /// `name` is not found.
  bool isFunctionCall(std::string_view name, const expr* prefix) const;
  /// The constructor's `muteErrors`. While it is set, entering a module_inst
  /// does not clone its definition's contents.
  bool muteErrors() { return muteErrors_; }
  /// Whether `name` is a task, as isFunctionCall() does for functions. True
  /// when `name` is not found.
  bool isTaskCall(std::string_view name, const expr* prefix) const;
  /// Set by VpiListener around a port's high conn: while set, the bind*()
  /// lookups skip the innermost scope, so names resolve in the instantiating
  /// one.
  void ignoreLastInstance(bool ignore) override {
    ignoreLastInstance_ = ignore;
  }

  // Bind to a net in the current instance
  /// The object `name` denotes in the net maps (nets, variables, interfaces,
  /// ...) of the scope stack, innermost first; nullptr when not found or when
  /// `name` is empty.
  any* bindNet(std::string_view name) const;

  // Bind to a net or parameter in the current instance
  // `ref`: the reference being bound.  A variable a block or subprogram
  // scope declares after it is not visible there yet, and the name is
  // looked up in the enclosing scopes instead.
  /// Like bindNet(), also looking at parameters and named components
  /// (instances, clocking blocks, ...). nullptr when not found.
  any* bindAny(std::string_view name, const any* ref = nullptr) const;
  // The enumeration literal `ref` names, of the type the front-end resolved
  // it to: `ref` is bound to a literal and typed by an enumeration type
  // with a literal of that name; null otherwise.  A VHDL literal several
  // types declare (LRM 4.5.3) is the one of the type its context requires;
  // binding the name again would select the first literal so spelled.
  /// The enum_const `ref` is bound to when its typespec declares a literal of
  /// that name, so cloning keeps it; nullptr otherwise.
  static const enum_const* boundEnumLiteral(const ref_obj* ref);
  // The instance being elaborated (top of the instance stack), or null.
  /// The innermost scope of the stack (an instance, package, class, ...), or
  /// nullptr.
  const any* currentInstance() const {
    return instStack_.empty() ? nullptr
                              : (const any*)std::get<0>(instStack_.back());
  }

  // Bind to a param in the current instance
  /// The parameter `name` denotes in the scope stack, innermost first; nullptr
  /// when not found or when `name` is empty.
  any* bindParam(std::string_view name) const;

  // Bind to a function or task in the current scope
  /// The task or function `name` in the scope stack, innermost first, then in
  /// the class of `prefix` and its base classes. nullptr when not found.
  any* bindTaskFunc(std::string_view name,
                    const class_var* prefix = nullptr) const;

  /// Records a cloned call to bind later, in bindScheduledTaskFunc(), once the
  /// tasks and functions of the scope are cloned.
  void scheduleTaskFuncBinding(tf_call* clone, const class_var* prefix) {
    scheduledTfCallBinding_.push_back(std::make_pair(clone, prefix));
  }
  /// Binds the calls recorded by scheduleTaskFuncBinding() to the task or
  /// function of that name and clears the list. Run when leaving a module_inst,
  /// interface_inst, package or class_defn.
  void bindScheduledTaskFunc();

  /// Name-to-object map of one scope (nets, parameters, tasks and functions,
  /// or other components).
  typedef std::map<std::string, const BaseClass*, std::less<>> ComponentMap;

  /// \name Elaboration callbacks
  /// The callbacks and steps of the elaboration; the walk calls them, they are
  /// not meant to be called directly.
  /// @{
  void enterAny(const any* object, vpiHandle handle) final;

  void leaveDesign(const design* object, vpiHandle handle) final;

  void enterModule_inst(const module_inst* object, vpiHandle handle) final;
  /// Clones the contents of the definition of instance `object` into it (not
  /// for a definition, nor in bindOnly() mode).
  void elabModule_inst(const module_inst* object, vpiHandle handle);
  void leaveModule_inst(const module_inst* object, vpiHandle handle) final;

  void enterInterface_inst(const interface_inst* object,
                           vpiHandle handle) final;
  void leaveInterface_inst(const interface_inst* object,
                           vpiHandle handle) final;

  void enterPackage(const package* object, vpiHandle handle) final;
  void leavePackage(const package* object, vpiHandle handle) final;

  void enterClass_defn(const class_defn* object, vpiHandle handle) final;
  /// Clones the contents of class `object` for elaboration (not in bindOnly()
  /// mode).
  void elabClass_defn(const class_defn* object, vpiHandle handle);
  void leaveClass_defn(const class_defn* object, vpiHandle handle) final;

  void enterGen_scope(const gen_scope* object, vpiHandle handle) final;
  void leaveGen_scope(const gen_scope* object, vpiHandle handle) final;

  void leaveRef_obj(const ref_obj* object, vpiHandle handle) final;
  void leaveBit_select(const bit_select* object, vpiHandle handle) final;
  void leaveIndexed_part_select(const indexed_part_select* object,
                                vpiHandle handle) final;
  void leavePart_select(const part_select* object, vpiHandle handle) final;
  void leaveVar_select(const var_select* object, vpiHandle handle) final;

  void enterFunction(const function* object, vpiHandle handle) final;
  void leaveFunction(const function* object, vpiHandle handle) final;

  void enterTask(const task* object, vpiHandle handle) final;
  void leaveTask(const task* object, vpiHandle handle) final;

  void enterForeach_stmt(const foreach_stmt* object, vpiHandle handle) final;
  void leaveForeach_stmt(const foreach_stmt* object, vpiHandle handle) final;

  void enterFor_stmt(const for_stmt* object, vpiHandle handle) final;
  void leaveFor_stmt(const for_stmt* object, vpiHandle handle) final;

  void enterBegin(const begin* object, vpiHandle handle) final;
  void leaveBegin(const begin* object, vpiHandle handle) final;

  void enterNamed_begin(const named_begin* object, vpiHandle handle) final;
  void leaveNamed_begin(const named_begin* object, vpiHandle handle) final;

  void enterFork_stmt(const fork_stmt* object, vpiHandle handle) final;
  void leaveFork_stmt(const fork_stmt* object, vpiHandle handle) final;

  void enterNamed_fork(const named_fork* object, vpiHandle handle) final;
  void leaveNamed_fork(const named_fork* object, vpiHandle handle) final;

  void enterMethod_func_call(const method_func_call* object,
                             vpiHandle handle) final;
  void leaveMethod_func_call(const method_func_call* object,
                             vpiHandle handle) final;
  /// @}

  /// Pushes a scope holding only `var`, so references to its name bind to it
  /// while a clone is made; popVar() pops it again when it is on top.
  void pushVar(any* var);
  void popVar(any* var);

 private:
  explicit ElaboratorListener(Serializer* serializer, bool debug = false,
                              bool muteErrors = false)
      : serializer_(serializer), debug_(debug), muteErrors_(muteErrors) {}

  void enterVariables(const variables* object, vpiHandle handle);

  void enterTask_func(const task_func* object, vpiHandle handle);
  void leaveTask_func(const task_func* object, vpiHandle handle);

  // Instance context stack
  typedef std::vector<std::tuple<const BaseClass*, ComponentMap, ComponentMap,
                                 ComponentMap, ComponentMap>>
      InstStack;
  InstStack instStack_;

  // Flat list of components (modules, udps, interfaces)
  ComponentMap flatComponentMap_;

  Serializer* serializer_ = nullptr;
  ElaboratorContext* context_ = nullptr;
  bool inHierarchy_ = false;
  bool debug_ = false;
  bool muteErrors_ = false;
  bool uniquifyTypespec_ = true;
  bool sharePackageTaskFuncs_ = false;
  std::map<const task_func*, task_func*> packageTaskFuncClones_;
  bool clone_ = true;
  bool ignoreLastInstance_ = false;
  std::vector<std::pair<tf_call*, const class_var*>> scheduledTfCallBinding_;

  friend class ElaboratorContext;
};

/// The CloneContext to pass to clone_tree() and DeepClone(), and the owner
/// of the elaborator. The generated DeepClone() code uses m_elaborator to bind
/// copied references, so cloning needs this class rather than a plain
/// CloneContext.
/// \code
/// ElaboratorContext ctx(&serializer, /*debug=*/false, /*muteErrors=*/true);
/// BaseClass* copy = clone_tree(obj, &ctx);
/// \endcode
class ElaboratorContext final : public CloneContext {
  UHDM_IMPLEMENT_RTTI(ElaboratorContext, CloneContext)

 public:
  /// \param serializer makes, and owns, every new object; must outlive them
  /// \param debug print elaboration traces to std::cout
  /// \param muteErrors see ElaboratorListener::muteErrors()
  explicit ElaboratorContext(Serializer* serializer, bool debug = false,
                             bool muteErrors = false)
      : CloneContext(serializer), m_elaborator(serializer, debug, muteErrors) {
    m_elaborator.setContext(this);
  }
  ~ElaboratorContext() final = default;

  /// The elaborator: walk designs with m_elaborator.listenDesigns().
  ElaboratorListener m_elaborator;
};

};  // namespace UHDM

#endif  // UHDM_ELABORATORLISTENER_H
