// -*- mode: c++; c-basic-offset: 2; indent-tabs-mode: nil; -*-

// The DriversLoads pass: vpiDriver / vpiLoad of nets and variables
// (chipsalliance/UHDM#1101).

#include <algorithm>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "uhdm/DriversLoads.h"
#include "uhdm/uhdm.h"
#include "uhdm/vpi_user.h"

using namespace UHDM;

namespace {

ref_obj* ref(Serializer& s, any* actual, any* parent) {
  ref_obj* r = s.MakeRef_obj();
  r->VpiName(actual->VpiName());
  r->Actual_group(actual);
  r->VpiParent(parent);
  return r;
}

logic_net* net(Serializer& s, module_inst* m, std::string_view name) {
  logic_net* n = s.MakeLogic_net();
  n->VpiName(name);
  n->VpiFullName(std::string("work@top.").append(name));
  n->VpiParent(m);
  if (m->Nets() == nullptr) m->Nets(s.MakeNetVec());
  m->Nets()->push_back(n);
  return n;
}

// module child(input ci, output co); endmodule
// module top(input i, output o);
//   wire a, b, c; logic q;
//   assign b = a;                      // cont_assign
//   child u(.ci(a), .co(c));           // port high conns
//   and g(o, a, c);                    // primitive terminals
//   always @(posedge i) if (c) q <= b[a];
//   initial $display(b);
// endmodule
struct Design {
  design* d = nullptr;
  module_inst* top = nullptr;
  logic_net *i = nullptr, *o = nullptr, *a = nullptr, *b = nullptr,
            *c = nullptr, *ci = nullptr;
  logic_var* q = nullptr;
  port *pi = nullptr, *po = nullptr, *pci = nullptr, *pco = nullptr;
  cont_assign* ca = nullptr;
  prim_term *t0 = nullptr, *t1 = nullptr, *t2 = nullptr;
  event_control* ec = nullptr;
  if_stmt* ifs = nullptr;
  assignment* asg = nullptr;
  sys_task_call* display = nullptr;
};

Design build(Serializer& s) {
  Design x;
  x.d = s.MakeDesign();
  x.d->VpiName("work@top");
  x.top = s.MakeModule_inst();
  x.top->VpiName("top");
  x.top->VpiDefName("work@top");
  x.top->VpiFullName("work@top");
  x.top->VpiParent(x.d);
  x.top->VpiTopModule(true);
  x.d->TopModules(s.MakeModule_instVec());
  x.d->TopModules()->push_back(x.top);

  x.i = net(s, x.top, "i");
  x.o = net(s, x.top, "o");
  x.a = net(s, x.top, "a");
  x.b = net(s, x.top, "b");
  x.c = net(s, x.top, "c");
  x.q = s.MakeLogic_var();
  x.q->VpiName("q");
  x.q->VpiParent(x.top);
  x.top->Variables(s.MakeVariablesVec());
  x.top->Variables()->push_back(x.q);

  // Ports of top.
  x.top->Ports(s.MakePortVec());
  x.pi = s.MakePort();
  x.pi->VpiName("i");
  x.pi->VpiDirection(vpiInput);
  x.pi->VpiParent(x.top);
  x.pi->Low_conn(ref(s, x.i, x.pi));
  x.top->Ports()->push_back(x.pi);
  x.po = s.MakePort();
  x.po->VpiName("o");
  x.po->VpiDirection(vpiOutput);
  x.po->VpiParent(x.top);
  x.po->Low_conn(ref(s, x.o, x.po));
  x.top->Ports()->push_back(x.po);

  // assign b = a;
  x.ca = s.MakeCont_assign();
  x.ca->VpiParent(x.top);
  x.ca->Lhs(ref(s, x.b, x.ca));
  x.ca->Rhs(ref(s, x.a, x.ca));
  x.top->Cont_assigns(s.MakeCont_assignVec());
  x.top->Cont_assigns()->push_back(x.ca);

  // child u(.ci(a), .co(c));
  module_inst* u = s.MakeModule_inst();
  u->VpiName("u");
  u->VpiDefName("work@child");
  u->VpiFullName("work@top.u");
  u->VpiParent(x.top);
  x.top->Modules(s.MakeModule_instVec());
  x.top->Modules()->push_back(u);
  x.ci = net(s, u, "ci");
  logic_net* co = net(s, u, "co");
  u->Ports(s.MakePortVec());
  x.pci = s.MakePort();
  x.pci->VpiName("ci");
  x.pci->VpiDirection(vpiInput);
  x.pci->VpiParent(u);
  x.pci->Low_conn(ref(s, x.ci, x.pci));
  x.pci->High_conn(ref(s, x.a, x.pci));
  u->Ports()->push_back(x.pci);
  x.pco = s.MakePort();
  x.pco->VpiName("co");
  x.pco->VpiDirection(vpiOutput);
  x.pco->VpiParent(u);
  x.pco->Low_conn(ref(s, co, x.pco));
  x.pco->High_conn(ref(s, x.c, x.pco));
  u->Ports()->push_back(x.pco);

  // and g(o, a, c);
  gate* g = s.MakeGate();
  g->VpiName("g");
  g->VpiPrimType(vpiAndPrim);
  g->VpiParent(x.top);
  g->Prim_terms(s.MakePrim_termVec());
  int32_t index = 0;
  for (auto [t, n, dir] :
       {std::tuple{&x.t0, x.o, vpiOutput}, std::tuple{&x.t1, x.a, vpiInput},
        std::tuple{&x.t2, x.c, vpiInput}}) {
    prim_term* pt = s.MakePrim_term();
    pt->VpiDirection(dir);
    pt->VpiTermIndex(index++);
    pt->VpiParent(g);
    pt->Expr(ref(s, n, pt));
    g->Prim_terms()->push_back(pt);
    *t = pt;
  }
  x.top->Primitives(s.MakePrimitiveVec());
  x.top->Primitives()->push_back(g);

  // always @(posedge i) if (c) q <= b[a];
  always* al = s.MakeAlways();
  al->VpiParent(x.top);
  al->VpiAlwaysType(vpiAlways);
  x.ec = s.MakeEvent_control();
  x.ec->VpiParent(al);
  operation* pos = s.MakeOperation();
  pos->VpiOpType(vpiPosedgeOp);
  pos->VpiParent(x.ec);
  pos->Operands(s.MakeAnyVec());
  pos->Operands()->push_back(ref(s, x.i, pos));
  x.ec->VpiCondition(pos);
  x.ifs = s.MakeIf_stmt();
  x.ifs->VpiParent(x.ec);
  x.ifs->VpiCondition(ref(s, x.c, x.ifs));
  x.asg = s.MakeAssignment();
  x.asg->VpiParent(x.ifs);
  x.asg->VpiBlocking(false);
  x.asg->Lhs(ref(s, x.q, x.asg));
  bit_select* bs = s.MakeBit_select();
  bs->VpiName("b");
  bs->Actual_group(x.b);
  bs->VpiParent(x.asg);
  bs->VpiIndex(ref(s, x.a, bs));
  x.asg->Rhs(bs);
  x.ifs->VpiStmt(x.asg);
  x.ec->Stmt(x.ifs);
  al->Stmt(x.ec);
  x.top->Process(s.MakeProcess_stmtVec());
  x.top->Process()->push_back(al);

  // initial $display(b);
  initial* in = s.MakeInitial();
  in->VpiParent(x.top);
  x.display = s.MakeSys_task_call();
  x.display->VpiName("$display");
  x.display->VpiParent(in);
  x.display->Tf_call_args(s.MakeAnyVec());
  x.display->Tf_call_args()->push_back(ref(s, x.b, x.display));
  in->Stmt(x.display);
  x.top->Process()->push_back(in);
  return x;
}

// The objects vpi_iterate(relation, object) returns.
std::vector<const any*> iterate(Serializer& s, int32_t relation,
                                const any* object) {
  std::vector<const any*> out;
  vpiHandle h = s.MakeUhdmHandle(object->UhdmType(), object);
  if (vpiHandle it = vpi_iterate(relation, h)) {
    while (vpiHandle e = vpi_scan(it)) {
      out.push_back(static_cast<const any*>(((uhdm_handle*)e)->object));
      vpi_release_handle(e);
    }
    vpi_release_handle(it);
  }
  vpi_release_handle(h);
  return out;
}

using V = std::vector<const any*>;

void run(Serializer& s, design* d) {
  vpiHandle dh = s.MakeUhdmHandle(uhdmdesign, d);
  DriversLoads pass(&s);
  pass.listenDesigns({dh});
  pass.fill();
  vpi_release_handle(dh);
}

}  // namespace

