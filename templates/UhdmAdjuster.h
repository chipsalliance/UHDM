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
 * File:   UhdmAdjuster.h
 * Author: alaindargelas
 *
 * Created on Nov 29, 2022, 9:03 PM
 */

/// \file UhdmAdjuster.h
/// UhdmAdjuster: in-place fix-ups of an elaborated design (expression sizes,
/// constant folding, package function binding).
#ifndef UHDM_ADJUSTER_H
#define UHDM_ADJUSTER_H

#include <uhdm/VpiListener.h>

namespace UHDM {
class Serializer;
/// VpiListener that adjusts an elaborated design in place. Walk it with
/// listenDesigns(). In the instance tree (the uhdmall* definitions are
/// skipped) it:
/// - sizes unsized constants ('0, '1, ...) to the width of their context;
/// - makes the expressions of a case statement as wide as the widest one;
/// - replaces by their value the operations (but concatenations, assignment
///   patterns and ~), $bits, $size, $high, $low, $left and $right calls, case
///   items and return values that ExprEval folds to constants;
/// - binds a `pkg::f()` call to function f of package pkg.
/// New objects are made in, and owned by, the Serializer.
class UhdmAdjuster final : public VpiListener {
 public:
  /// \param serializer makes the new objects
  /// \param des the design walked; its packages resolve `pkg::f()` calls
  UhdmAdjuster(Serializer* serializer, design* des)
      : serializer_(serializer), design_(des) {}

 private:
  void leaveCase_stmt(const case_stmt* object, vpiHandle handle) final;
  void leaveOperation(const operation* object, vpiHandle handle) final;
  void leaveSys_func_call(const sys_func_call* object, vpiHandle handle) final;
  void leaveFunc_call(const func_call* object, vpiHandle handle) final;
  void leaveConstant(const constant* object, vpiHandle handle) final;
  void enterModule_inst(const module_inst* object, vpiHandle handle) final;
  void leaveModule_inst(const module_inst* object, vpiHandle handle) final;
  void enterPackage(const package* object, vpiHandle handle) final;
  void leavePackage(const package* object, vpiHandle handle) final;
  void leaveCase_item(const case_item* object, vpiHandle handle) final;
  void enterGen_scope(const gen_scope* object, vpiHandle handle) final;
  void leaveGen_scope(const gen_scope* object, vpiHandle handle) final;
  void leaveReturn_stmt(const return_stmt* object, vpiHandle) final;
  void enterPort(const port* object, vpiHandle handle) final;
  void ignoreLastInstance(bool ignore) final;
  // The scope an expression is evaluated in: the innermost instance,
  // package or generate scope, but the one that instantiates a port's
  // instance for the port's high conn, whose names are the instantiating
  // scope's.
  const scope* currentInstance() const;
  const any* resize(const any* object, int32_t maxsize, bool is_unsigned);
  void updateParentWithReducedExpression(const any* object, const any* parent);
  Serializer* serializer_ = nullptr;
  design* design_ = nullptr;
  // The instances, packages and generate scopes being walked, innermost
  // last.
  std::vector<const scope*> scopes_;
  // The instance of the port being walked, and whether its high conn is.
  const any* portOwner_ = nullptr;
  bool inHighConn_ = false;
};

}  // namespace UHDM

#endif
