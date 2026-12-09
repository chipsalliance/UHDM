// -*- mode: c++; c-basic-offset: 2; indent-tabs-mode: nil; -*-

#include <set>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

namespace {
// A design `name` with one package holding function `fname`, and a call
// to that function in the package's parameter.
design* buildDesign(Serializer& s, std::string_view name,
                    std::string_view fname) {
  design* d = s.MakeDesign();
  d->VpiName(name);
  package* p = s.MakePackage();
  p->VpiName(std::string(name) + "_pkg");
  p->VpiParent(d);
  function* f = s.MakeFunction();
  f->VpiName(fname);
  f->VpiParent(p);
  VectorOftask_func* tfs = s.MakeTask_funcVec();
  tfs->push_back(f);
  p->Task_funcs(tfs);
  func_call* c = s.MakeFunc_call();
  c->VpiName(fname);
  c->Function(f);
  parameter* prm = s.MakeParameter();
  prm->VpiName("P");
  prm->VpiParent(p);
  c->VpiParent(prm);
  param_assign* pa = s.MakeParam_assign();
  pa->Lhs(prm);
  pa->Rhs(c);
  pa->VpiParent(p);
  VectorOfparam_assign* pas = s.MakeParam_assignVec();
  pas->push_back(pa);
  p->Param_assigns(pas);
  VectorOfpackage* ps = s.MakePackageVec();
  ps->push_back(p);
  d->AllPackages(ps);
  return d;
}

const function* calledFunction(const design* d) {
  const package* p = d->AllPackages()->at(0);
  const param_assign* pa = p->Param_assigns()->at(0);
  return any_cast<const func_call*>(pa->Rhs())->Function();
}
}  // namespace

TEST(RestoreAppendTest, KeepsBothModelsAndTheirReferences) {
  const std::string lib = testing::TempDir() + "/restore_append_lib.uhdm";
  {
    Serializer s;
    buildDesign(s, "lib", "lib_fn");
    s.Save(lib);
  }

  Serializer s;
  design* mine = buildDesign(s, "main", "main_fn");
  const std::vector<vpiHandle> restored = s.RestoreAppend(lib);
  ASSERT_EQ(restored.size(), 1);
  const design* libd = (const design*)((uhdm_handle*)restored[0])->object;
  ASSERT_NE(libd, mine);
  EXPECT_EQ(libd->VpiName(), "lib");

  // The serializer's own model is untouched.
  EXPECT_EQ(mine->VpiName(), "main");
  EXPECT_EQ(calledFunction(mine)->VpiName(), "main_fn");
  EXPECT_EQ(calledFunction(mine),
            mine->AllPackages()->at(0)->Task_funcs()->at(0));

  // The appended one refers to its own objects, not to the ones at the same
  // index in the serializer it was appended to.
  const package* lp = libd->AllPackages()->at(0);
  EXPECT_EQ(lp->VpiName(), "lib_pkg");
  EXPECT_EQ(lp->VpiParent(), libd);
  EXPECT_EQ(calledFunction(libd), lp->Task_funcs()->at(0));
  EXPECT_EQ(calledFunction(libd)->VpiName(), "lib_fn");
  EXPECT_EQ(lp->Param_assigns()->at(0)->Lhs()->VpiParent(), lp);

  // Every object keeps a distinct id.
  std::set<uint32_t> ids;
  size_t n = 0;
  for (const auto& [obj, index] : s.AllObjects()) {
    ids.insert(obj->UhdmId());
    n++;
  }
  EXPECT_EQ(ids.size(), n);

  // The combined model saves and restores whole.
  const std::string both = testing::TempDir() + "/restore_append_both.uhdm";
  s.Save(both);
  Serializer r;
  const std::vector<vpiHandle> again = r.Restore(both);
  ASSERT_EQ(again.size(), 2);
  std::set<std::string> fns;
  for (vpiHandle h : again) {
    const design* d = (const design*)((uhdm_handle*)h)->object;
    fns.emplace(calledFunction(d)->VpiName());
  }
  EXPECT_EQ(fns, (std::set<std::string>{"lib_fn", "main_fn"}));
}