TEST(DriversLoads, NothingWithoutThePass) {
  Serializer s;
  Design x = build(s);
  EXPECT_TRUE(iterate(s, vpiDriver, x.b).empty());
  EXPECT_TRUE(iterate(s, vpiLoad, x.a).empty());
  EXPECT_EQ(x.b->Drivers(), nullptr);
  EXPECT_EQ(x.q->Variable_drivers(), nullptr);
}

TEST(DriversLoads, ContinuousAssign) {
  // The issue's example: assign b = a;
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  EXPECT_EQ(iterate(s, vpiDriver, x.b), V({x.ca}));
  V aLoads = iterate(s, vpiLoad, x.a);
  EXPECT_NE(std::find(aLoads.begin(), aLoads.end(), x.ca), aLoads.end());
  // b is read by the assignment of the always block and by $display.
  EXPECT_THAT(iterate(s, vpiLoad, x.b),
              ::testing::UnorderedElementsAre(x.asg, x.display));
}

TEST(DriversLoads, Ports) {
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  // An input port drives its low conn; the outside reads its high conn.
  EXPECT_EQ(iterate(s, vpiDriver, x.i), V({x.pi}));
  EXPECT_EQ(iterate(s, vpiDriver, x.ci), V({x.pci}));
  V aLoads = iterate(s, vpiLoad, x.a);
  EXPECT_NE(std::find(aLoads.begin(), aLoads.end(), x.pci), aLoads.end());
  // An output port drives its high conn and reads its low conn.
  EXPECT_EQ(iterate(s, vpiDriver, x.c), V({x.pco}));
  V oLoads = iterate(s, vpiLoad, x.o);
  EXPECT_EQ(oLoads, V({x.po}));
}

