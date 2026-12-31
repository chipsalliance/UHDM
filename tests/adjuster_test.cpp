// -*- mode: c++; c-basic-offset: 2; indent-tabs-mode: nil; -*-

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

// UhdmAdjuster on the unbased unsized fill literals ('0, '1, 'x, 'z) of an
// elaborated model: a fill takes the width of its context, which only a
// comparison bounds within the operation (Surelog #4950).

#include <memory>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm/UhdmAdjuster.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

namespace {

struct Model {
  std::unique_ptr<Serializer> s{new Serializer};
  design* d = nullptr;
  module_inst* m = nullptr;
  std::vector<cont_assign*> assigns;

  Model() {
    d = s->MakeDesign();
    d->VpiName("d");
    m = s->MakeModule_inst();
    m->VpiName("top");
    m->VpiDefName("work@top");
    m->VpiFullName("work@top");
    m->VpiTop(true);
    m->VpiTopModule(true);
    m->VpiParent(d);
    d->TopModules(s->MakeModule_instVec());
    d->TopModules()->push_back(m);
    m->Nets(s->MakeNetVec());
    m->Cont_assigns(s->MakeCont_assignVec());
  }

  // A `logic [width-1:0]` net of the module.
  logic_net* net(const std::string& name, int64_t width) {
    logic_net* n = s->MakeLogic_net();
    n->VpiName(name);
    n->VpiParent(m);
    logic_typespec* ts = s->MakeLogic_typespec();
    ts->VpiParent(m);
    if (width > 1) {
      range* r = s->MakeRange();
      r->VpiParent(ts);
      r->Left_expr(number(width - 1, r));
      r->Right_expr(number(0, r));
      ts->Ranges(s->MakeRangeVec());
      ts->Ranges()->push_back(r);
    }
    ref_typespec* rt = s->MakeRef_typespec();
    rt->VpiParent(n);
    rt->Actual_typespec(ts);
    n->Typespec(rt);
    m->Nets()->push_back(n);
    return n;
  }

  constant* number(int64_t v, any* parent) {
    constant* c = s->MakeConstant();
    c->VpiValue("UINT:" + std::to_string(v));
    c->VpiDecompile(std::to_string(v));
    c->VpiSize(64);
    c->VpiConstType(vpiUIntConst);
    c->VpiParent(parent);
    return c;
  }

  constant* fill(char bit) {
    constant* c = s->MakeConstant();
    c->VpiValue(std::string("BIN:") + bit);
    c->VpiDecompile(std::string("'") + bit);
    c->VpiSize(-1);
    c->VpiConstType(vpiBinaryConst);
    return c;
  }

  ref_obj* ref(logic_net* n) {
    ref_obj* r = s->MakeRef_obj();
    r->VpiName(n->VpiName());
    r->Actual_group(n);
    return r;
  }

  operation* op(int32_t type, std::vector<any*> operands) {
    operation* o = s->MakeOperation();
    o->VpiOpType(type);
    o->Operands(s->MakeAnyVec());
    for (any* a : operands) {
      a->VpiParent(o);
      o->Operands()->push_back(a);
    }
    return o;
  }

  void assign(logic_net* lhs, expr* rhs) {
    cont_assign* ca = s->MakeCont_assign();
    ca->VpiParent(m);
    ref_obj* l = ref(lhs);
    l->VpiParent(ca);
    ca->Lhs(l);
    rhs->VpiParent(ca);
    ca->Rhs(rhs);
    m->Cont_assigns()->push_back(ca);
    assigns.push_back(ca);
  }

  void adjust() {
    std::vector<vpiHandle> designs{s->MakeUhdmHandle(uhdmdesign, d)};
    UhdmAdjuster adjuster(s.get(), d);
    adjuster.listenDesigns(designs);
  }
};

const constant* operandConst(const any* e, size_t i) {
  return any_cast<const constant*>(((const operation*)e)->Operands()->at(i));
}

}  // namespace

// `y = f ? '1 : v ? x : '0`: the '1 is not sized by the condition or by the
// nested ?: (whose size is unknown, once folded to 0, Surelog #4950).  It is
// all ones at the 8 bits of y.
TEST(UhdmAdjuster, FillInNestedConditionTakesTheTargetsWidth) {
  Model md;
  logic_net* f = md.net("f", 1);
  logic_net* v = md.net("v", 1);
  logic_net* x = md.net("x", 8);
  logic_net* y = md.net("y", 8);
  operation* inner =
      md.op(vpiConditionOp, {md.ref(v), md.ref(x), md.fill('0')});
  operation* outer = md.op(vpiConditionOp, {md.ref(f), md.fill('1'), inner});
  md.assign(y, outer);
  md.adjust();
  const constant* one = operandConst(md.assigns[0]->Rhs(), 1);
  ASSERT_NE(one, nullptr);
  EXPECT_EQ(one->VpiSize(), 8);
  EXPECT_EQ(one->VpiValue(), "UINT:255");
}

// `y = f ? '1 : n` with a 4-bit n and an 8-bit y: the '1 is all ones at the
// width of y, not of n.  The same holds through an arithmetic operator,
// `y = ('1 << 2) + n`: the low 8 bits of the sum depend only on the low 8
// bits of its operands.
TEST(UhdmAdjuster, FillInContextDeterminedOperandTakesTheTargetsWidth) {
  Model md;
  logic_net* f = md.net("f", 1);
  logic_net* n = md.net("n", 4);
  logic_net* y = md.net("y", 8);
  md.assign(y, md.op(vpiConditionOp, {md.ref(f), md.fill('1'), md.ref(n)}));
  operation* shl = md.op(vpiLShiftOp, {md.fill('1'), md.number(2, nullptr)});
  md.assign(y, md.op(vpiAddOp, {shl, md.ref(n)}));
  md.adjust();
  const constant* arm = operandConst(md.assigns[0]->Rhs(), 1);
  EXPECT_EQ(arm->VpiSize(), 8);
  EXPECT_EQ(arm->VpiValue(), "UINT:255");
  const constant* add = operandConst(shl, 0);
  EXPECT_EQ(add->VpiSize(), 8);
  EXPECT_EQ(add->VpiValue(), "UINT:255");
}

