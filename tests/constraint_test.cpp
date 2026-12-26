// -*- mode: c++; c-basic-offset: 2; indent-tabs-mode: nil; -*-
/*
 (c) 2026 The UHDM authors.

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

// The SystemVerilog constraint model (IEEE 1800-2017 37.29, 37.32 and 37.36;
// issue #185): the class below is built in memory, checked through the C++
// API and through VPI, and saved and restored.
//
//   virtual class Packet;
//     rand int len;
//     randc bit [3:0] kind;
//     rand bit flag;
//     rand int data[4];
//     int mode;
//     constraint c_rel { len > 2; len < 100; }
//     constraint c_inside { len inside {[2:10], 64}; }
//     constraint c_dist { len dist {2 := 5, [3:10] :/ 20}; }
//     constraint c_ifelse { if (mode == 0) len < 10; else { len >= 10; } }
//     constraint c_impl { flag -> kind != 0; }
//     constraint c_foreach { foreach (data[i]) data[i] < len; }
//     constraint c_order { solve flag before len; }
//     constraint c_soft { soft len == 8; soft kind dist {0 := 1}; }
//     constraint c_disable { disable soft len; }
//     static constraint c_static { mode == 0; }  // constraint_mode(0)
//     extern constraint c_extern;
//     pure constraint c_pure;
//   endclass
//   constraint Packet::c_extern { len != 0; }

#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "test_util.h"
#include "uhdm/uhdm.h"
#include "uhdm/vpi_uhdm.h"
#include "uhdm/vpi_visitor.h"

using namespace UHDM;

namespace {

// Builds the class of the file comment; returns the design handle.
class PacketBuilder {
 public:
  explicit PacketBuilder(Serializer* s) : s_(s) {}

  vpiHandle Build() {
    design* d = s_->MakeDesign();
    d->VpiName("design1");
    VectorOfclass_defn* classes = s_->MakeClass_defnVec();
    d->AllClasses(classes);

    cls_ = s_->MakeClass_defn();
    cls_->VpiName("Packet");
    cls_->VpiVirtual(true);  // a pure constraint needs an abstract class
    cls_->VpiParent(d);
    classes->push_back(cls_);

    VectorOfvariables* vars = s_->MakeVariablesVec();
    cls_->Variables(vars);
    len_ = s_->MakeInt_var();
    len_->VpiName("len");
    len_->VpiRandType(vpiRand);
    len_->VpiIsRandomized(true);
    kind_ = s_->MakeBit_var();
    kind_->VpiName("kind");
    kind_->VpiRandType(vpiRandC);
    kind_->VpiIsRandomized(true);
    flag_ = s_->MakeBit_var();
    flag_->VpiName("flag");
    flag_->VpiRandType(vpiRand);
    flag_->VpiIsRandomized(true);
    data_ = s_->MakeArray_var();
    data_->VpiName("data");
    data_->VpiArrayType(vpiStaticArray);
    data_->VpiRandType(vpiRand);
    data_->VpiIsRandomized(true);
    mode_ = s_->MakeInt_var();
    mode_->VpiName("mode");
    mode_->VpiRandType(vpiNotRand);
    for (variables* v :
         std::vector<variables*>{len_, kind_, flag_, data_, mode_}) {
      v->VpiParent(cls_);
      vars->push_back(v);
    }

    constraints_ = s_->MakeConstraintVec();
    cls_->Constraints(constraints_);

    // constraint c_rel { len > 2; len < 100; }
    {
      VectorOfany* items = NewConstraint("c_rel");
      items->push_back(Binary(vpiGtOp, Ref(len_), Int(2)));
      items->push_back(Binary(vpiLtOp, Ref(len_), Int(100)));
    }
    // constraint c_inside { len inside {[2:10], 64}; }
    {
      VectorOfany* items = NewConstraint("c_inside");
      operation* op = Op(vpiInsideOp);
      op->Operands()->push_back(Ref(len_));
      op->Operands()->push_back(Range(2, 10));
      op->Operands()->push_back(Int(64));
      items->push_back(op);
    }
    // constraint c_dist { len dist {2 := 5, [3:10] :/ 20}; }
    {
      VectorOfany* items = NewConstraint("c_dist");
      distribution* dist = s_->MakeDistribution();
      dist->Expr(Ref(len_));
      VectorOfdist_item* dis = s_->MakeDist_itemVec();
      dist->Dist_items(dis);
      dis->push_back(DistItem(vpiEqualDist, Int(2), Int(5)));
      dis->push_back(DistItem(vpiDivDist, Range(3, 10), Int(20)));
      items->push_back(dist);
    }
    // constraint c_ifelse { if (mode == 0) len < 10; else { len >= 10; } }
    {
      VectorOfany* items = NewConstraint("c_ifelse");
      constr_if_else* ie = s_->MakeConstr_if_else();
      ie->Condition(Binary(vpiEqOp, Ref(mode_), Int(0)));
      ie->Constraint_exprs(s_->MakeConstraint_exprVec());
      ie->Constraint_exprs()->push_back(Binary(vpiLtOp, Ref(len_), Int(10)));
      ie->Else_constraint_exprs(s_->MakeConstraint_exprVec());
      ie->Else_constraint_exprs()->push_back(
          Binary(vpiGeOp, Ref(len_), Int(10)));
      items->push_back(ie);
    }
    // constraint c_impl { flag -> kind != 0; }
    {
      VectorOfany* items = NewConstraint("c_impl");
      implication* imp = s_->MakeImplication();
      imp->Condition(Ref(flag_));
      imp->Constraint_exprs(s_->MakeConstraint_exprVec());
      imp->Constraint_exprs()->push_back(Binary(vpiNeqOp, Ref(kind_), Int(0)));
      items->push_back(imp);
    }
    // constraint c_foreach { foreach (data[i]) data[i] < len; }
    {
      VectorOfany* items = NewConstraint("c_foreach");
      constr_foreach* fe = s_->MakeConstr_foreach();
      fe->Variable(data_);
      int_var* i = s_->MakeInt_var();
      i->VpiName("i");
      i->VpiParent(fe);
      fe->VpiLoopVars(s_->MakeAnyVec());
      fe->VpiLoopVars()->push_back(i);
      bit_select* sel = s_->MakeBit_select();
      sel->VpiName("data");
      sel->Actual_group(data_);
      ref_obj* iref = s_->MakeRef_obj();
      iref->VpiName("i");
      iref->Actual_group(i);
      sel->VpiIndex(iref);
      fe->Constraint_exprs(s_->MakeConstraint_exprVec());
      fe->Constraint_exprs()->push_back(Binary(vpiLtOp, sel, Ref(len_)));
      items->push_back(fe);
    }
    // constraint c_order { solve flag before len; }
    {
      VectorOfany* items = NewConstraint("c_order");
      constraint_ordering* ord = s_->MakeConstraint_ordering();
      ord->Solve_befores(s_->MakeExprVec());
      ord->Solve_befores()->push_back(Ref(flag_));
      ord->Solve_afters(s_->MakeExprVec());
      ord->Solve_afters()->push_back(Ref(len_));
      items->push_back(ord);
    }
    // constraint c_soft { soft len == 8; soft kind dist {0 := 1}; }
    {
      VectorOfany* items = NewConstraint("c_soft");
      operation* eq = Binary(vpiEqOp, Ref(len_), Int(8));
      eq->VpiSoft(true);
      items->push_back(eq);
      distribution* dist = s_->MakeDistribution();
      dist->VpiSoft(true);
      dist->Expr(Ref(kind_));
      dist->Dist_items(s_->MakeDist_itemVec());
      dist->Dist_items()->push_back(DistItem(vpiEqualDist, Int(0), Int(1)));
      items->push_back(dist);
    }
    // constraint c_disable { disable soft len; }
    {
      VectorOfany* items = NewConstraint("c_disable");
      soft_disable* sd = s_->MakeSoft_disable();
      sd->Expr(Ref(len_));
      items->push_back(sd);
    }
    // static constraint c_static { mode == 0; }, and
    // c_static.constraint_mode(0)
    {
      VectorOfany* items = NewConstraint("c_static");
      constraints_->back()->VpiAutomatic(false);
      constraints_->back()->VpiIsConstraintEnabled(false);
      items->push_back(Binary(vpiEqOp, Ref(mode_), Int(0)));
    }
    // extern constraint c_extern; constraint Packet::c_extern { len != 0; }
    {
      VectorOfany* items = NewConstraint("c_extern");
      constraints_->back()->VpiAccessType(vpiExternAcc);
      items->push_back(Binary(vpiNeqOp, Ref(len_), Int(0)));
    }
    // pure constraint c_pure;
    {
      NewConstraint("c_pure");
      constraints_->back()->VpiVirtual(true);
      constraints_->back()->Constraint_items(nullptr);
    }
    return s_->MakeUhdmHandle(uhdmdesign, d);
  }

 private:
  VectorOfany* NewConstraint(std::string_view name) {
    constraint* c = s_->MakeConstraint();
    c->VpiName(name);
    c->VpiFullName(std::string("Packet::").append(name));
    c->VpiAutomatic(true);  // not `static`
    c->VpiIsConstraintEnabled(true);
    c->VpiParent(cls_);
    VectorOfany* items = s_->MakeAnyVec();
    c->Constraint_items(items);
    constraints_->push_back(c);
    return items;
  }
  ref_obj* Ref(variables* v) {
    ref_obj* r = s_->MakeRef_obj();
    r->VpiName(v->VpiName());
    r->Actual_group(v);
    return r;
  }
  constant* Int(int32_t value) {
    constant* c = s_->MakeConstant();
    c->VpiConstType(vpiIntConst);
    c->VpiValue("INT:" + std::to_string(value));
    c->VpiDecompile(std::to_string(value));
    c->VpiSize(32);
    return c;
  }
  range* Range(int32_t lo, int32_t hi) {
    range* r = s_->MakeRange();
    r->Left_expr(Int(lo));
    r->Right_expr(Int(hi));
    return r;
  }
  operation* Op(int32_t type) {
    operation* op = s_->MakeOperation();
    op->VpiOpType(type);
    op->Operands(s_->MakeAnyVec());
    return op;
  }
  operation* Binary(int32_t type, expr* lhs, expr* rhs) {
    operation* op = Op(type);
    op->Operands()->push_back(lhs);
    op->Operands()->push_back(rhs);
    return op;
  }
  dist_item* DistItem(int32_t type, any* value, expr* weight) {
    dist_item* di = s_->MakeDist_item();
    di->VpiDistType(type);
    di->Value_range(value);
    di->Weight(weight);
    return di;
  }

  Serializer* const s_;
  class_defn* cls_ = nullptr;
  VectorOfconstraint* constraints_ = nullptr;
  int_var* len_ = nullptr;
  bit_var* kind_ = nullptr;
  bit_var* flag_ = nullptr;
  array_var* data_ = nullptr;
  int_var* mode_ = nullptr;
};

const class_defn* PacketClass(vpiHandle design_h) {
  const design* d = static_cast<const design*>(
      reinterpret_cast<const uhdm_handle*>(design_h)->object);
  if (d->AllClasses() == nullptr || d->AllClasses()->size() != 1) {
    return nullptr;
  }
  return d->AllClasses()->front();
}

const constraint* FindConstraint(const class_defn* cls, std::string_view name) {
  for (const constraint* c : *cls->Constraints()) {
    if (c->VpiName() == name) return c;
  }
  return nullptr;
}

// The name of the variable an expression refers to.
std::string_view RefName(const any* object) {
  if (const ref_obj* r = any_cast<const ref_obj*>(object)) {
    return r->VpiName();
  }
  return "";
}

// Checks the whole class through the C++ API; run on the built and on the
// restored design.
void CheckPacket(const class_defn* cls) {
  ASSERT_NE(cls, nullptr);
  EXPECT_EQ(cls->VpiName(), "Packet");

  // rand / randc (vpiRandType, 37.17).
  ASSERT_NE(cls->Variables(), nullptr);
  ASSERT_EQ(cls->Variables()->size(), 5u);
  const std::vector<std::pair<std::string_view, int32_t>> rand_types = {
      {"len", vpiRand},
      {"kind", vpiRandC},
      {"flag", vpiRand},
      {"data", vpiRand},
      {"mode", vpiNotRand}};
  for (size_t i = 0; i < rand_types.size(); ++i) {
    const variables* v = cls->Variables()->at(i);
    EXPECT_EQ(v->VpiName(), rand_types[i].first);
    EXPECT_EQ(v->VpiRandType(), rand_types[i].second) << v->VpiName();
    EXPECT_EQ(v->VpiIsRandomized(), rand_types[i].second != vpiNotRand);
  }

  ASSERT_NE(cls->Constraints(), nullptr);
  ASSERT_EQ(cls->Constraints()->size(), 12u);
  for (const constraint* c : *cls->Constraints()) {
    EXPECT_EQ(c->VpiParent(), cls) << c->VpiName();
  }

  // Relational expressions are constraint items themselves (37.36: expr is a
  // constraint expr).
  {
    const constraint* c = FindConstraint(cls, "c_rel");
    ASSERT_NE(c, nullptr);
    EXPECT_TRUE(c->VpiAutomatic());
    EXPECT_TRUE(c->VpiIsConstraintEnabled());
    EXPECT_FALSE(c->VpiVirtual());
    EXPECT_EQ(c->VpiAccessType(), 0);
    ASSERT_EQ(c->Constraint_items()->size(), 2u);
    const operation* gt =
        any_cast<const operation*>(c->Constraint_items()->at(0));
    ASSERT_NE(gt, nullptr);
    EXPECT_EQ(gt->VpiOpType(), vpiGtOp);
    EXPECT_FALSE(gt->VpiSoft());
    EXPECT_NE(any_cast<const constraint_expr*>(gt), nullptr);
    EXPECT_EQ(RefName(gt->Operands()->at(0)), "len");
    const operation* lt =
        any_cast<const operation*>(c->Constraint_items()->at(1));
    ASSERT_NE(lt, nullptr);
    EXPECT_EQ(lt->VpiOpType(), vpiLtOp);
  }
  // inside, with a range and a value.
  {
    const constraint* c = FindConstraint(cls, "c_inside");
    ASSERT_NE(c, nullptr);
    ASSERT_EQ(c->Constraint_items()->size(), 1u);
    const operation* op =
        any_cast<const operation*>(c->Constraint_items()->at(0));
    ASSERT_NE(op, nullptr);
    EXPECT_EQ(op->VpiOpType(), vpiInsideOp);
    ASSERT_EQ(op->Operands()->size(), 3u);
    EXPECT_EQ(RefName(op->Operands()->at(0)), "len");
    EXPECT_EQ(op->Operands()->at(1)->UhdmType(), UHDM_OBJECT_TYPE::uhdmrange);
    EXPECT_EQ(op->Operands()->at(2)->UhdmType(),
              UHDM_OBJECT_TYPE::uhdmconstant);
  }
  // dist with := and :/ (vpiDistType), a value and a range (vpiValueRange).
  {
    const constraint* c = FindConstraint(cls, "c_dist");
    ASSERT_NE(c, nullptr);
    ASSERT_EQ(c->Constraint_items()->size(), 1u);
    const distribution* dist =
        any_cast<const distribution*>(c->Constraint_items()->at(0));
    ASSERT_NE(dist, nullptr);
    EXPECT_FALSE(dist->VpiSoft());
    EXPECT_EQ(RefName(dist->Expr()), "len");
    ASSERT_EQ(dist->Dist_items()->size(), 2u);
    const dist_item* eq = dist->Dist_items()->at(0);
    EXPECT_EQ(eq->VpiDistType(), vpiEqualDist);
    EXPECT_EQ(eq->Value_range()->UhdmType(), UHDM_OBJECT_TYPE::uhdmconstant);
    EXPECT_EQ(eq->Weight<constant>()->VpiDecompile(), "5");
    const dist_item* div = dist->Dist_items()->at(1);
    EXPECT_EQ(div->VpiDistType(), vpiDivDist);
    const range* r = div->Value_range<range>();
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->Left_expr<constant>()->VpiDecompile(), "3");
    EXPECT_EQ(r->Right_expr<constant>()->VpiDecompile(), "10");
    EXPECT_EQ(div->Weight<constant>()->VpiDecompile(), "20");
  }
  // if / else.
  {
    const constraint* c = FindConstraint(cls, "c_ifelse");
    ASSERT_NE(c, nullptr);
    const constr_if_else* ie =
        any_cast<const constr_if_else*>(c->Constraint_items()->at(0));
    ASSERT_NE(ie, nullptr);
    EXPECT_EQ(ie->Condition<operation>()->VpiOpType(), vpiEqOp);
    ASSERT_EQ(ie->Constraint_exprs()->size(), 1u);
    EXPECT_EQ(
        any_cast<const operation*>(ie->Constraint_exprs()->at(0))->VpiOpType(),
        vpiLtOp);
    ASSERT_EQ(ie->Else_constraint_exprs()->size(), 1u);
    EXPECT_EQ(any_cast<const operation*>(ie->Else_constraint_exprs()->at(0))
                  ->VpiOpType(),
              vpiGeOp);
  }
  // Implication (37.36 has an object of its own for `->`).
  {
    const constraint* c = FindConstraint(cls, "c_impl");
    ASSERT_NE(c, nullptr);
    const implication* imp =
        any_cast<const implication*>(c->Constraint_items()->at(0));
    ASSERT_NE(imp, nullptr);
    EXPECT_EQ(RefName(imp->Condition()), "flag");
    ASSERT_EQ(imp->Constraint_exprs()->size(), 1u);
    EXPECT_EQ(
        any_cast<const operation*>(imp->Constraint_exprs()->at(0))->VpiOpType(),
        vpiNeqOp);
  }
  // foreach: the array (vpiVariables) and the loop variables (vpiLoopVars).
  {
    const constraint* c = FindConstraint(cls, "c_foreach");
    ASSERT_NE(c, nullptr);
    const constr_foreach* fe =
        any_cast<const constr_foreach*>(c->Constraint_items()->at(0));
    ASSERT_NE(fe, nullptr);
    ASSERT_NE(fe->Variable(), nullptr);
    EXPECT_EQ(fe->Variable()->VpiName(), "data");
    ASSERT_EQ(fe->VpiLoopVars()->size(), 1u);
    EXPECT_EQ(any_cast<const int_var*>(fe->VpiLoopVars()->at(0))->VpiName(),
              "i");
    ASSERT_EQ(fe->Constraint_exprs()->size(), 1u);
    const operation* lt =
        any_cast<const operation*>(fe->Constraint_exprs()->at(0));
    ASSERT_NE(lt, nullptr);
    const bit_select* sel = any_cast<const bit_select*>(lt->Operands()->at(0));
    ASSERT_NE(sel, nullptr);
    EXPECT_EQ(RefName(sel->VpiIndex()), "i");
  }
  // solve ... before (constraint ordering).
  {
    const constraint* c = FindConstraint(cls, "c_order");
    ASSERT_NE(c, nullptr);
    const constraint_ordering* ord =
        any_cast<const constraint_ordering*>(c->Constraint_items()->at(0));
    ASSERT_NE(ord, nullptr);
    ASSERT_EQ(ord->Solve_befores()->size(), 1u);
    EXPECT_EQ(RefName(ord->Solve_befores()->at(0)), "flag");
    ASSERT_EQ(ord->Solve_afters()->size(), 1u);
    EXPECT_EQ(RefName(ord->Solve_afters()->at(0)), "len");
  }
  // soft: on an expression and on a distribution (vpiSoft).
  {
    const constraint* c = FindConstraint(cls, "c_soft");
    ASSERT_NE(c, nullptr);
    ASSERT_EQ(c->Constraint_items()->size(), 2u);
    const operation* eq =
        any_cast<const operation*>(c->Constraint_items()->at(0));
    ASSERT_NE(eq, nullptr);
    EXPECT_TRUE(eq->VpiSoft());
    const distribution* dist =
        any_cast<const distribution*>(c->Constraint_items()->at(1));
    ASSERT_NE(dist, nullptr);
    EXPECT_TRUE(dist->VpiSoft());
    EXPECT_EQ(RefName(dist->Expr()), "kind");
  }
  // disable soft.
  {
    const constraint* c = FindConstraint(cls, "c_disable");
    ASSERT_NE(c, nullptr);
    const soft_disable* sd =
        any_cast<const soft_disable*>(c->Constraint_items()->at(0));
    ASSERT_NE(sd, nullptr);
    EXPECT_EQ(RefName(sd->Expr()), "len");
  }
  // static, and disabled by constraint_mode(0).
  {
    const constraint* c = FindConstraint(cls, "c_static");
    ASSERT_NE(c, nullptr);
    EXPECT_FALSE(c->VpiAutomatic());
    EXPECT_FALSE(c->VpiIsConstraintEnabled());
  }
  // extern.
  {
    const constraint* c = FindConstraint(cls, "c_extern");
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(c->VpiAccessType(), vpiExternAcc);
    EXPECT_EQ(c->Constraint_items()->size(), 1u);
  }
  // pure: vpiVirtual and no constraint item.
  {
    const constraint* c = FindConstraint(cls, "c_pure");
    ASSERT_NE(c, nullptr);
    EXPECT_TRUE(c->VpiVirtual());
    EXPECT_EQ(c->Constraint_items(), nullptr);
  }
}

// The handle of the constraint `name` of the class handle `cls_h`, by
// vpi_iterate(vpiConstraint).
vpiHandle ConstraintHandle(vpiHandle cls_h, std::string_view name) {
  vpiHandle found = nullptr;
  vpiHandle it = vpi_iterate(vpiConstraint, cls_h);
  while (vpiHandle h = vpi_scan(it)) {
    const char* n = vpi_get_str(vpiName, h);
    if (found == nullptr && n != nullptr && name == n) {
      found = h;
    } else {
      vpi_release_handle(h);
    }
  }
  vpi_release_handle(it);
  return found;
}

std::vector<vpiHandle> Iterate(int32_t type, vpiHandle h) {
  std::vector<vpiHandle> result;
  if (vpiHandle it = vpi_iterate(type, h)) {
    while (vpiHandle e = vpi_scan(it)) result.push_back(e);
    vpi_release_handle(it);
  }
  return result;
}

}  // namespace

TEST(ConstraintTest, Model) {
  Serializer serializer;
  vpiHandle design_h = PacketBuilder(&serializer).Build();
  CheckPacket(PacketClass(design_h));
}

// The VPI view of the same class: the relations and properties of 37.32 and
// 37.36, and the object types (vpiType).
TEST(ConstraintTest, Vpi) {
  Serializer serializer;
  vpiHandle design_h = PacketBuilder(&serializer).Build();
  vpiHandle cls_h = NewVpiHandle(PacketClass(design_h));
  ASSERT_NE(cls_h, nullptr);
  EXPECT_EQ(vpi_get(vpiType, cls_h), vpiClassDefn);
  EXPECT_EQ(Iterate(vpiConstraint, cls_h).size(), 12u);

  for (vpiHandle v : Iterate(vpiVariables, cls_h)) {
    const std::string name = vpi_get_str(vpiName, v);
    const int32_t expected = name == "kind"   ? vpiRandC
                             : name == "mode" ? vpiNotRand
                                              : vpiRand;
    EXPECT_EQ(vpi_get(vpiRandType, v), expected) << name;
  }

  {
    vpiHandle c = ConstraintHandle(cls_h, "c_static");
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(vpi_get(vpiType, c), vpiConstraint);
    EXPECT_EQ(vpi_get(vpiAutomatic, c), 0);
    EXPECT_EQ(vpi_get(vpiIsConstraintEnabled, c), 0);
    EXPECT_EQ(std::string(vpi_get_str(vpiFullName, c)), "Packet::c_static");
    vpiHandle parent = vpi_handle(vpiParent, c);
    ASSERT_NE(parent, nullptr);
    EXPECT_EQ(vpi_get(vpiType, parent), vpiClassDefn);
  }
  {
    vpiHandle c = ConstraintHandle(cls_h, "c_extern");
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(vpi_get(vpiAccessType, c), vpiExternAcc);
    EXPECT_EQ(vpi_get(vpiIsConstraintEnabled, c), 1);
  }
  {
    vpiHandle c = ConstraintHandle(cls_h, "c_pure");
    ASSERT_NE(c, nullptr);
    EXPECT_EQ(vpi_get(vpiVirtual, c), 1);
    EXPECT_TRUE(Iterate(vpiConstraintItem, c).empty());
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_rel"));
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiOperation);
    EXPECT_EQ(vpi_get(vpiOpType, items[0]), vpiGtOp);
    EXPECT_EQ(vpi_get(vpiSoft, items[0]), 0);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_dist"));
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiDistribution);
    vpiHandle e = vpi_handle(vpiExpr, items[0]);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(std::string(vpi_get_str(vpiName, e)), "len");
    std::vector<vpiHandle> dis = Iterate(vpiDistItem, items[0]);
    ASSERT_EQ(dis.size(), 2u);
    EXPECT_EQ(vpi_get(vpiType, dis[0]), vpiDistItem);
    EXPECT_EQ(vpi_get(vpiDistType, dis[0]), vpiEqualDist);
    EXPECT_EQ(vpi_get(vpiDistType, dis[1]), vpiDivDist);
    vpiHandle vr = vpi_handle(vpiValueRange, dis[1]);
    ASSERT_NE(vr, nullptr);
    EXPECT_EQ(vpi_get(vpiType, vr), vpiRange);
    vpiHandle w = vpi_handle(vpiWeight, dis[1]);
    ASSERT_NE(w, nullptr);
    EXPECT_EQ(vpi_get(vpiType, w), vpiConstant);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_ifelse"));
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiConstrIfElse);
    vpiHandle cond = vpi_handle(vpiCondition, items[0]);
    ASSERT_NE(cond, nullptr);
    EXPECT_EQ(vpi_get(vpiOpType, cond), vpiEqOp);
    EXPECT_EQ(Iterate(vpiConstraintExpr, items[0]).size(), 1u);
    std::vector<vpiHandle> elses = Iterate(vpiElseConst, items[0]);
    ASSERT_EQ(elses.size(), 1u);
    EXPECT_EQ(vpi_get(vpiOpType, elses[0]), vpiGeOp);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_impl"));
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiImplication);
    ASSERT_NE(vpi_handle(vpiCondition, items[0]), nullptr);
    EXPECT_EQ(Iterate(vpiConstraintExpr, items[0]).size(), 1u);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_foreach"));
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiConstrForEach);
    vpiHandle arr = vpi_handle(vpiVariables, items[0]);
    ASSERT_NE(arr, nullptr);
    EXPECT_EQ(std::string(vpi_get_str(vpiName, arr)), "data");
    std::vector<vpiHandle> loop_vars = Iterate(vpiLoopVars, items[0]);
    ASSERT_EQ(loop_vars.size(), 1u);
    EXPECT_EQ(std::string(vpi_get_str(vpiName, loop_vars[0])), "i");
    EXPECT_EQ(Iterate(vpiConstraintExpr, items[0]).size(), 1u);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_order"));
    ASSERT_EQ(items.size(), 1u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiConstraintOrdering);
    EXPECT_EQ(Iterate(vpiSolveBefore, items[0]).size(), 1u);
    EXPECT_EQ(Iterate(vpiSolveAfter, items[0]).size(), 1u);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_soft"));
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiOperation);
    EXPECT_EQ(vpi_get(vpiSoft, items[0]), 1);
    EXPECT_EQ(vpi_get(vpiType, items[1]), vpiDistribution);
    EXPECT_EQ(vpi_get(vpiSoft, items[1]), 1);
  }
  {
    std::vector<vpiHandle> items =
        Iterate(vpiConstraintItem, ConstraintHandle(cls_h, "c_disable"));
    ASSERT_EQ(items.size(), 1u);
    // vpiSoftDisable is the standard 733 (sv_vpi_user.h), not a UHDM value.
    EXPECT_EQ(vpi_get(vpiType, items[0]), 733);
    EXPECT_EQ(vpi_get(vpiType, items[0]), vpiSoftDisable);
    vpiHandle e = vpi_handle(vpiExpr, items[0]);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(std::string(vpi_get_str(vpiName, e)), "len");
  }
}

TEST(ConstraintTest, SaveRestoreRoundtrip) {
  Serializer serializer;
  std::vector<vpiHandle> designs = {PacketBuilder(&serializer).Build()};
  const std::string before = designs_to_string(designs);

  // The dump shows the constraint objects and their properties.
  for (const char* expected :
       {"constraint: (Packet::c_dist)", "dist_item:", "vpiDistType:2",
        "constr_if_else:", "implication:", "constr_foreach:",
        "constraint_ordering:", "soft_disable:", "vpiSoft:1", "vpiAccessType:2",
        "vpiRandType:3"}) {
    EXPECT_NE(before.find(expected), std::string::npos) << expected;
  }

  const std::string filename = testing::TempDir() + "/constraint_test.uhdm";
  serializer.Save(filename);
  const std::vector<vpiHandle> restored = serializer.Restore(filename);
  ASSERT_EQ(restored.size(), 1u);
  EXPECT_EQ(before, designs_to_string(restored));
  CheckPacket(PacketClass(restored.front()));
}
