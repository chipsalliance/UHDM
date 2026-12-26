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
 * File:   SynthSubset.h
 * Author: alaindargelas
 *
 * Created on Feb 16, 2022, 9:03 PM
 */

/// \file SynthSubset.h
/// SynthSubset: finds, reports and optionally removes the constructs of a
/// design that synthesis does not support. The uhdm-lint tool runs it.
#ifndef SYNTH_SUBSET_H
#define SYNTH_SUBSET_H

#include <uhdm/VpiListener.h>

#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace UHDM {
class Serializer;
/// VpiListener that collects the non-synthesizable objects of a design.
/// Walk the design with listenDesigns(): each object found is added to the set
/// given to the constructor and, with `reportErrors`, reported as
/// UHDM_NON_SYNTHESIZABLE through the Serializer's error handler. Then call
/// filterNonSynthesizable() to remove them from the design, or report() to
/// print them.
class SynthSubset final : public VpiListener {
 public:
  // Reports the non-synthesizable constructs of a design and, with
  // filterNonSynthesizable(), removes them.  Assertions (assert, assume,
  // cover, restrict, properties, sequences, sampled value functions) and the
  // display and severity tasks ($display, $write, $info, $warning, $error,
  // $fatal, $finish) are kept.  In a VHDL design unit, a process with a timed
  // or bare wait, file, access, real and time objects, shared variables and
  // every statement using one of them, now or a non-synthesizable system
  // call are dropped.  A statement writing anything else (a signal, a port,
  // a variable, a function's result) is kept instead, with the objects it
  // uses and their other uses: dropping it would leave its target undriven.
  // A process with a timed or bare wait, or an oscillator, is kept when it
  // drives a port or a signal something kept reads.  allowFormal is accepted
  // for compatibility: assertions are always kept.
  /// \param serializer owns the design; removal makes new objects in it
  /// \param nonSynthesizableObjects receives the objects found; must outlive
  /// the listener
  /// \param des the design walked
  /// \param reportErrors report each object through the error handler
  /// \param allowFormal ignored: assertions are always kept
  SynthSubset(Serializer* serializer,
              std::set<const any*>& nonSynthesizableObjects, design* des,
              bool reportErrors, bool allowFormal);
  ~SynthSubset() override = default;
  /// Removes the objects found by the walk from the design (call it after
  /// listenDesigns()): a statement is erased from its block, or replaced by an
  /// empty begin where a single statement is expected; the VHDL drops are
  /// applied too.
  void filterNonSynthesizable();
  /// Prints the dump (as uhdm-dump does) of each object found to `out`.
  void report(std::ostream& out);

 private:
  void leaveAny(const any* object, vpiHandle handle) override;
  void leaveSys_task_call(const sys_task_call* object,
                          vpiHandle handle) override;

  void leaveSys_func_call(const sys_func_call* object,
                          vpiHandle handle) override;

  void leaveTask(const task* object, vpiHandle handle) override;

  void leaveClass_typespec(const class_typespec* object,
                           vpiHandle handle) override;

  void leaveClass_var(const class_var* object, vpiHandle handle) override;

  void reportError(const any* object);
  void mark(const any* object);
  bool reportedParent(const any* object);

  void removeFromVector(VectorOfany* vec, const any* object);
  void removeFromStmt(any* parent, const any* object);
  // The statement a removed one leaves behind: an empty begin.
  any* makeRemovedStmt(const any* object);
  void scheduleRemoval(const any* object);

  // VHDL: what synthesis does not model is dropped -- a
  // process with a timed or bare wait, a file, access or real / time object,
  // and any statement or concurrent assignment that uses one, `now` or a
  // non-synthesizable system call.  Collected while listening, applied by
  // filterNonSynthesizable().
  bool inVhdlDesignUnit(const any* object);
  bool inVhdlLibraryUnit(const any* object);
  // True for an object of a subprogram an IEEE / STD package only declares
  // (std.env's GETENV, EPOCH, ...), which the tool implements.
  bool inVhdlLibraryDeclaration(const any* object);
  void leaveVhdl(const any* object);
  struct VhdlDrop {
    enum Kind { None, Process, Stmt, Assign } kind = None;
    const any* target = nullptr;
  };
  VhdlDrop vhdlDropTarget(const any* object);
  void dropVhdlStmt(const any* object, const std::string& why);
  bool inDroppedProcess(const any* object) const;
  void reportDropped(const any* object, const std::string& why);
  void filterVhdl();
  void leaveDesign(const design* object, vpiHandle handle) override;
  std::set<const any*> vhdlDeclsReported_;
  std::map<const any*, bool> vhdlUnit_;
  std::set<const any*> vhdlDecls_;
  std::vector<const any*> vhdlDeclOrder_;
  std::vector<const ref_obj*> vhdlRefs_;
  std::vector<const any*> vhdlScopes_;
  // The subprograms the VHDL calls name.
  std::vector<const any*> vhdlCalled_;
  std::set<std::string> vhdlReported_;
  // `now`, a non-synthesizable system call or a timed or bare wait, and
  // why; an oscillator (a delayed self-assignment), and why.
  std::vector<std::pair<const any*, std::string>> vhdlEvents_;
  std::vector<std::pair<const any*, std::string>> vhdlOscillators_;
  std::set<const any*> vhdlDroppedProcesses_;
  std::set<const any*> vhdlDroppedAssigns_;
  std::set<const any*> vhdlDroppedStmts_;

  Serializer* serializer_ = nullptr;
  std::set<const any*>& nonSynthesizableObjects_;
  std::set<std::string, std::less<>> nonSynthSysCalls_;
  design* design_;
  bool reportErrors_;
  std::vector<std::pair<VectorOfany*, const any*>>
      m_scheduledFilteredObjectsInVector;
  std::vector<std::pair<any*, const any*>> m_scheduledFilteredObjectsInStmt;
};

}  // namespace UHDM

#endif