// `y = '1 >> n`: the high bits of the operand reach the target, so the '1 is
// not given the target's width; it is left for the consumer to extend.
TEST(UhdmAdjuster, FillUnderRightShiftStaysUnsized) {
  Model md;
  logic_net* n = md.net("n", 4);
  logic_net* y = md.net("y", 8);
  md.assign(y, md.op(vpiRShiftOp, {md.fill('1'), md.ref(n)}));
  md.adjust();
  const constant* one = operandConst(md.assigns[0]->Rhs(), 0);
  EXPECT_EQ(one->VpiSize(), -1);
  EXPECT_EQ(one->VpiDecompile(), "'1");
}

// `x == '1`: a comparison sizes its operands to each other, so the '1 is
// all ones at the 8 bits of x.
TEST(UhdmAdjuster, FillInComparisonTakesTheOtherOperandsWidth) {
  Model md;
  logic_net* x = md.net("x", 8);
  logic_net* b = md.net("b", 1);
  md.assign(b, md.op(vpiEqOp, {md.ref(x), md.fill('1')}));
  md.adjust();
  const constant* one = operandConst(md.assigns[0]->Rhs(), 1);
  ASSERT_NE(one, nullptr);
  EXPECT_EQ(one->VpiSize(), 8);
  EXPECT_EQ(one->VpiValue(), "UINT:255");
}

// `b = ((x + n) == '1)`: the other operand is an operation, whose size is
// unknown here; the '1 is not made 0 bits wide.
TEST(UhdmAdjuster, FillAgainstUnsizedOperationIsNotZeroWide) {
  Model md;
  logic_net* x = md.net("x", 8);
  logic_net* n = md.net("n", 4);
  logic_net* b = md.net("b", 1);
  md.assign(b, md.op(vpiEqOp,
                     {md.op(vpiAddOp, {md.ref(x), md.ref(n)}), md.fill('1')}));
  md.adjust();
  const constant* one = operandConst(md.assigns[0]->Rhs(), 1);
  ASSERT_NE(one, nullptr);
  EXPECT_EQ(one->VpiSize(), -1);
  EXPECT_EQ(one->VpiDecompile(), "'1");
}

namespace {

// A sized `w`-bit unsigned literal of value `v`.
constant* sized(Model& md, int64_t v, int32_t w) {
  constant* c = md.number(v, nullptr);
  c->VpiSize(w);
  return c;
}

}  // namespace

// `y = {b, 1'b1 << 8}`: a concatenation operand is self-determined, and a
// left shift's self-determined width is its left operand's (IEEE 1800-2017
// 11.6.1).  The shift is 1 bit wide, 0, not the 9-bit 256 (Surelog #5025).
// `{b, 2'b01 << 1}` keeps its value, 2'b10.
TEST(UhdmAdjuster, ShiftInConcatenationIsAtItsLeftOperandsWidth) {
  Model md;
  logic_net* b = md.net("b", 1);
  logic_net* y = md.net("y", 16);
  operation* cut = md.op(
      vpiConcatOp,
      {md.ref(b), md.op(vpiLShiftOp, {sized(md, 1, 1), sized(md, 8, 32)})});
  operation* fits = md.op(
      vpiConcatOp,
      {md.ref(b), md.op(vpiLShiftOp, {sized(md, 1, 2), sized(md, 1, 32)})});
  md.assign(y, cut);
  md.assign(y, fits);
  md.adjust();
  const constant* c = operandConst(cut, 1);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiSize(), 1);
  EXPECT_EQ(c->VpiValue(), "UINT:0");
  const constant* f = operandConst(fits, 1);
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->VpiSize(), 2);
  EXPECT_EQ(f->VpiValue(), "UINT:2");
}

// `y = {2{1'b1 << 8}}`: a replicated operand is self-determined too, 1'b0.
TEST(UhdmAdjuster, ShiftInReplicationIsAtItsLeftOperandsWidth) {
  Model md;
  logic_net* y = md.net("y", 16);
  operation* rep =
      md.op(vpiMultiConcatOp,
            {md.number(2, nullptr),
             md.op(vpiLShiftOp, {sized(md, 1, 1), sized(md, 8, 32)})});
  md.assign(y, rep);
  md.adjust();
  const constant* c = operandConst(rep, 1);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiSize(), 1);
  EXPECT_EQ(c->VpiValue(), "UINT:0");
}

// `y = n + (1'b1 << 8)`: an operand of an addition is context-determined, at
// the 16 bits of y, so the shift keeps its bits, 256.
TEST(UhdmAdjuster, ShiftUnderContextDeterminedOperatorKeepsItsBits) {
  Model md;
  logic_net* n = md.net("n", 4);
  logic_net* y = md.net("y", 16);
  operation* add = md.op(
      vpiAddOp,
      {md.ref(n), md.op(vpiLShiftOp, {sized(md, 1, 1), sized(md, 8, 32)})});
  md.assign(y, add);
  md.adjust();
  const constant* c = operandConst(add, 1);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiValue(), "UINT:256");
}
