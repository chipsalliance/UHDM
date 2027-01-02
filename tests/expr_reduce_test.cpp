/*

 Copyright 2022 Alain Dargelas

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
 * File:   expr_reduce.cpp
 * Author: alain
 *
 * Created on March 18, 2022, 10:03 PM
 */

#include <iostream>
#include <stack>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "test_util.h"
#include "uhdm/ElaboratorListener.h"
#include "uhdm/ExprEval.h"
#include "uhdm/VpiListener.h"
#include "uhdm/uhdm.h"
#include "uhdm/vpi_visitor.h"

using namespace UHDM;

//-------------------------------------------
// This self-contained example demonstrate how one can use expression reduction
// in UHDM
//-------------------------------------------

//-------------------------------------------
// Unit test design

std::vector<vpiHandle> build_designs(Serializer* s) {
  std::vector<vpiHandle> designs;
  // Design building
  design* d = s->MakeDesign();
  d->VpiName("design1");

  //-------------------------------------------
  // Module definition M1 (non elaborated)
  module_inst* m1 = s->MakeModule_inst();
  {
    m1->VpiDefName("M1");
    m1->VpiParent(d);
    m1->VpiFile("fake1.sv");
    m1->VpiLineNo(10);
    constant* c1 = s->MakeConstant();
    c1->VpiValue("INT:2");
    c1->VpiConstType(vpiIntConst);
    constant* c2 = s->MakeConstant();
    c2->VpiValue("INT:3");
    c2->VpiConstType(vpiIntConst);
    operation* oper = s->MakeOperation();
    oper->VpiOpType(vpiAddOp);
    VectorOfany* operands = s->MakeAnyVec();
    oper->Operands(operands);
    operands->push_back(c1);
    operands->push_back(c2);
    parameter* p = s->MakeParameter();
    p->VpiName("param");
    param_assign* pass = s->MakeParam_assign();
    pass->Lhs(p);
    pass->Rhs(oper);
    m1->Parameters(s->MakeAnyVec());
    m1->Parameters()->push_back(p);
    m1->Param_assigns(s->MakeParam_assignVec());
    m1->Param_assigns()->push_back(pass);
  }

  VectorOfmodule_inst* topModules = s->MakeModule_instVec();
  d->TopModules(topModules);
  topModules->push_back(m1);

  vpiHandle dh = s->MakeUhdmHandle(uhdmdesign, d);
  designs.push_back(dh);

  return designs;
}

TEST(FullElabTest, ElaborationRoundtrip) {
  Serializer serializer;
  const std::vector<vpiHandle>& designs = build_designs(&serializer);
  const std::string before = designs_to_string(designs);

  bool elaborated = false;
  for (auto design : designs) {
    elaborated = vpi_get(vpiElaborated, design) || elaborated;
  }
  EXPECT_FALSE(elaborated);

  ElaboratorContext* elaboratorContext =
      new ElaboratorContext(&serializer, true);
  elaboratorContext->m_elaborator.listenDesigns(designs);
  delete elaboratorContext;

  elaborated = false;
  for (auto design : designs) {
    elaborated = vpi_get(vpiElaborated, design) || elaborated;
  }
  EXPECT_TRUE(elaborated);

  vpiHandle dh = designs.at(0);
  design* d = UhdmDesignFromVpiHandle(dh);
  for (auto m : *d->TopModules()) {
    for (auto pass : *m->Param_assigns()) {
      const any* rhs = pass->Rhs();
      ExprEval eval;
      bool invalidValue = false;
      expr* reduced = eval.reduceExpr(rhs, invalidValue, m, pass);
      int64_t val = eval.get_value(invalidValue, reduced);
      EXPECT_EQ(val, 5);
      EXPECT_EQ(invalidValue, false);
    }
  }
}

// A reduction, logical or `inside` operator yields ONE bit (LRM 11.6.1),
// whatever the width of its operand.  reduceExpr sized every such fold as a
// 64-bit integer; inside a concatenation that shifts every other operand --
// Hazard3's `localparam MEPC_MASK = {{XLEN-2{1'b1}}, |EXTENSION_C, 1'b0}`
// folded to 95 bits, and its `casez ({is_32bit, |EXTENSION_ZCMP,
// instr[15:0]})` compared an 81-bit selector against 18-bit patterns.
TEST(ExprReduceTest, OneBitOperatorResultWidth) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(vpiUIntConst);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  for (int type : {vpiUnaryAndOp, vpiUnaryNandOp, vpiUnaryOrOp, vpiUnaryNorOp,
                   vpiUnaryXorOp, vpiUnaryXNorOp, vpiNotOp}) {
    bool invalidValue = false;
    expr* r = eval.reduceExpr(make_op(type, {make_const("UINT:6", 32)}),
                              invalidValue, nullptr, nullptr);
    ASSERT_NE(r, nullptr) << type;
    EXPECT_FALSE(invalidValue) << type;
    EXPECT_EQ(r->VpiSize(), 1) << type;
  }
  for (int type : {vpiLogAndOp, vpiLogOrOp}) {
    bool invalidValue = false;
    expr* r = eval.reduceExpr(
        make_op(type, {make_const("UINT:6", 32), make_const("UINT:1", 32)}),
        invalidValue, nullptr, nullptr);
    ASSERT_NE(r, nullptr) << type;
    EXPECT_FALSE(invalidValue) << type;
    EXPECT_EQ(r->VpiSize(), 1) << type;
  }
  // {1'b1, |32'd6, 1'b0} is three bits wide and equals 3'b110.
  {
    bool invalidValue = false;
    expr* r = eval.reduceExpr(
        make_op(vpiConcatOp,
                {make_const("UINT:1", 1),
                 make_op(vpiUnaryOrOp, {make_const("UINT:6", 32)}),
                 make_const("UINT:0", 1)}),
        invalidValue, nullptr, nullptr);
    ASSERT_NE(r, nullptr);
    EXPECT_FALSE(invalidValue);
    EXPECT_EQ(r->VpiSize(), 3);
    EXPECT_EQ(eval.get_value(invalidValue, r), 6);
  }
}

// A reduction AND / NAND runs over the operand's own width: ~&8'hff is 0 and
// &8'hff is 1.  NAND looped over a fixed 32 bits, read the zeros above bit 7
// and folded ~&8'hff to 1.
TEST(ExprReduceTest, ReductionNandTakesOperandWidth) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(vpiHexConst);
    return c;
  };
  auto make_op = [&](int type, any* operand) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    operands->push_back(operand);
    op->Operands(operands);
    return op;
  };
  struct Case {
    int type;
    const char* value;
    int size;
    int64_t expected;
  };
  const Case cases[] = {
      {vpiUnaryNandOp, "HEX:ff", 8, 0},  {vpiUnaryNandOp, "HEX:7f", 8, 1},
      {vpiUnaryNandOp, "HEX:1", 1, 0},   {vpiUnaryNandOp, "HEX:0", 1, 1},
      {vpiUnaryNandOp, "HEX:ffffffffff", 40, 0},
      {vpiUnaryAndOp, "HEX:ff", 8, 1},   {vpiUnaryAndOp, "HEX:7f", 8, 0},
  };
  ExprEval eval;
  for (const Case& c : cases) {
    bool invalidValue = false;
    expr* r = eval.reduceExpr(make_op(c.type, make_const(c.value, c.size)),
                              invalidValue, nullptr, nullptr);
    ASSERT_NE(r, nullptr) << c.value;
    EXPECT_FALSE(invalidValue) << c.value;
    EXPECT_EQ(r->VpiSize(), 1) << c.value;
    EXPECT_EQ(eval.get_value(invalidValue, r), c.expected)
        << c.type << " " << c.value << "/" << c.size;
  }
}

