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

}  // namespace
