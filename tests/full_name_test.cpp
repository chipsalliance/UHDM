// -*- mode: c++; c-basic-offset: 2; indent-tabs-mode: nil; -*-
#include <string>

#include "gtest/gtest.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

namespace {

// A terminal expression of a primitive instance below module "work@top".
ref_obj* terminalOf(Serializer* s, primitive* prim) {
  module_inst* m = s->MakeModule_inst();
  m->VpiName("work@top");
  m->VpiDefName("work@top");
  prim->VpiParent(m);
  prim_term* term = s->MakePrim_term();
  term->VpiParent(prim);
  ref_obj* ref = s->MakeRef_obj();
  ref->VpiName("o");
  ref->VpiParent(prim);
  term->Expr(ref);
  return ref;
}

// The instance name of a gate, switch or UDP is optional (IEEE 1800-2017
// 28.3, 29.8): an unnamed one has no vpiName, and what it holds is named
// below its own full name, not below its definition's.
TEST(FullNameTest, BelowUnnamedPrimitive) {
  Serializer s;
  gate* g = s.MakeGate();
  g->VpiDefName("work@or");
  g->VpiFullName("work@top.$or$13_6");
  EXPECT_EQ(terminalOf(&s, g)->VpiFullName(), "work@top.$or$13_6.o");

  switch_tran* sw = s.MakeSwitch_tran();
  sw->VpiDefName("work@tran");
  sw->VpiFullName("work@top.$tran$4_2");
  EXPECT_EQ(terminalOf(&s, sw)->VpiFullName(), "work@top.$tran$4_2.o");

  udp* u = s.MakeUdp();
  u->VpiDefName("work@mux");
  u->VpiFullName("work@top.$mux$7_3");
  EXPECT_EQ(terminalOf(&s, u)->VpiFullName(), "work@top.$mux$7_3.o");
}

TEST(FullNameTest, BelowNamedPrimitive) {
  Serializer s;
  gate* g = s.MakeGate();
  g->VpiName("g1");
  g->VpiDefName("work@or");
  EXPECT_EQ(terminalOf(&s, g)->VpiFullName(), "work@top.g1.o");
}

// Without a full name of its own, the unnamed primitive still stands for
// its definition, as before.
TEST(FullNameTest, BelowUnnamedPrimitiveWithoutFullName) {
  Serializer s;
  gate* g = s.MakeGate();
  g->VpiDefName("work@or");
  EXPECT_EQ(terminalOf(&s, g)->VpiFullName(), "work@top.work@or.o");
}

}  // namespace