// A conditional operator whose selected arm is a SIZED constant keeps that
// constant's width: `{1'b1, (0 > 0) ? 1'b1 : 1'b0, 1'b0}` is three bits,
// 3'b100 -- not 1 + 64 + 1 bits (ZipCPU's w_cpu_info lost every operand left
// of its ternaries that way).
TEST(ExprReduceTest, ConditionalKeepsSizedArmWidth) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  bool invalidValue = false;
  operation* cond = make_op(vpiConditionOp,
                            {make_op(vpiGtOp, {make_const("UINT:0", 32, vpiUIntConst),
                                               make_const("UINT:0", 64, vpiUIntConst)}),
                             make_const("BIN:1", 1, vpiBinaryConst),
                             make_const("BIN:0", 1, vpiBinaryConst)});
  expr* r = eval.reduceExpr(cond, invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(r->VpiSize(), 1);
  expr* cat = eval.reduceExpr(
      make_op(vpiConcatOp, {make_const("BIN:1", 1, vpiBinaryConst), cond,
                            make_const("BIN:0", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(cat, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(cat->VpiSize(), 3);
  EXPECT_EQ(eval.get_value(invalidValue, cat), 4);
}

// A folded left shift of a SIZED operand keeps the operand's bits plus the
// shift (`1'b1 << 8` is 9 bits wide, value 256), not 64: Surelog folds a
// port actual `e[8:0] | (p ? 1'b1 << 8 : 1'b0)` and the 64-bit constant made
// the whole actual 64 bits wide.  An unsized operand stays at 64.
TEST(ExprReduceTest, LeftShiftOfSizedOperandWidth) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  bool invalidValue = false;
  expr* r = eval.reduceExpr(
      make_op(vpiLShiftOp, {make_const("BIN:1", 1, vpiBinaryConst),
                            make_const("UINT:8", 64, vpiUIntConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(r->VpiSize(), 9);
  EXPECT_EQ(eval.get_value(invalidValue, r), 256);
  expr* u = eval.reduceExpr(
      make_op(vpiLShiftOp, {make_const("UINT:1", 64, vpiUIntConst),
                            make_const("UINT:8", 64, vpiUIntConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(u, nullptr);
  EXPECT_EQ(u->VpiSize(), 64);
  EXPECT_EQ(eval.get_value(invalidValue, u), 256);
}

// A sum / difference / product of two SIZED unsigned literals whose exact
// result does not fit their width depends on its context (IEEE 1800 11.6):
// `2'b11 + 2'b01` is 4 in a 4-bit context and 0 as a condition.  It is left
// unfolded; a result that fits still folds (YosysHQ/yosys#6596).
TEST(ExprReduceTest, SizedOverflowIsNotFolded) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  for (int type : {vpiAddOp, vpiSubOp, vpiMultOp}) {
    bool invalidValue = false;
    const char* a = (type == vpiSubOp) ? "BIN:00" : "BIN:11";
    const char* b = (type == vpiMultOp) ? "BIN:11" : "BIN:01";
    expr* r = eval.reduceExpr(make_op(type, {make_const(a, 2, vpiBinaryConst),
                                             make_const(b, 2, vpiBinaryConst)}),
                              invalidValue, nullptr, nullptr);
    ASSERT_NE(r, nullptr);
    EXPECT_FALSE(invalidValue);
    EXPECT_EQ(r->UhdmType(), UHDM_OBJECT_TYPE::uhdmoperation) << type;
  }
  bool invalidValue = false;
  expr* fit = eval.reduceExpr(
      make_op(vpiAddOp, {make_const("BIN:01", 2, vpiBinaryConst),
                         make_const("BIN:10", 2, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(fit, nullptr);
  ASSERT_EQ(fit->UhdmType(), UHDM_OBJECT_TYPE::uhdmconstant);
  EXPECT_EQ(eval.get_value(invalidValue, fit), 3);
  // An unsized operand (a 32-bit integer) is not a sized pair: folds.
  expr* wide = eval.reduceExpr(
      make_op(vpiAddOp, {make_const("BIN:11", 2, vpiBinaryConst),
                         make_const("INT:1", 32, vpiIntConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(wide, nullptr);
  ASSERT_EQ(wide->UhdmType(), UHDM_OBJECT_TYPE::uhdmconstant);
  EXPECT_EQ(eval.get_value(invalidValue, wide), 4);
}

// The value of a SIGNED-typed integer (an untyped `parameter A = 5`,
// substituted in a generate scope as UINT:5 of 32 bits typed by a signed
// int_typespec) is no sized unsigned literal: `A - B` with B = 7 folds to
// -2, and `A - B + 2` to 0 (IEEE 1800 6.20.2, 5.7.1).  The same values
// typed `int unsigned` are still left as the operation.
TEST(ExprReduceTest, SignedTypedValueIsNotASizedUnsignedLiteral) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, bool is_signed) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(vpiUIntConst);
    c->VpiDecompile(v.substr(v.find(':') + 1));
    int_typespec* ts = s.MakeInt_typespec();
    ts->VpiSigned(is_signed);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->VpiParent(c);
    rt->Actual_typespec(ts);
    c->Typespec(rt);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  bool invalidValue = false;
  expr* d = eval.reduceExpr(make_op(vpiSubOp, {make_const("UINT:5", 32, true),
                                               make_const("UINT:7", 32, true)}),
                            invalidValue, nullptr, nullptr);
  ASSERT_NE(d, nullptr);
  EXPECT_FALSE(invalidValue);
  ASSERT_EQ(d->UhdmType(), UHDM_OBJECT_TYPE::uhdmconstant);
  EXPECT_EQ(eval.get_value(invalidValue, d), -2);
  constant* two = s.MakeConstant();
  two->VpiValue("UINT:2");
  two->VpiSize(64);
  two->VpiConstType(vpiUIntConst);
  two->VpiDecompile("2");
  expr* z = eval.reduceExpr(
      make_op(vpiAddOp,
              {make_op(vpiSubOp, {make_const("UINT:5", 32, true),
                                  make_const("UINT:7", 32, true)}),
               two}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(z, nullptr);
  ASSERT_EQ(z->UhdmType(), UHDM_OBJECT_TYPE::uhdmconstant);
  EXPECT_EQ(eval.get_value(invalidValue, z), 0);
  expr* u = eval.reduceExpr(make_op(vpiSubOp, {make_const("UINT:5", 32, false),
                                               make_const("UINT:7", 32, false)}),
                            invalidValue, nullptr, nullptr);
  ASSERT_NE(u, nullptr);
  EXPECT_EQ(u->UhdmType(), UHDM_OBJECT_TYPE::uhdmoperation);
}

// A concatenation or replication operand is self-determined, and a left
// shift's self-determined width is its left operand's: `{1'b1 << 8, 1'b0}`
// is 2'b00 and `{2{1'b1 << 8}}` is 2'b00, not 512 / 256 + (256 << 9).
TEST(ExprReduceTest, LeftShiftInConcatIsSelfDetermined) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  auto shift = [&]() {
    return make_op(vpiLShiftOp, {make_const("BIN:1", 1, vpiBinaryConst),
                                 make_const("UINT:8", 64, vpiUIntConst)});
  };
  ExprEval eval;
  bool invalidValue = false;
  expr* cat = eval.reduceExpr(
      make_op(vpiConcatOp, {shift(), make_const("BIN:0", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(cat, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(cat->VpiSize(), 2);
  EXPECT_EQ(eval.get_value(invalidValue, cat), 0);
  expr* rep = eval.reduceExpr(
      make_op(vpiMultiConcatOp, {make_const("UINT:2", 64, vpiUIntConst), shift()}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(rep, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(rep->VpiSize(), 2);
  EXPECT_EQ(eval.get_value(invalidValue, rep), 0);
  // A shift whose value fits its left operand is unchanged by the cut.
  expr* fit = eval.reduceExpr(
      make_op(vpiConcatOp,
              {make_op(vpiLShiftOp, {make_const("BIN:0001", 4, vpiBinaryConst),
                                     make_const("UINT:2", 64, vpiUIntConst)}),
               make_const("BIN:1", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(fit, nullptr);
  EXPECT_EQ(fit->VpiSize(), 5);
  EXPECT_EQ(eval.get_value(invalidValue, fit), 9);
}

// `$left` / `$right` / `$high` / `$low` with a DIMENSION argument answer for
// that dimension, like `$size` already did.  On `logic [31:0] arr [15:0]` the
// generic path read `ranges->at(0)` whatever was asked and, for an unpacked
// array net (whose element typespec carries no range it looks at), fell
// through to the bit-count sum: `$left(arr, 2)` came back 512.
TEST(ExprReduceTest, BoundQueriesWalkTheRequestedDimension) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_range = [&](int l, int r) {
    range* rg = s.MakeRange();
    rg->Left_expr(make_const("UINT:" + std::to_string(l), 32, vpiUIntConst));
    rg->Right_expr(make_const("UINT:" + std::to_string(r), 32, vpiUIntConst));
    return rg;
  };
  // module top; logic [31:0] arr [15:0];
  module_inst* top = s.MakeModule_inst();
  top->VpiName("top");
  logic_typespec* elem_ts = s.MakeLogic_typespec();
  VectorOfrange* packed = s.MakeRangeVec();
  packed->push_back(make_range(31, 0));
  elem_ts->Ranges(packed);
  logic_net* elem = s.MakeLogic_net();
  elem->VpiName("arr");
  ref_typespec* elem_rt = s.MakeRef_typespec();
  elem_rt->Actual_typespec(elem_ts);
  elem->Typespec(elem_rt);
  array_net* arr = s.MakeArray_net();
  arr->VpiName("arr");
  VectorOfrange* unpacked = s.MakeRangeVec();
  unpacked->push_back(make_range(15, 0));
  arr->Ranges(unpacked);
  VectorOfnet* nets = s.MakeNetVec();
  nets->push_back(elem);
  arr->Nets(nets);
  VectorOfarray_net* array_nets = s.MakeArray_netVec();
  array_nets->push_back(arr);
  top->Array_nets(array_nets);

  auto query = [&](const std::string& fn, int dim) -> int64_t {
    sys_func_call* call = s.MakeSys_func_call();
    call->VpiName(fn);
    VectorOfany* args = s.MakeAnyVec();
    ref_obj* ref = s.MakeRef_obj();
    ref->VpiName("arr");
    ref->Actual_group(arr);
    args->push_back(ref);
    args->push_back(make_const("UINT:" + std::to_string(dim), 32, vpiUIntConst));
    call->Tf_call_args(args);
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(call, invalidValue, top, nullptr);
    if (r == nullptr || invalidValue || r->UhdmType() != uhdmconstant) return -999;
    return eval.get_value(invalidValue, r);
  };
  EXPECT_EQ(query("$size", 1), 16);
  EXPECT_EQ(query("$size", 2), 32);
  EXPECT_EQ(query("$left", 1), 15);
  EXPECT_EQ(query("$right", 1), 0);
  EXPECT_EQ(query("$left", 2), 31);
  EXPECT_EQ(query("$right", 2), 0);
  EXPECT_EQ(query("$high", 2), 31);
  EXPECT_EQ(query("$low", 2), 0);
}

// `$bits`, `$size` and `$high` of a data type operand (`$bits(logic [N-1:0])`, which
// Surelog passes as one ref_typespec, Surelog#4719), sized in the instance
// that holds N.
TEST(ExprReduceTest, BitsOfATypespecOperand) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  // module top; parameter N = 5;
  module_inst* top = s.MakeModule_inst();
  top->VpiName("top");
  parameter* n = s.MakeParameter();
  n->VpiName("N");
  n->VpiParent(top);
  top->Parameters(s.MakeAnyVec());
  top->Parameters()->push_back(n);
  param_assign* pa = s.MakeParam_assign();
  pa->VpiParent(top);
  pa->Lhs(n);
  pa->Rhs(make_const("UINT:5", 32, vpiUIntConst));
  top->Param_assigns(s.MakeParam_assignVec());
  top->Param_assigns()->push_back(pa);
  // [N-1:0], then [3:0]
  auto n_minus_1 = [&]() {
    operation* op = s.MakeOperation();
    op->VpiOpType(vpiSubOp);
    ref_obj* ref = s.MakeRef_obj();
    ref->VpiName("N");
    ref->Actual_group(n);
    op->Operands(s.MakeAnyVec());
    op->Operands()->push_back(ref);
    op->Operands()->push_back(make_const("UINT:1", 32, vpiUIntConst));
    return op;
  };
  auto query = [&](const std::string& fn, bool twoDims) -> int64_t {
    logic_typespec* ts = s.MakeLogic_typespec();
    VectorOfrange* ranges = s.MakeRangeVec();
    range* r1 = s.MakeRange();
    r1->Left_expr(n_minus_1());
    r1->Right_expr(make_const("UINT:0", 32, vpiUIntConst));
    ranges->push_back(r1);
    if (twoDims) {
      range* r2 = s.MakeRange();
      r2->Left_expr(make_const("UINT:3", 32, vpiUIntConst));
      r2->Right_expr(make_const("UINT:0", 32, vpiUIntConst));
      ranges->push_back(r2);
    }
    ts->Ranges(ranges);
    sys_func_call* call = s.MakeSys_func_call();
    call->VpiName(fn);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->VpiParent(call);
    rt->Actual_typespec(ts);
    VectorOfany* args = s.MakeAnyVec();
    args->push_back(rt);
    call->Tf_call_args(args);
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(call, invalidValue, top, nullptr);
    if (r == nullptr || invalidValue || r->UhdmType() != uhdmconstant)
      return -999;
    return eval.get_value(invalidValue, r);
  };
  EXPECT_EQ(query("$bits", false), 5);
  EXPECT_EQ(query("$bits", true), 20);
  EXPECT_EQ(query("$size", false), 5);
  EXPECT_EQ(query("$size", true), 5);
  EXPECT_EQ(query("$high", true), 4);
  EXPECT_EQ(query("$low", true), 0);
}

// An element select of a packed table whose folded value is spelled HEX:
// (or UINT:) must still be an ELEMENT select: `T[10]` on a
// `logic [15:0][3:0] T = 64'h21748F3EDA09B65C` is 4'hF, not bit 10 (1'b1).
// reducePackedElemSelect used to accept BIN: values only.
TEST(ExprReduceTest, PackedElemSelectOnHexTable) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_range = [&](int l, int r) {
    range* rg = s.MakeRange();
    rg->Left_expr(make_const("UINT:" + std::to_string(l), 32, vpiUIntConst));
    rg->Right_expr(make_const("UINT:" + std::to_string(r), 32, vpiUIntConst));
    return rg;
  };
  // module top; localparam logic [15:0][3:0] T = 64'h21748F3EDA09B65C;
  module_inst* top = s.MakeModule_inst();
  top->VpiName("top");
  logic_typespec* tts = s.MakeLogic_typespec();
  VectorOfrange* rgs = s.MakeRangeVec();
  rgs->push_back(make_range(15, 0));
  rgs->push_back(make_range(3, 0));
  tts->Ranges(rgs);
  parameter* T = s.MakeParameter();
  T->VpiName("T");
  ref_typespec* trt = s.MakeRef_typespec();
  trt->Actual_typespec(tts);
  T->Typespec(trt);
  constant* value = make_const("HEX:21748F3EDA09B65C", 64, vpiHexConst);
  param_assign* pa = s.MakeParam_assign();
  pa->Lhs(T);
  pa->Rhs(value);
  VectorOfparam_assign* pas = s.MakeParam_assignVec();
  pas->push_back(pa);
  top->Param_assigns(pas);

  auto elem = [&](int idx) -> int64_t {
    bit_select* sel = s.MakeBit_select();
    sel->VpiName("T");
    sel->VpiIndex(make_const("UINT:" + std::to_string(idx), 32, vpiUIntConst));
    ExprEval eval;
    // Surelog hands the base parameter's DECLARED typespec to the evaluator
    // through this functor (the folded value constant carries none).
    eval.setGetTypespecFunctor(
        [&](std::string_view name, const any*, const any*) -> any* {
          return (name == "T") ? (any*)tts : nullptr;
        });
    bool invalidValue = false;
    expr* r = eval.reduceExpr(sel, invalidValue, top, nullptr);
    if (r == nullptr || invalidValue || r->UhdmType() != uhdmconstant) return -999;
    if (r->VpiSize() != 4) return -(1000 + r->VpiSize());
    return eval.get_value(invalidValue, r);
  };
  EXPECT_EQ(elem(10), 0xF);
  EXPECT_EQ(elem(1), 0x5);
  EXPECT_EQ(elem(15), 0x2);
  EXPECT_EQ(elem(0), 0xC);
}

// An element of a packed parameter whose elements are ONE bit wide is an
// element too: `P[1]` of `logic [1:0][0:0] P = 2'b10` is 1'b1, and `A[0]` of
// `logic [0:2][0:0] A = 3'b011` is 1'b0.  No element was made for a 1-bit
// width, and the select of a multi-dimensional packed type was then left
// unfolded: OpenTitan / Caliptra prim_count's `ResetValues[k]` with Width 1,
// handed down to a flop's own ResetValue, read as an expression loop and the
// flop reset to 0 (uhdm2rtlil#2590).
TEST(ExprReduceTest, PackedElemSelectOfOneBitElements) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_range = [&](int l, int r) {
    range* rg = s.MakeRange();
    rg->Left_expr(make_const("UINT:" + std::to_string(l), 32, vpiUIntConst));
    rg->Right_expr(make_const("UINT:" + std::to_string(r), 32, vpiUIntConst));
    return rg;
  };
  auto make_type = [&](int l, int r) {
    logic_typespec* ts = s.MakeLogic_typespec();
    VectorOfrange* rgs = s.MakeRangeVec();
    rgs->push_back(make_range(l, r));
    rgs->push_back(make_range(0, 0));
    ts->Ranges(rgs);
    return ts;
  };
  // module top;
  //   localparam logic [1:0][0:0] P = 2'b10;
  //   localparam logic [0:2][0:0] A = 3'b011;
  module_inst* top = s.MakeModule_inst();
  top->VpiName("top");
  logic_typespec* pts = make_type(1, 0);
  logic_typespec* ats = make_type(0, 2);
  VectorOfparam_assign* pas = s.MakeParam_assignVec();
  auto add_param = [&](const char* name, logic_typespec* ts, constant* v) {
    parameter* p = s.MakeParameter();
    p->VpiName(name);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->Actual_typespec(ts);
    p->Typespec(rt);
    param_assign* pa = s.MakeParam_assign();
    pa->Lhs(p);
    pa->Rhs(v);
    pas->push_back(pa);
  };
  add_param("P", pts, make_const("BIN:10", 2, vpiBinaryConst));
  add_param("A", ats, make_const("BIN:011", 3, vpiBinaryConst));
  top->Param_assigns(pas);

  auto elem = [&](const char* name, int idx) -> int64_t {
    bit_select* sel = s.MakeBit_select();
    sel->VpiName(name);
    sel->VpiIndex(make_const("UINT:" + std::to_string(idx), 32, vpiUIntConst));
    ExprEval eval;
    eval.setGetTypespecFunctor(
        [&](std::string_view n, const any*, const any*) -> any* {
          if (n == "P") return (any*)pts;
          if (n == "A") return (any*)ats;
          return nullptr;
        });
    bool invalidValue = false;
    expr* r = eval.reduceExpr(sel, invalidValue, top, nullptr);
    if (r == nullptr || invalidValue || r->UhdmType() != uhdmconstant) return -999;
    if (r->VpiSize() != 1) return -(1000 + r->VpiSize());
    return eval.get_value(invalidValue, r);
  };
  EXPECT_EQ(elem("P", 1), 1);
  EXPECT_EQ(elem("P", 0), 0);
  EXPECT_EQ(elem("A", 0), 0);
  EXPECT_EQ(elem("A", 1), 1);
  EXPECT_EQ(elem("A", 2), 1);
}

// A replication count ABOVE the old 1000 clamp must fold to the FULL width,
// and an absurd count must FAIL the reduction rather than be truncated to a
// plausible-looking one.
//
// The clamp (`if (n > 1000) n = 1000;`) silently produced a SHORTER constant
// than the source asks for, and every consumer then zero-extends it to the
// expected width: T-Head's OpenC910 masks 1024 PLIC interrupts with
// `{{(INT_NUM-1){1'b1}}, 1'b0}`, so the mask folded to 1001 bits instead of
// 1024 and the top 23 bits of each hart's interrupt-enable were forced to 0,
// with no diagnostic anywhere.
TEST(ExprReduceTest, ReplicationCountAboveOneThousand) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto make_op = [&](int type, std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;

  // {1023{1'b1}} is 1023 bits, not 1000.
  bool invalidValue = false;
  expr* r = eval.reduceExpr(
      make_op(vpiMultiConcatOp, {make_const("UINT:1023", 32, vpiUIntConst),
                                 make_const("BIN:1", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(r->VpiSize(), 1023);

  // The OpenC910 mask shape: {{1023{1'b1}}, 1'b0} is 1024 bits.
  invalidValue = false;
  expr* mask = eval.reduceExpr(
      make_op(vpiConcatOp,
              {make_op(vpiMultiConcatOp,
                       {make_const("UINT:1023", 32, vpiUIntConst),
                        make_const("BIN:1", 1, vpiBinaryConst)}),
               make_const("BIN:0", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  ASSERT_NE(mask, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(mask->VpiSize(), 1024);

  // An absurd count is reported invalid, never silently truncated.
  invalidValue = false;
  eval.reduceExpr(
      make_op(vpiMultiConcatOp,
              {make_const("UINT:4294967295", 64, vpiUIntConst),
               make_const("BIN:1", 1, vpiBinaryConst)}),
      invalidValue, nullptr, nullptr);
  EXPECT_TRUE(invalidValue);
}

// A struct-returning constant function whose body builds the result with an
// ASSIGNMENT PATTERN over its formals -- PULP obi_pkg's
//   function automatic obi_cfg_t obi_default_cfg(int unsigned AddrWidth, ...);
//     obi_default_cfg = '{AddrWidth: AddrWidth, DataWidth: DataWidth, ...};
//   localparam obi_cfg_t ObiDefaultConfig = obi_default_cfg(32, 32, 1, ...);
// -- must evaluate to the BIN constant the pattern denotes, with the formals
// bound.  It came back as the pattern itself, whose formal references are
// meaningless outside the call, and every parameter taking the call carried
// it: `ObiCfg.DataWidth` then measured 1 bit in every OBI module.
TEST(ExprReduceTest, StructReturningFunctionPatternFolds) {
  Serializer s;
  auto make_const = [&](int64_t v) {
    constant* c = s.MakeConstant();
    c->VpiValue("UINT:" + std::to_string(v));
    c->VpiDecompile(std::to_string(v));
    c->VpiSize(64);
    c->VpiConstType(vpiUIntConst);
    return c;
  };
  // typedef struct packed { int unsigned AddrWidth, DataWidth, IdWidth; } cfg_t;
  struct_typespec* cfg = s.MakeStruct_typespec();
  cfg->VpiName("cfg_t");
  cfg->VpiPacked(true);
  VectorOftypespec_member* members = s.MakeTypespec_memberVec();
  const char* names[3] = {"AddrWidth", "DataWidth", "IdWidth"};
  for (const char* n : names) {
    typespec_member* m = s.MakeTypespec_member();
    m->VpiName(n);
    int_typespec* it = s.MakeInt_typespec();
    ref_typespec* rt = s.MakeRef_typespec();
    rt->Actual_typespec(it);
    rt->VpiParent(m);
    m->Typespec(rt);
    m->VpiParent(cfg);
    members->push_back(m);
  }
  cfg->Members(members);
  // function automatic cfg_t default_cfg(int unsigned AddrWidth, DataWidth, IdWidth);
  function* fn = s.MakeFunction();
  fn->VpiName("default_cfg");
  VectorOfio_decl* ios = s.MakeIo_declVec();
  for (const char* n : names) {
    io_decl* io = s.MakeIo_decl();
    io->VpiName(n);
    io->VpiDirection(vpiInput);
    int_typespec* it = s.MakeInt_typespec();
    ref_typespec* rt = s.MakeRef_typespec();
    rt->Actual_typespec(it);
    rt->VpiParent(io);
    io->Typespec(rt);
    io->VpiParent(fn);
    ios->push_back(io);
  }
  fn->Io_decls(ios);
  struct_var* ret = s.MakeStruct_var();
  ret->VpiName("default_cfg");
  ref_typespec* rrt = s.MakeRef_typespec();
  rrt->Actual_typespec(cfg);
  rrt->VpiParent(ret);
  ret->Typespec(rrt);
  fn->Return(ret);
  //   default_cfg = '{AddrWidth: AddrWidth, DataWidth: DataWidth, IdWidth: IdWidth};
  operation* pat = s.MakeOperation();
  pat->VpiOpType(vpiAssignmentPatternOp);
  VectorOfany* ops = s.MakeAnyVec();
  for (const char* n : names) {
    tagged_pattern* tp = s.MakeTagged_pattern();
    string_typespec* tag = s.MakeString_typespec();
    tag->VpiName(n);
    ref_typespec* trt = s.MakeRef_typespec();
    trt->Actual_typespec(tag);
    trt->VpiParent(tp);
    tp->Typespec(trt);
    ref_obj* formal = s.MakeRef_obj();
    formal->VpiName(n);
    formal->VpiParent(tp);
    tp->Pattern(formal);
    tp->VpiParent(pat);
    ops->push_back(tp);
  }
  pat->Operands(ops);
  assignment* asg = s.MakeAssignment();
  ref_obj* lhs = s.MakeRef_obj();
  lhs->VpiName("default_cfg");
  asg->Lhs(lhs);
  asg->Rhs(pat);
  pat->VpiParent(asg);
  asg->VpiParent(fn);
  fn->Stmt(asg);
  module_inst* top = s.MakeModule_inst();
  top->VpiName("top");
  // localparam cfg_t DefaultCfg = default_cfg(32, 32, 1);
  std::vector<any*> args = {make_const(32), make_const(32), make_const(1)};
  ExprEval eval;
  bool invalidValue = false;
  expr* r = eval.evalFunc(fn, &args, invalidValue, top, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  ASSERT_EQ(r->UhdmType(), uhdmconstant);
  constant* c = (constant*)r;
  EXPECT_EQ(c->VpiSize(), 96);
  std::string v(c->VpiValue());
  ASSERT_EQ(v.substr(0, 4), "BIN:");
  std::string bits = v.substr(4);
  ASSERT_EQ(bits.size(), 96u);
  // first member at the MSB: AddrWidth = 32, DataWidth = 32, IdWidth = 1
  EXPECT_EQ(std::stoull(bits.substr(0, 32), nullptr, 2), 32u);
  EXPECT_EQ(std::stoull(bits.substr(32, 32), nullptr, 2), 32u);
  EXPECT_EQ(std::stoull(bits.substr(64, 32), nullptr, 2), 1u);
}

// A function whose body is an empty block (VHDL `function f(...) return
// integer is begin end;`) has a begin with no statement list.  evalFunc walked
// `*st->Stmts()` and dereferenced the null list.  It must not crash.
TEST(ExprReduceTest, FunctionWithEmptyBodyDoesNotCrash) {
  Serializer s;
  for (bool named : {false, true}) {
    function* fn = s.MakeFunction();
    fn->VpiName("one");
    VectorOfio_decl* ios = s.MakeIo_declVec();
    io_decl* io = s.MakeIo_decl();
    io->VpiName("par1");
    io->VpiDirection(vpiInput);
    io->VpiParent(fn);
    ios->push_back(io);
    fn->Io_decls(ios);
    int_var* ret = s.MakeInt_var();
    ret->VpiName("one");
    ref_typespec* rrt = s.MakeRef_typespec();
    rrt->Actual_typespec(s.MakeInt_typespec());
    rrt->VpiParent(ret);
    ret->Typespec(rrt);
    fn->Return(ret);
    if (named) {
      named_begin* body = s.MakeNamed_begin();
      body->VpiParent(fn);
      fn->Stmt(body);
    } else {
      begin* body = s.MakeBegin();
      body->VpiParent(fn);
      fn->Stmt(body);
    }
    module_inst* top = s.MakeModule_inst();
    top->VpiName("top");
    constant* arg = s.MakeConstant();
    arg->VpiValue("UINT:3");
    arg->VpiConstType(vpiUIntConst);
    arg->VpiSize(32);
    std::vector<any*> args = {arg};
    ExprEval eval;
    bool invalidValue = false;
    eval.evalFunc(fn, &args, invalidValue, top, nullptr, /*muteError=*/true);
  }
}

// A conversion to an array of bits keeps its operand's bits: VHDL's
// `bit_vector(f)`, f returning "0011", is the 4-bit "0011" -- not the
// one-bit image of its low bit (Surelog #4794).  A conversion to a scalar
// bit is still one bit.
TEST(ExprReduceTest, CastToBitVectorKeepsWidth) {
  Serializer s;
  auto cast = [&](bool vector) {
    constant* c = s.MakeConstant();
    c->VpiValue("BIN:0011");
    c->VpiSize(4);
    c->VpiConstType(vpiBinaryConst);
    bit_typespec* bt = s.MakeBit_typespec();
    bt->VpiVector(vector);
    operation* op = s.MakeOperation();
    op->VpiOpType(vpiCastOp);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->VpiParent(op);
    rt->Actual_typespec(bt);
    op->Typespec(rt);
    VectorOfany* operands = s.MakeAnyVec();
    operands->push_back(c);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  bool invalidValue = false;
  expr* r = eval.reduceExpr(cast(true), invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(r->VpiSize(), 4);
  EXPECT_EQ(eval.get_value(invalidValue, r), 3);
  invalidValue = false;
  r = eval.reduceExpr(cast(false), invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(r->VpiSize(), 1);
  EXPECT_EQ(eval.get_value(invalidValue, r), 1);
  // bit [1:0]'(4'b0011): the range's width, 2'b11.
  operation* sized = cast(true);
  bit_typespec* bt = (bit_typespec*)sized->Typespec()->Actual_typespec();
  range* rg = s.MakeRange();
  constant* l = s.MakeConstant();
  l->VpiValue("UINT:1");
  l->VpiConstType(vpiUIntConst);
  l->VpiSize(64);
  constant* rr = s.MakeConstant();
  rr->VpiValue("UINT:0");
  rr->VpiConstType(vpiUIntConst);
  rr->VpiSize(64);
  rg->Left_expr(l);
  rg->Right_expr(rr);
  bt->Ranges(s.MakeRangeVec());
  bt->Ranges()->push_back(rg);
  invalidValue = false;
  r = eval.reduceExpr(sized, invalidValue, nullptr, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(r->VpiSize(), 2);
  EXPECT_EQ(eval.get_value(invalidValue, r), 3);
}

namespace {
constant* IntConst(Serializer& s, int v) {
  constant* c = s.MakeConstant();
  c->VpiValue("UINT:" + std::to_string(v));
  c->VpiDecompile(std::to_string(v));
  c->VpiSize(64);
  c->VpiConstType(vpiUIntConst);
  return c;
}

// `constant name : integer := v;` declared in `sc`.
parameter* ConstantIn(Serializer& s, scope* sc, std::string_view name, int v) {
  parameter* p = s.MakeParameter();
  p->VpiName(name);
  p->VpiParent(sc);
  if (sc->Parameters() == nullptr) sc->Parameters(s.MakeAnyVec());
  sc->Parameters()->push_back(p);
  param_assign* pa = s.MakeParam_assign();
  pa->VpiParent(sc);
  pa->Lhs(p);
  pa->Rhs(IntConst(s, v));
  if (sc->Param_assigns() == nullptr) sc->Param_assigns(s.MakeParam_assignVec());
  sc->Param_assigns()->push_back(pa);
  return p;
}
}  // namespace

// x, bound to the constant x of a VHDL process, has that constant's value:
// not the value of the instance's x (Surelog #4783).  A VHDL external
// constant whose leaf is bound has the value of the constant it names
// (Surelog #4787).
TEST(ExprReduceTest, ProcessConstantAndExternalConstant) {
  Serializer s;
  module_inst* m = s.MakeModule_inst();
  m->VpiName("work@m");
  ConstantIn(s, m, "x", 5);
  always* proc = s.MakeAlways();
  proc->VpiParent(m);
  begin* body = s.MakeBegin();
  body->VpiParent(proc);
  proc->Stmt(body);
  parameter* px = ConstantIn(s, body, "x", 10);
  ref_obj* x = s.MakeRef_obj();
  x->VpiName("x");
  x->Actual_group(px);
  ExprEval eval;
  bool invalidValue = false;
  expr* r = eval.reduceExpr(x, invalidValue, m, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(eval.get_value(invalidValue, r), 10);

  gen_scope* b1 = s.MakeGen_scope();
  b1->VpiName("b1");
  b1->VpiParent(m);
  parameter* k = ConstantIn(s, b1, "k", 42);
  hier_path* hp = s.MakeHier_path();
  hp->VpiName("^.b1.k");
  hp->VpiExternalName(true);
  hp->Path_elems(s.MakeAnyVec());
  for (std::string_view n : {"^", "b1", "k"}) {
    ref_obj* e = s.MakeRef_obj();
    e->VpiName(n);
    e->VpiParent(hp);
    hp->Path_elems()->push_back(e);
  }
  any_cast<ref_obj*>(hp->Path_elems()->at(1))->Actual_group(b1);
  any_cast<ref_obj*>(hp->Path_elems()->back())->Actual_group(k);
  invalidValue = false;
  r = eval.reduceExpr(hp, invalidValue, m, nullptr);
  ASSERT_NE(r, nullptr);
  EXPECT_FALSE(invalidValue);
  EXPECT_EQ(eval.get_value(invalidValue, r), 42);
}

// VHDL TIME literals (vpiTimeConst) are scaled to femtoseconds before they
// are folded: `1 ns = 1000 ps` is TRUE, `10 ns / 1 ps` is 10000 (Surelog
// #4805).  A TIME value that is not a TIME constant is not folded.
TEST(ExprReduceTest, VhdlTimeOperandsScaledToFemtoseconds) {
  Serializer s;
  auto time = [&](const std::string& n, const std::string& unit) {
    constant* c = s.MakeConstant();
    c->VpiValue("UINT:" + n);
    c->VpiDecompile(n + unit);
    c->VpiSize(64);
    c->VpiConstType(vpiTimeConst);
    return c;
  };
  auto integer = [&](int64_t v) {
    constant* c = s.MakeConstant();
    c->VpiValue("INT:" + std::to_string(v));
    c->VpiDecompile(std::to_string(v));
    c->VpiSize(64);
    c->VpiConstType(vpiIntConst);
    return c;
  };
  auto op = [&](int type, std::vector<any*> ops) {
    operation* o = s.MakeOperation();
    o->VpiOpType(type);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* x : ops) operands->push_back(x);
    o->Operands(operands);
    return o;
  };
  ExprEval eval;
  auto value = [&](any* e) {
    bool invalid = false;
    expr* r = eval.reduceExpr(e, invalid, nullptr, nullptr);
    EXPECT_FALSE(invalid);
    const constant* c = any_cast<const constant*>(r);
    return c ? std::string(c->VpiValue()) + " " + std::string(c->VpiDecompile())
             : std::string("not folded");
  };
  EXPECT_EQ(value(op(vpiEqOp, {time("1", "ns"), time("1000", "ps")})),
            "BIN:1 1");
  EXPECT_EQ(value(op(vpiNeqOp, {time("1", "ns"), time("1000", "ps")})),
            "BIN:0 0");
  EXPECT_EQ(value(op(vpiGtOp, {time("1", "us"), time("999", "ns")})),
            "BIN:1 1");
  EXPECT_EQ(value(op(vpiLtOp, {time("1", "us"), time("999", "ns")})),
            "BIN:0 0");
  EXPECT_EQ(value(op(vpiDivOp, {time("10", "ns"), time("1", "ps")})),
            "INT:10000 10000");
  EXPECT_EQ(value(op(vpiAddOp, {time("1", "ns"), time("2", "ps")})),
            "UINT:1002 1002ps");
  EXPECT_EQ(value(op(vpiSubOp, {time("1", "ns"), time("1", "ps")})),
            "UINT:999 999ps");
  EXPECT_EQ(value(op(vpiMultOp, {time("3", "ns"), integer(2)})), "UINT:6 6ns");
  EXPECT_EQ(value(op(vpiMultOp, {integer(2), time("3", "ns")})), "UINT:6 6ns");
  EXPECT_EQ(value(op(vpiDivOp, {time("1", "ns"), integer(3)})),
            "UINT:333333 333333fs");
  EXPECT_EQ(value(op(vpiModOp, {time("1", "ns"), time("300", "ps")})),
            "UINT:100 100ps");
  EXPECT_EQ(value(op(vpiEqOp, {op(vpiAddOp, {time("1", "ns"), time("1", "ps")}),
                               time("1001", "ps")})),
            "BIN:1 1");
  // A real literal: 1.5 ns is 1500 ps.
  constant* r15 = time("1.5", "ns");
  r15->VpiValue("REAL:1.5");
  EXPECT_EQ(value(op(vpiEqOp, {r15, time("1500", "ps")})), "BIN:1 1");
  // A negative result, an unknown unit: not folded.
  EXPECT_EQ(value(op(vpiSubOp, {time("1", "ps"), time("1", "ns")})),
            "not folded");
  EXPECT_EQ(value(op(vpiMinusOp, {time("1", "ns")})), "not folded");
  EXPECT_EQ(value(op(vpiEqOp, {time("1", "xs"), time("1", "ns")})),
            "not folded");
}

// A string concatenated with an 8-bit value (VHDL `SOH & "ab"`): the value
// is one character, not eight '0' / '1' characters (Surelog #4804).
TEST(ExprReduceTest, CharacterAndStringConcatenation) {
  Serializer s;
  auto make_const = [&](const std::string& v, int size, int ctype) {
    constant* c = s.MakeConstant();
    c->VpiValue(v);
    c->VpiSize(size);
    c->VpiConstType(ctype);
    return c;
  };
  auto concat = [&](std::vector<any*> ops) {
    operation* op = s.MakeOperation();
    op->VpiOpType(vpiConcatOp);
    VectorOfany* operands = s.MakeAnyVec();
    for (any* o : ops) operands->push_back(o);
    op->Operands(operands);
    return op;
  };
  ExprEval eval;
  bool invalidValue = false;
  expr* r =
      eval.reduceExpr(concat({make_const("UINT:1", 8, vpiUIntConst),
                              make_const("STRING:ab", 16, vpiStringConst)}),
                      invalidValue, nullptr, nullptr);
  const constant* c = any_cast<const constant*>(r);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiConstType(), vpiStringConst);
  EXPECT_EQ(c->VpiValue(), std::string("STRING:") + '\x01' + "ab");
  EXPECT_EQ(c->VpiSize(), 24);

  // "ab" & 'c' & "d"
  invalidValue = false;
  r = eval.reduceExpr(concat({make_const("STRING:ab", 16, vpiStringConst),
                              make_const("UINT:99", 8, vpiUIntConst),
                              make_const("STRING:d", 8, vpiStringConst)}),
                      invalidValue, nullptr, nullptr);
  c = any_cast<const constant*>(r);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiValue(), std::string("STRING:abcd"));

  // NUL & "": not folded (a string value does not hold NUL).
  invalidValue = false;
  r = eval.reduceExpr(concat({make_const("UINT:0", 8, vpiUIntConst),
                              make_const("STRING:ab", 16, vpiStringConst)}),
                      invalidValue, nullptr, nullptr);
  EXPECT_EQ(any_cast<const constant*>(r), nullptr);

  // Bits that are not whole characters: not folded.
  invalidValue = false;
  r = eval.reduceExpr(concat({make_const("BIN:101", 3, vpiBinaryConst),
                              make_const("STRING:ab", 16, vpiStringConst)}),
                      invalidValue, nullptr, nullptr);
  EXPECT_EQ(any_cast<const constant*>(r), nullptr);
}

// A binary fold reads each operand's value with its own validity: a
// constant second operand does not make a first one that has no value
// valid.  `real(x) > 2.5` with x a port folded to FALSE, and
// `real(x) + 1.0` to 1.0 (Surelog #4843).
TEST(ExprReduceTest, NonConstantOperandIsNotFolded) {
  Serializer s;
  auto real_const = [&](const std::string& v) {
    constant* c = s.MakeConstant();
    c->VpiValue("REAL:" + v);
    c->VpiSize(64);
    c->VpiConstType(vpiRealConst);
    return c;
  };
  // real(x): a conversion of a port, which has no value.
  auto converted_port = [&]() {
    ref_obj* x = s.MakeRef_obj();
    x->VpiName("x");
    operation* cast = s.MakeOperation();
    cast->VpiOpType(vpiCastOp);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->VpiParent(cast);
    rt->Actual_typespec(s.MakeReal_typespec());
    cast->Typespec(rt);
    cast->Operands(s.MakeAnyVec());
    cast->Operands()->push_back(x);
    return cast;
  };
  auto make_op = [&](int type, any* a, any* b) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    op->Operands(s.MakeAnyVec());
    op->Operands()->push_back(a);
    op->Operands()->push_back(b);
    return op;
  };
  ExprEval eval;
  for (int type : {vpiGtOp, vpiLtOp, vpiEqOp, vpiAddOp, vpiSubOp, vpiMultOp,
                   vpiDivOp}) {
    for (bool constantFirst : {false, true}) {
      bool invalidValue = false;
      any* k = real_const("2.5");
      any* x = converted_port();
      expr* r = eval.reduceExpr(constantFirst ? make_op(type, k, x)
                                              : make_op(type, x, k),
                                invalidValue, nullptr, nullptr, true);
      EXPECT_EQ(any_cast<const constant*>(r), nullptr)
          << type << (constantFirst ? " k op x" : " x op k");
    }
  }
}

// A conversion to an unconstrained vector of std_ulogic -- a logic_typespec
// without a range, VHDL `std_ulogic_vector(c)`, `signed'("11")` -- is not
// folded: its size() is the element's, and a 4-bit constant folded to its
// low bit (Surelog #4844); as a number, its bits would lose the type's
// signedness in the operations above it.
TEST(ExprReduceTest, CastToUnconstrainedLogicVectorIsNotTruncated) {
  Serializer s;
  constant* c = s.MakeConstant();
  c->VpiValue("BIN:1100");
  c->VpiSize(4);
  c->VpiConstType(vpiBinaryConst);
  logic_typespec* lt = s.MakeLogic_typespec();
  lt->VpiVector(true);
  operation* cast = s.MakeOperation();
  cast->VpiOpType(vpiCastOp);
  ref_typespec* rt = s.MakeRef_typespec();
  rt->VpiParent(cast);
  rt->Actual_typespec(lt);
  cast->Typespec(rt);
  cast->Operands(s.MakeAnyVec());
  cast->Operands()->push_back(c);
  ExprEval eval;
  bool invalidValue = false;
  expr* r = eval.reduceExpr(cast, invalidValue, nullptr, nullptr, true);
  ASSERT_NE(r, nullptr);
  if (const constant* k = any_cast<const constant*>(r)) {
    EXPECT_EQ(k->VpiSize(), 4);
    EXPECT_EQ(std::string(k->VpiValue()), "BIN:1100");
  }
}

// A comparison with an unsigned operand is unsigned, at the width of the
// wider operand (IEEE 1800-2017 11.8.1): a 4-bit signed -1 equals 4'b1111
// (Surelog #4860).
TEST(ExprReduceTest, CompareSignedWithUnsignedLiteralIsUnsigned) {
  Serializer s;
  auto make_const = [&](std::string_view value, int size, int type,
                        std::string_view decompile) {
    constant* c = s.MakeConstant();
    c->VpiValue(value);
    c->VpiSize(size);
    c->VpiConstType(type);
    c->VpiDecompile(decompile);
    return c;
  };
  auto compare = [&](int type, any* a, any* b) {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    op->Operands(s.MakeAnyVec());
    op->Operands()->push_back(a);
    op->Operands()->push_back(b);
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(op, invalidValue, nullptr, nullptr, true);
    const constant* k = any_cast<const constant*>(r);
    EXPECT_FALSE(invalidValue);
    return k ? std::string(k->VpiValue()) : std::string("<none>");
  };
  // `a == 4'b1111` with `logic signed [3:0] a = -1`.
  EXPECT_EQ(compare(vpiEqOp, make_const("INT:-1", 4, vpiIntConst, "-1"),
                    make_const("BIN:1111", 4, vpiBinaryConst, "4'b1111")),
            "BIN:1");
  EXPECT_EQ(
      compare(vpiNeqOp,
              make_const("BIN:11111111", 8, vpiBinaryConst, "8'b11111111"),
              make_const("INT:-1", 8, vpiIntConst, "-1")),
      "BIN:0");
  // Zero-extended to 8 bits, 4'b1111 is 15, not -1.
  EXPECT_EQ(compare(vpiEqOp, make_const("INT:-1", 8, vpiIntConst, "-1"),
                    make_const("BIN:1111", 4, vpiBinaryConst, "4'b1111")),
            "BIN:0");
  // Unsigned: -1 is the largest 4-bit value.
  EXPECT_EQ(compare(vpiLtOp, make_const("INT:-1", 4, vpiIntConst, "-1"),
                    make_const("BIN:0001", 4, vpiBinaryConst, "4'b0001")),
            "BIN:0");
  // Both signed (`4'sb1111`): no unsigned operand, -1 < 1.
  EXPECT_EQ(compare(vpiLtOp, make_const("INT:-1", 4, vpiIntConst, "-1"),
                    make_const("BIN:0001", 4, vpiBinaryConst, "4'sb0001")),
            "BIN:1");
}

// `$signed` reads its operand's bits as two's complement (IEEE 1800-2017
// 20.5), and a size cast keeps the signedness of its operand as written
// (6.24.1, 11.8.1).  `32'($signed(8'(-5)))` folded to -123: `$signed` read
// 8'hFB as sign and magnitude (Surelog #4919).
TEST(ExprReduceTest, SizeCastKeepsOperandSignedness) {
  Serializer s;
  auto make_const = [&](std::string_view value, int size, int type,
                        std::string_view decompile) {
    constant* c = s.MakeConstant();
    c->VpiValue(value);
    c->VpiSize(size);
    c->VpiConstType(type);
    c->VpiDecompile(decompile);
    return c;
  };
  auto size_cast = [&](uint64_t width, any* operand) {
    integer_typespec* its = s.MakeInteger_typespec();
    its->VpiValue("UINT:" + std::to_string(width));
    operation* cast = s.MakeOperation();
    cast->VpiOpType(vpiCastOp);
    ref_typespec* rt = s.MakeRef_typespec();
    rt->VpiParent(cast);
    rt->Actual_typespec(its);
    cast->Typespec(rt);
    cast->Operands(s.MakeAnyVec());
    cast->Operands()->push_back(operand);
    operand->VpiParent(cast);
    return cast;
  };
  auto sys_call = [&](std::string_view name, any* operand) {
    sys_func_call* call = s.MakeSys_func_call();
    call->VpiName(name);
    call->Tf_call_args(s.MakeAnyVec());
    call->Tf_call_args()->push_back(operand);
    operand->VpiParent(call);
    return call;
  };
  // `-5`, an unsized decimal: signed.
  auto minus5 = [&]() {
    operation* op = s.MakeOperation();
    op->VpiOpType(vpiMinusOp);
    op->Operands(s.MakeAnyVec());
    constant* five = make_const("UINT:5", 64, vpiUIntConst, "5");
    op->Operands()->push_back(five);
    five->VpiParent(op);
    return op;
  };
  auto fold = [&](any* e) {
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(e, invalidValue, nullptr, nullptr, true);
    const constant* k = any_cast<const constant*>(r);
    if (invalidValue || k == nullptr) return std::string("<none>");
    return std::string(k->VpiValue()) + "/" + std::to_string(k->VpiSize());
  };
  // `$signed(8'hFB)`, `$signed(8'd251)`: -5; `$signed(8'd5)`: 5.
  EXPECT_EQ(
      fold(sys_call("$signed", make_const("HEX:FB", 8, vpiHexConst, "8'hFB"))),
      "INT:-5/8");
  EXPECT_EQ(fold(sys_call("$signed",
                          make_const("DEC:251", 8, vpiDecConst, "8'd251"))),
            "INT:-5/8");
  EXPECT_EQ(
      fold(sys_call("$signed", make_const("DEC:5", 8, vpiDecConst, "8'd5"))),
      "DEC:5/8");
  // `8'(-5)` is signed: -5; so are `32'(8'(-5))` and `4'(-5)`.
  EXPECT_EQ(fold(size_cast(8, minus5())), "INT:-5/8");
  EXPECT_EQ(fold(size_cast(32, size_cast(8, minus5()))), "INT:-5/32");
  EXPECT_EQ(fold(size_cast(4, minus5())), "INT:-5/4");
  // `32'($signed(8'(-5)))`, `32'($signed(8'd251))`: -5.
  EXPECT_EQ(fold(size_cast(32, sys_call("$signed", size_cast(8, minus5())))),
            "INT:-5/32");
  EXPECT_EQ(fold(size_cast(
                32, sys_call("$signed",
                             make_const("DEC:251", 8, vpiDecConst, "8'd251")))),
            "INT:-5/32");
  // An unsigned operand is zero-extended: `32'(8'hFB)`,
  // `32'($unsigned(8'(-5)))`.
  EXPECT_EQ(fold(size_cast(32, make_const("HEX:FB", 8, vpiHexConst, "8'hFB"))),
            "UINT:251/32");
  EXPECT_EQ(fold(size_cast(32, sys_call("$unsigned", size_cast(8, minus5())))),
            "UINT:251/32");
  // An operand Surelog folded already does not say it is signed by its
  // number: a `bit` parameter (UINT:1 of 1 bit), `PartEnd - 4` of an
  // unsigned PartEnd (INT:96), `unsigned'($clog2(64))` (UINT:6).
  EXPECT_EQ(fold(size_cast(32, make_const("UINT:1", 1, vpiUIntConst, "1"))),
            "UINT:1/32");
  EXPECT_EQ(fold(size_cast(7, make_const("INT:96", 64, vpiIntConst, "96"))),
            "UINT:96/7");
  EXPECT_EQ(fold(size_cast(3, make_const("UINT:6", 64, vpiUIntConst, "6"))),
            "UINT:6/3");
  // A negative number is signed: `4'(-5)` folded by Surelog first.
  EXPECT_EQ(fold(size_cast(4, make_const("INT:-5", 64, vpiIntConst, "-5"))),
            "INT:-5/4");
}

// VHDL sll / srl (VHDL-2008 9.2.4) keep the length of the left operand: a
// bit is shifted out, not grown into a new one, and a negative amount
// shifts the other way.  The SystemVerilog fold grew `8'b10000011 << 1`
// into a 9-bit 262, and gave `>>` 64 bits.
TEST(ExprReduceTest, VhdlShiftKeepsOperandLength) {
  Serializer s;
  module_inst* vhdl = s.MakeModule_inst();
  vhdl->VpiName("work@e");
  vhdl->VpiLanguage(vpiVhdlLanguage);
  module_inst* sv = s.MakeModule_inst();
  sv->VpiName("work@m");
  auto make_const = [&](std::string_view value, int size, int type,
                        std::string_view decompile) {
    constant* c = s.MakeConstant();
    c->VpiValue(value);
    c->VpiSize(size);
    c->VpiConstType(type);
    c->VpiDecompile(decompile);
    return c;
  };
  auto shift = [&](module_inst* unit, int type, std::string_view bits,
                   std::string_view amount) {
    operation* op = s.MakeOperation();
    op->VpiParent(unit);
    op->VpiOpType(type);
    op->Operands(s.MakeAnyVec());
    op->Operands()->push_back(make_const(
        "BIN:" + std::string(bits), (int)bits.size(), vpiBinaryConst,
        "\"" + std::string(bits) + "\""));
    op->Operands()->push_back(
        make_const("INT:" + std::string(amount), 64, vpiIntConst, amount));
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(op, invalidValue, nullptr, nullptr, true);
    const constant* k = any_cast<const constant*>(r);
    return k ? std::string(k->VpiValue()) + "/" +
                   std::to_string(k->VpiSize())
             : std::string("<none>");
  };
  EXPECT_EQ(shift(vhdl, vpiLShiftOp, "10000011", "1"), "BIN:00000110/8");
  EXPECT_EQ(shift(vhdl, vpiRShiftOp, "10000011", "1"), "BIN:01000001/8");
  EXPECT_EQ(shift(vhdl, vpiLShiftOp, "10000011", "-1"), "BIN:01000001/8");
  EXPECT_EQ(shift(vhdl, vpiRShiftOp, "10000011", "-2"), "BIN:00001100/8");
  EXPECT_EQ(shift(vhdl, vpiLShiftOp, "10000011", "8"), "BIN:00000000/8");
  // SystemVerilog keeps its folds.
  EXPECT_EQ(shift(sv, vpiLShiftOp, "10000011", "1"), "UINT:262/9");
  EXPECT_EQ(shift(sv, vpiRShiftOp, "10000011", "1"), "UINT:65/64");
}

// A constant function's local array assigned whole, then read by index
// (VHDL `variable v : A; begin v := (1, 2, 3, 4); return v(k);`): the
// element is the one at the index's position in the variable's declared
// range, not the pattern operand at the raw index (Surelog #4874).
TEST(ExprReduceTest, FunctionLocalArrayReadByDeclaredBounds) {
  Serializer s;
  auto make_const = [&](int64_t v) {
    constant* c = s.MakeConstant();
    c->VpiValue("UINT:" + std::to_string(v));
    c->VpiDecompile(std::to_string(v));
    c->VpiSize(64);
    c->VpiConstType(vpiUIntConst);
    return c;
  };
  // g(k) over an array of range `left .. right`.
  auto fold = [&](int64_t left, int64_t right, int64_t k) -> int64_t {
    function* fn = s.MakeFunction();
    fn->VpiName("g");
    VectorOfio_decl* ios = s.MakeIo_declVec();
    io_decl* io = s.MakeIo_decl();
    io->VpiName("k");
    io->VpiDirection(vpiInput);
    int_typespec* kts = s.MakeInt_typespec();
    ref_typespec* krt = s.MakeRef_typespec();
    krt->Actual_typespec(kts);
    krt->VpiParent(io);
    io->Typespec(krt);
    io->VpiParent(fn);
    ios->push_back(io);
    fn->Io_decls(ios);
    int_var* ret = s.MakeInt_var();
    ret->VpiName("g");
    ref_typespec* rrt = s.MakeRef_typespec();
    rrt->Actual_typespec(s.MakeInt_typespec());
    rrt->VpiParent(ret);
    ret->Typespec(rrt);
    fn->Return(ret);
    // type A is array (left to/downto right) of integer; variable v : A;
    array_typespec* at = s.MakeArray_typespec();
    VectorOfrange* rs = s.MakeRangeVec();
    range* r = s.MakeRange();
    r->Left_expr(make_const(left));
    r->Right_expr(make_const(right));
    r->VpiParent(at);
    rs->push_back(r);
    at->Ranges(rs);
    ref_typespec* ert = s.MakeRef_typespec();
    ert->Actual_typespec(s.MakeInt_typespec());
    ert->VpiParent(at);
    at->Elem_typespec(ert);
    array_var* v = s.MakeArray_var();
    v->VpiName("v");
    ref_typespec* vrt = s.MakeRef_typespec();
    vrt->Actual_typespec(at);
    vrt->VpiParent(v);
    v->Typespec(vrt);
    v->VpiParent(fn);
    VectorOfvariables* vars = s.MakeVariablesVec();
    vars->push_back(v);
    fn->Variables(vars);
    begin* body = s.MakeBegin();
    body->VpiParent(fn);
    VectorOfany* stmts = s.MakeAnyVec();
    // v := (1, 2, 3, 4);
    operation* pat = s.MakeOperation();
    pat->VpiOpType(vpiAssignmentPatternOp);
    VectorOfany* ops = s.MakeAnyVec();
    for (int64_t e = 1; e <= 4; e++) {
      constant* c = make_const(e);
      c->VpiParent(pat);
      ops->push_back(c);
    }
    pat->Operands(ops);
    assignment* asg = s.MakeAssignment();
    asg->VpiOpType(vpiAssignmentOp);
    asg->VpiBlocking(true);
    ref_obj* lhs = s.MakeRef_obj();
    lhs->VpiName("v");
    lhs->Actual_group(v);
    lhs->VpiParent(asg);
    asg->Lhs(lhs);
    asg->Rhs(pat);
    pat->VpiParent(asg);
    asg->VpiParent(body);
    stmts->push_back(asg);
    // return v(k);
    return_stmt* rt = s.MakeReturn_stmt();
    bit_select* sel = s.MakeBit_select();
    sel->VpiName("v");
    sel->Actual_group(v);
    ref_obj* idx = s.MakeRef_obj();
    idx->VpiName("k");
    idx->Actual_group(io);
    idx->VpiParent(sel);
    sel->VpiIndex(idx);
    sel->VpiParent(rt);
    rt->VpiCondition(sel);
    rt->VpiParent(body);
    stmts->push_back(rt);
    body->Stmts(stmts);
    fn->Stmt(body);
    module_inst* top = s.MakeModule_inst();
    top->VpiName("top");
    std::vector<any*> args = {make_const(k)};
    ExprEval eval;
    bool invalidValue = false;
    expr* res = eval.evalFunc(fn, &args, invalidValue, top, nullptr,
                              /*muteError=*/true);
    if (invalidValue || res == nullptr) return -1;
    return eval.get_value(invalidValue, res);
  };
  // (1 to 4): v(1) = 1, v(3) = 3, v(4) = 4.
  EXPECT_EQ(fold(1, 4, 1), 1);
  EXPECT_EQ(fold(1, 4, 3), 3);
  EXPECT_EQ(fold(1, 4, 4), 4);
  // (4 downto 1): v(4) = 1, v(1) = 4.
  EXPECT_EQ(fold(4, 1, 4), 1);
  EXPECT_EQ(fold(4, 1, 1), 4);
  // (0 to 3), as before: v(0) = 1, v(2) = 3.
  EXPECT_EQ(fold(0, 3, 0), 1);
  EXPECT_EQ(fold(0, 3, 2), 3);
}

// `-'1`: the fill '1 is all ones at the width of its context, so its
// negation is 1 at any width (Surelog #4950: `y = -'1` was 8'hff for an
// 8-bit y).
TEST(ExprReduceTest, NegatedFillOneIsOne) {
  Serializer s;
  constant* fill = s.MakeConstant();
  fill->VpiValue("BIN:1");
  fill->VpiSize(-1);
  fill->VpiConstType(vpiBinaryConst);
  fill->VpiDecompile("'1");
  operation* op = s.MakeOperation();
  op->VpiOpType(vpiMinusOp);
  op->Operands(s.MakeAnyVec());
  op->Operands()->push_back(fill);
  fill->VpiParent(op);
  ExprEval eval;
  bool invalidValue = false;
  expr* res = eval.reduceExpr(op, invalidValue, nullptr, nullptr, true);
  ASSERT_FALSE(invalidValue);
  const constant* c = any_cast<const constant*>(res);
  ASSERT_NE(c, nullptr);
  EXPECT_EQ(c->VpiValue(), "INT:1");
}

// A sized literal with the `s` marker is the two's complement of its bits at
// its own width (IEEE 1800-2017 5.7.1): `12'shFFE` is -2 and `1'sb1` is -1.
// An expression whose operands are all signed is signed (11.8.1), so
// `12'shFFE < 0` is 1, `12'sd7 + 1'sb1` is 6 and `-3 + 1'sb1` is -4.  They
// folded to 0, 8 and -2 (Surelog #4977).
TEST(ExprReduceTest, SignedSizedLiteralFoldsAsTwosComplement) {
  Serializer s;
  auto lit = [&](std::string_view value, int size, int type,
                 std::string_view decompile) {
    constant* c = s.MakeConstant();
    c->VpiValue(value);
    c->VpiSize(size);
    c->VpiConstType(type);
    c->VpiDecompile(decompile);
    return c;
  };
  auto fold = [&](int type, any* a, any* b) -> int64_t {
    operation* op = s.MakeOperation();
    op->VpiOpType(type);
    op->Operands(s.MakeAnyVec());
    op->Operands()->push_back(a);
    op->Operands()->push_back(b);
    ExprEval eval;
    bool invalidValue = false;
    expr* r = eval.reduceExpr(op, invalidValue, nullptr, nullptr, true);
    EXPECT_FALSE(invalidValue);
    const constant* k = any_cast<const constant*>(r);
    if (k == nullptr) return INT64_MIN;
    bool invalid = false;
    const int64_t v = eval.get_value(invalid, k);
    EXPECT_FALSE(invalid);
    return v;
  };
  // Surelog's forms: `0` and `3` are 64-bit UINTs, `-3` folds to INT.
  auto zero = [&] { return lit("UINT:0", 64, vpiUIntConst, "0"); };
  auto fffe = [&] { return lit("HEX:FFE", 12, vpiHexConst, "12'shFFE"); };
  auto m1 = [&] { return lit("BIN:1", 1, vpiBinaryConst, "1'sb1"); };
  EXPECT_EQ(fold(vpiLtOp, fffe(), zero()), 1);
  EXPECT_EQ(fold(vpiGeOp, fffe(), zero()), 0);
  EXPECT_EQ(fold(vpiEqOp, fffe(), lit("INT:-2", 64, vpiIntConst, "-2")), 1);
  EXPECT_EQ(fold(vpiAddOp, lit("DEC:7", 12, vpiDecConst, "12'sd7"), m1()), 6);
  EXPECT_EQ(fold(vpiAddOp, lit("INT:-3", 64, vpiIntConst, "-3"), m1()), -4);
  EXPECT_EQ(fold(vpiSubOp, fffe(), m1()), -1);
  EXPECT_EQ(fold(vpiMultOp, fffe(), lit("DEC:3", 12, vpiDecConst, "12'sd3")),
            -6);
  // A parameter's value: INT:7 that keeps its literal's decompile.
  EXPECT_EQ(fold(vpiAddOp, lit("INT:7", 12, vpiIntConst, "12'sd7"), m1()), 6);
  // One unsigned operand makes the expression unsigned: no sign extension.
  EXPECT_EQ(fold(vpiLtOp, fffe(), lit("BIN:0", 12, vpiBinaryConst, "12'b0")),
            0);
  EXPECT_EQ(fold(vpiAddOp, lit("DEC:7", 12, vpiDecConst, "12'd7"), m1()), 8);
  EXPECT_EQ(fold(vpiAddOp, lit("HEX:FFE", 12, vpiHexConst, "12'hFFE"),
                 lit("BIN:1", 1, vpiBinaryConst, "1'b1")),
            4095);
}
