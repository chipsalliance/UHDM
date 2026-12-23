/*
 Copyright 2026 Alain Dargelas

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

// UhdmLint on module instances whose continuous assignments are few or
// incomplete.

#include <memory>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm/UhdmLint.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

namespace {

// Lints one top module holding `count` continuous assignments; with
// `withLhs`, each drives `n`.
void lintContAssigns(size_t count, bool withLhs) {
  std::unique_ptr<Serializer> s(new Serializer);
  design* d = s->MakeDesign();
  d->VpiName("d");
  module_inst* m = s->MakeModule_inst();
  m->VpiName("work@m");
  m->VpiDefName("work@m");
  m->VpiFullName("work@m");
  m->VpiTop(true);
  m->VpiTopModule(true);
  m->VpiParent(d);
  d->TopModules(s->MakeModule_instVec());
  d->TopModules()->push_back(m);
  m->Cont_assigns(s->MakeCont_assignVec());
  for (size_t i = 0; i < count; ++i) {
    cont_assign* ca = s->MakeCont_assign();
    ca->VpiParent(m);
    if (withLhs) {
      ref_obj* lhs = s->MakeRef_obj();
      lhs->VpiName("n");
      lhs->VpiParent(ca);
      ca->Lhs(lhs);
    }
    m->Cont_assigns()->push_back(ca);
  }
  std::vector<vpiHandle> designs{s->MakeUhdmHandle(uhdmdesign, d)};
  UhdmLint lint(s.get(), d);
  lint.listenDesigns(designs);
}

// An empty list (Surelog#4718: a strength and a delay on one assignment once
// left the list empty) must not wrap `size() - 1` around.
TEST(UhdmLint, EmptyContAssignList) {
  EXPECT_NO_THROW(lintContAssigns(0, true));
}

TEST(UhdmLint, OneContAssign) { EXPECT_NO_THROW(lintContAssigns(1, true)); }

TEST(UhdmLint, SeveralContAssigns) {
  EXPECT_NO_THROW(lintContAssigns(3, true));
}

// An assignment without a left-hand side is skipped, not dereferenced.
TEST(UhdmLint, ContAssignWithoutLhs) {
  EXPECT_NO_THROW(lintContAssigns(2, false));
}

// The names of the functions UhdmLint reports as undefined, for one
// definition `work@m` (instantiated once) whose always block calls `f()`:
// under a generate if when `underGenerate`, else directly.  With `taken`, the
// instance also holds the elaborated copy of the generate block, with the
// same call at the same place.
std::vector<std::string> undefinedCalls(bool underGenerate,
                                        bool taken = false) {
  std::unique_ptr<Serializer> s(new Serializer);
  std::vector<std::string> reported;
  s->SetErrorHandler(
      [&](ErrorType type, const std::string& msg, const any*, const any*) {
        if (type == ErrorType::UHDM_UNDEFINED_TASK_FUNC)
          reported.push_back(msg);
      });
  design* d = s->MakeDesign();
  d->VpiName("d");
  module_inst* def = s->MakeModule_inst();
  def->VpiName("work@m");
  def->VpiDefName("work@m");
  def->VpiParent(d);
  d->AllModules(s->MakeModule_instVec());
  d->AllModules()->push_back(def);
  always* proc = s->MakeAlways();
  func_call* call = s->MakeFunc_call();
  call->VpiName("f");
  call->VpiFile("m.sv");
  call->VpiLineNo(3);
  call->VpiColumnNo(5);
  call->VpiParent(proc);
  proc->Stmt(call);
  if (underGenerate) {
    // `if (P) begin : g function f; ... endfunction always f(); end`: the
    // definition's generate tree keeps no function of its blocks.
    gen_if_else* gen = s->MakeGen_if_else();
    gen->VpiParent(def);
    named_begin* blk = s->MakeNamed_begin();
    blk->VpiName("g");
    blk->VpiParent(gen);
    gen->VpiStmt(blk);
    blk->Stmts(s->MakeAnyVec());
    blk->Stmts()->push_back(proc);
    proc->VpiParent(blk);
    def->Gen_stmts(s->MakeGen_stmtVec());
    def->Gen_stmts()->push_back(gen);
  } else {
    proc->VpiParent(def);
    def->Process(s->MakeProcess_stmtVec());
    def->Process()->push_back(proc);
  }
  module_inst* top = s->MakeModule_inst();
  top->VpiName("m");
  top->VpiDefName("work@m");
  top->VpiFullName("m");
  top->VpiTop(true);
  top->VpiTopModule(true);
  top->VpiParent(d);
  d->TopModules(s->MakeModule_instVec());
  d->TopModules()->push_back(top);
  if (taken) {
    gen_scope_array* ga = s->MakeGen_scope_array();
    ga->VpiName("g");
    ga->VpiParent(top);
    gen_scope* gs = s->MakeGen_scope();
    gs->VpiParent(ga);
    ga->Gen_scopes(s->MakeGen_scopeVec());
    ga->Gen_scopes()->push_back(gs);
    always* eproc = s->MakeAlways();
    eproc->VpiParent(gs);
    func_call* ecall = s->MakeFunc_call();
    ecall->VpiName("f");
    ecall->VpiFile("m.sv");
    ecall->VpiLineNo(3);
    ecall->VpiColumnNo(5);
    ecall->VpiParent(eproc);
    eproc->Stmt(ecall);
    gs->Process(s->MakeProcess_stmtVec());
    gs->Process()->push_back(eproc);
    top->Gen_scope_arrays(s->MakeGen_scope_arrayVec());
    top->Gen_scope_arrays()->push_back(ga);
  }
  std::vector<vpiHandle> designs{s->MakeUhdmHandle(uhdmdesign, d)};
  UhdmLint lint(s.get(), d);
  lint.listenDesigns(designs);
  return reported;
}

// A call nothing declares is reported.
TEST(UhdmLint, UndefinedCall) {
  EXPECT_EQ(undefinedCalls(false), std::vector<std::string>{"f"});
}

// Under a generate construct of the definition, the call may name a function
// of its generate block, which that tree does not keep (Surelog#4857).
TEST(UhdmLint, CallUnderDefinitionGenerate) {
  EXPECT_TRUE(undefinedCalls(true).empty());
}

// The elaborated copy of a taken branch is still checked, though the
// definition's copy of the same call, at the same place, was skipped first.
TEST(UhdmLint, CallUnderTakenGenerate) {
  EXPECT_EQ(undefinedCalls(true, true), std::vector<std::string>{"f"});
}

}  // namespace
