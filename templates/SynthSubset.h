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

#ifndef SYNTH_SUBSET_H
#define SYNTH_SUBSET_H

#include <uhdm/VpiListener.h>

#include <iostream>
#include <map>
#include <set>
#include <string>
#include <sstream>
#include <vector>
#include <utility>

namespace UHDM {
class Serializer;
class SynthSubset final : public VpiListener {
 public:
  // synligCompat (the default, for Synlig): also rewrite the model around
  // Yosys / Synlig limitations, report assertions as non-synthesizable unless
  // allowFormal, drop $display / $error / $finish from initial blocks, and
  // replace a removed statement with a $display stub.
  // !synligCompat (Surelog's -synth): report and remove the non-synthesizable
  // constructs only.  Assertions (assert, assume, cover, restrict, properties,
  // sequences, sampled value functions) and the display and severity tasks
  // ($display, $write, $info, $warning, $error, $fatal, $finish) are kept
  // everywhere, and the model is not rewritten.
  SynthSubset(Serializer* serializer,
              std::set<const any*>& nonSynthesizableObjects, design* des,
              bool reportErrors, bool allowFormal, bool synligCompat = true);
  ~SynthSubset() override = default;
  void filterNonSynthesizable();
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

  // Apply some rewrite rule for Yosys limitations
  void leaveFor_stmt(const for_stmt* object, vpiHandle handle) override;

  // Apply some rewrite rule for Yosys limitations
  void leaveAlways(const always* object, vpiHandle handle) override;

  // Apply some rewrite rule for Synlig limitations
  void leaveRef_typespec(const ref_typespec* object, vpiHandle handle) override;

  // Signed/Unsigned port transform to allow Yosys to Synthesize
  void leavePort(const port* object, vpiHandle handle) override;

  // Typespec substitution to allow Yosys to perform RAM  Inference
  void leaveArray_var(const array_var* object, vpiHandle handle) override;

  // Remove Typespec information on allModules to allow Yosys to perform RAM Inference
  void leaveLogic_net(const logic_net* object, vpiHandle handle) override;

  void reportError(const any* object);
  void mark(const any* object);
  bool reportedParent(const any* object);

  void sensitivityListRewrite(const always* object, vpiHandle handle);
  void blockingToNonBlockingRewrite(const always* object, vpiHandle handle);

  void removeFromVector(VectorOfany* vec, const any* object);
  void removeFromStmt(any* parent, const any* object);
  sys_func_call* makeStubDisplayStmt(const any* object);
  // The statement a removed one leaves behind: the Synlig $display stub, or
  // an empty begin.
  any* makeRemovedStmt(const any* object);
  void scheduleRemoval(const any* object);

  // VHDL (!synligCompat_): what synthesis does not model is dropped -- a
  // process with a timed or bare wait, a file, access or real / time object,
  // and any statement or concurrent assignment that uses one, `now` or a
  // non-synthesizable system call.  Collected while listening, applied by
  // filterNonSynthesizable().
  bool inVhdlDesignUnit(const any* object);
  void leaveVhdl(const any* object);
  void dropVhdlStmt(const any* object, const std::string& why);
  void reportDropped(const any* object, const std::string& why);
  void filterVhdl();
  std::map<const any*, bool> vhdlUnit_;
  std::set<const any*> vhdlDecls_;
  std::vector<const any*> vhdlDeclOrder_;
  std::vector<const ref_obj*> vhdlRefs_;
  std::vector<const any*> vhdlScopes_;
  std::set<const any*> vhdlDroppedProcesses_;
  std::set<const any*> vhdlDroppedAssigns_;
  std::set<const any*> vhdlDroppedStmts_;

  Serializer* serializer_ = nullptr;
  std::set<const any*>& nonSynthesizableObjects_;
  std::set<std::string, std::less<>> nonSynthSysCalls_;
  design* design_;
  bool reportErrors_;
  bool allowFormal_;
  bool synligCompat_;
  std::vector<std::pair<VectorOfany*, const any*>> m_scheduledFilteredObjectsInVector;
  std::vector<std::pair<any*, const any*>> m_scheduledFilteredObjectsInStmt;
};

}  // namespace UHDM

#endif