TEST(DriversLoads, PrimitiveTerminals) {
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  EXPECT_EQ(iterate(s, vpiDriver, x.o), V({x.t0}));
  V aLoads = iterate(s, vpiLoad, x.a);
  EXPECT_NE(std::find(aLoads.begin(), aLoads.end(), x.t1), aLoads.end());
  V cLoads = iterate(s, vpiLoad, x.c);
  EXPECT_NE(std::find(cLoads.begin(), cLoads.end(), x.t2), cLoads.end());
}

TEST(DriversLoads, ProceduralCode) {
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  // q is a variable: its driver is the nonblocking assignment.
  EXPECT_EQ(iterate(s, vpiDriver, x.q), V({x.asg}));
  EXPECT_TRUE(iterate(s, vpiLoad, x.q).empty());
  // The clock is read by the event control, c by the if.
  EXPECT_EQ(iterate(s, vpiLoad, x.i), V({x.ec}));
  V cLoads = iterate(s, vpiLoad, x.c);
  EXPECT_NE(std::find(cLoads.begin(), cLoads.end(), x.ifs), cLoads.end());
  // The index of b[a] is a load of the assignment.
  V aLoads = iterate(s, vpiLoad, x.a);
  EXPECT_NE(std::find(aLoads.begin(), aLoads.end(), x.asg), aLoads.end());
  // a: the cont_assign, the child's input port, the gate, the assignment.
  // The order is the walk's.
  EXPECT_THAT(aLoads,
              ::testing::UnorderedElementsAre(x.ca, x.pci, x.t1, x.asg));
  // a has no driver in this design.
  EXPECT_TRUE(iterate(s, vpiDriver, x.a).empty());
}

TEST(DriversLoads, RunTwiceAndLocalRelationsUntouched) {
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  run(s, x.d);
  EXPECT_EQ(iterate(s, vpiDriver, x.b), V({x.ca}));
  EXPECT_EQ(iterate(s, vpiLoad, x.a).size(), 4u);
  EXPECT_EQ(x.b->Local_drivers(), nullptr);
  EXPECT_EQ(x.a->Local_loads(), nullptr);
}

TEST(DriversLoads, SaveRestore) {
  Serializer s;
  Design x = build(s);
  run(s, x.d);
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / "drivers_loads_test.uhdm";
  s.Save(file);
  Serializer r;
  const std::vector<vpiHandle> designs = r.Restore(file);
  std::filesystem::remove(file);
  ASSERT_EQ(designs.size(), 1u);
  vpiHandle tops = vpi_iterate(uhdmtopModules, designs[0]);
  ASSERT_NE(tops, nullptr);
  vpiHandle top = vpi_scan(tops);
  ASSERT_NE(top, nullptr);
  int checked = 0;
  vpiHandle nets_it = vpi_iterate(vpiNet, top);
  while (vpiHandle n = vpi_scan(nets_it)) {
    const std::string name = vpi_get_str(vpiName, n);
    if (name == "b") {
      vpiHandle d_it = vpi_iterate(vpiDriver, n);
      ASSERT_NE(d_it, nullptr);
      vpiHandle drv = vpi_scan(d_it);
      ASSERT_NE(drv, nullptr);
      EXPECT_EQ(vpi_get(vpiType, drv), vpiContAssign);
      EXPECT_EQ(vpi_scan(d_it), nullptr);
      ++checked;
    } else if (name == "a") {
      vpiHandle l_it = vpi_iterate(vpiLoad, n);
      ASSERT_NE(l_it, nullptr);
      std::vector<int32_t> types;
      while (vpiHandle l = vpi_scan(l_it)) types.push_back(vpi_get(vpiType, l));
      EXPECT_THAT(types,
                  ::testing::UnorderedElementsAre(vpiContAssign, vpiPort,
                                                  vpiPrimTerm, vpiAssignment));
      ++checked;
    }
  }
  EXPECT_EQ(checked, 2);
}
