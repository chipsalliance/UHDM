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

// The VHDL extensions of the model (docs/vhdl.md): a VHDL design built in
// memory with every VHDL class, property and relation, then checked through
// the VPI interface, the visitor, the listener, a deep clone and a
// save / restore round trip.

#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "test_util.h"
#include "uhdm/ElaboratorListener.h"
#include "uhdm/ExprEval.h"
#include "uhdm/UhdmLint.h"
#include "uhdm/UhdmListener.h"
#include "uhdm/uhdm.h"
#include "uhdm/vpi_visitor.h"

using namespace UHDM;

namespace {

ref_obj* Ref(Serializer* s, std::string_view name) {
  ref_obj* r = s->MakeRef_obj();
  r->VpiName(name);
  return r;
}

constant* Int(Serializer* s, int32_t v) {
  constant* c = s->MakeConstant();
  c->VpiConstType(vpiIntConst);
  c->VpiValue("INT:" + std::to_string(v));
  c->VpiDecompile(std::to_string(v));
  c->VpiSize(32);
  return c;
}

operation* Op(Serializer* s, int32_t type, std::vector<any*> operands) {
  operation* op = s->MakeOperation();
  op->VpiOpType(type);
  VectorOfany* v = s->MakeAnyVec();
  for (any* o : operands) {
    v->push_back(o);
    o->VpiParent(op);
  }
  op->Operands(v);
  return op;
}

template <typename V, typename T>
V* Push(V* v, T* x) {
  v->push_back(x);
  return v;
}

ref_typespec* RefTs(Serializer* s, typespec* ts) {
  ref_typespec* rt = s->MakeRef_typespec();
  rt->Actual_typespec(ts);
  return rt;
}

// The design: one VHDL design entity, as the VHDL source would elaborate.
//
//   library ieee; use ieee.std_logic_1164.all;
//   entity counter is
//     generic (WIDTH : natural := 8);
//     port (clk : in std_logic; q : buffer std_logic_vector;
//           bus_p : view bus_view);
//   end entity;
//   architecture rtl of counter is
//     type distance is range 0 to 1000000 units um; mm = 1000 um; end units;
//     view bus_view of bus_rec is req : out; ack : in; end view;
//     component sub is generic (N : natural); port (a : in std_logic);
//     end component;
//     shared variable sv : integer;
//     constant DEF : integer;              -- deferred
//     signal r : std_logic register;
//     function f(constant x : integer) return integer;   -- pure
//   begin
//     postponed process (clk) is begin
//       if clk'event then
//         q <= transport q after 1 ns;
//         r <= reject 2 ns inertial '1', '0' after 10 ns;
//         for i in q'range loop
//           exit outer when i ?= 3;
//           next when i mod 2 rol 1;
//         end loop;
//         wait on clk until abs i for 10 ns;
//         a := (7 downto 4 => '1', others => '0');
//       end if;
//     end process;
//     u1 : component sub generic map (N => 3) port map (a => clk);
//   end architecture;
struct VhdlDesign {
  vpiHandle design_h = nullptr;
  design* d = nullptr;
  module_inst* top = nullptr;
  always* proc = nullptr;
  assignment* transport_assign = nullptr;
  assignment* inertial_assign = nullptr;
  for_stmt* loop = nullptr;
  break_stmt* exit_stmt = nullptr;
  continue_stmt* next_stmt = nullptr;
  wait_stmt* wait = nullptr;
  attribute_name* event_attr = nullptr;
  attribute_name* range_attr = nullptr;
  tagged_pattern* range_choice = nullptr;
  operation* match_eq = nullptr;
  operation* mod_rol = nullptr;
  operation* abs_op = nullptr;
  port* bus_port = nullptr;
  mode_view* view = nullptr;
  physical_typespec* distance = nullptr;
  string_typespec* str5 = nullptr;
  real_typespec* real_ts = nullptr;
  real_typespec* rs = nullptr;
  range* distance_range = nullptr;
  access_typespec* int_ptr = nullptr;
  file_typespec* int_file = nullptr;
  comp_decl* sub_comp = nullptr;
  module_inst* u1 = nullptr;
};

VhdlDesign BuildVhdlDesign(Serializer* s) {
  VhdlDesign r;
  r.d = s->MakeDesign();
  r.d->VpiName("vhdl_design");

  module_inst* m = r.top = s->MakeModule_inst();
  m->VpiParent(r.d);
  m->VpiName("counter");
  m->VpiFullName("counter");
  m->VpiDefName("counter");
  m->VpiTopModule(true);
  m->VpiLanguage(vpiVhdlLanguage);
  m->VhpiLibLogicalNameP("work");
  m->VpiArchitectureName("rtl");
  m->VpiFile("counter.vhd");
  m->VpiLineNo(3);

  // use ieee.std_logic_1164.all;
  import_typespec* use = s->MakeImport_typespec();
  use->VpiName("ieee.std_logic_1164");
  constant* all = s->MakeConstant();
  all->VpiDecompile("all");
  all->VpiConstType(vpiStringConst);
  all->VpiValue("STRING:all");
  use->Item(all);
  use->VpiParent(m);
  m->Instance_items(Push(s->MakeAnyVec(), use));

  // Types: std_ulogic and the resolved std_logic, an unconstrained
  // std_logic_vector, a record, a physical type.
  enum_typespec* std_ulogic = s->MakeEnum_typespec();
  std_ulogic->VpiName("std_ulogic");
  VectorOfenum_const* lits = s->MakeEnum_constVec();
  const char* values[] = {"'U'", "'X'", "'0'", "'1'", "'Z'",
                          "'W'", "'L'", "'H'", "'-'"};
  for (int32_t i = 0; i < 9; ++i) {
    enum_const* c = s->MakeEnum_const();
    c->VpiName(values[i]);
    c->VpiValue("UINT:" + std::to_string(i));
    c->VpiParent(std_ulogic);
    lits->push_back(c);
  }
  std_ulogic->Enum_consts(lits);
  function* resolved = s->MakeFunction();
  resolved->VpiName("resolved");
  resolved->VhpiIsPureP(true);
  enum_typespec* std_logic = s->MakeEnum_typespec();
  std_logic->VpiName("std_logic");
  std_logic->Typedef_alias(RefTs(s, std_ulogic));
  std_logic->Resolution_func(resolved);

  array_typespec* slv = s->MakeArray_typespec();
  slv->VpiName("std_logic_vector");
  slv->VhpiIsUnconstrainedP(true);
  slv->Elem_typespec(RefTs(s, std_logic));
  int_typespec* natural = s->MakeInt_typespec();
  natural->VpiName("natural");
  slv->Index_typespecs(Push(s->MakeRef_typespecVec(), RefTs(s, natural)));

  struct_typespec* bus_rec = s->MakeStruct_typespec();
  bus_rec->VpiName("bus_rec");
  bus_rec->VpiPacked(false);

  // type int_ptr is access natural;  type int_file is file of natural;
  r.int_ptr = s->MakeAccess_typespec();
  r.int_ptr->VpiName("int_ptr");
  r.int_ptr->Elem_typespec(RefTs(s, natural));
  r.int_file = s->MakeFile_typespec();
  r.int_file->VpiName("int_file");
  r.int_file->Elem_typespec(RefTs(s, natural));

  r.distance = s->MakePhysical_typespec();
  r.distance->VpiName("distance");
  range* drange = s->MakeRange();
  drange->Left_expr(Int(s, 0));
  drange->Right_expr(Int(s, 1000000));
  drange->VhpiIsUpP(true);  // `0 to 1000000`
  r.distance->Ranges(Push(s->MakeRangeVec(), drange));
  r.distance_range = drange;
  VectorOfenum_const* units = s->MakeEnum_constVec();
  for (auto [name, value] : {std::pair{"um", 1}, std::pair{"mm", 1000}}) {
    enum_const* u = s->MakeEnum_const();
    u->VpiName(name);
    u->VpiValue("UINT:" + std::to_string(value));
    u->VpiParent(r.distance);
    units->push_back(u);
  }
  r.distance->Units(units);

  // subtype str5 is string(1 to 5);  a constrained string has its range.
  r.str5 = s->MakeString_typespec();
  r.str5->VpiName("str5");
  range* srange = s->MakeRange();
  srange->Left_expr(Int(s, 1));
  srange->Right_expr(Int(s, 5));
  srange->VhpiIsUpP(true);
  r.str5->Ranges(Push(s->MakeRangeVec(), srange));

  // subtype rs is real range 20.0 downto 0.0;  a REAL subtype has its
  // range, and names its base type as its typedef_alias.
  r.real_ts = s->MakeReal_typespec();
  r.real_ts->VpiName("real");
  r.rs = s->MakeReal_typespec();
  r.rs->VpiName("rs");
  auto realConst = [s](std::string_view v) {
    constant* c = s->MakeConstant();
    c->VpiConstType(vpiRealConst);
    c->VpiValue("REAL:" + std::string(v));
    c->VpiDecompile(v);
    return c;
  };
  range* rrange = s->MakeRange();
  rrange->Left_expr(realConst("20.0"));
  rrange->Right_expr(realConst("0.0"));
  rrange->VhpiIsUpP(false);
  r.rs->Ranges(Push(s->MakeRangeVec(), rrange));
  r.rs->Typedef_alias(RefTs(s, r.real_ts));

  VectorOftypespec* typespecs = s->MakeTypespecVec();
  for (typespec* ts :
       std::vector<typespec*>{std_ulogic, std_logic, slv, natural, bus_rec,
                              r.distance, r.int_ptr, r.int_file, r.str5,
                              r.real_ts, r.rs}) {
    ts->VpiParent(m);
    typespecs->push_back(ts);
  }
  m->Typespecs(typespecs);

  // view bus_view of bus_rec is req : out; ack : in; end view;
  r.view = s->MakeMode_view();
  r.view->VpiName("bus_view");
  r.view->VpiParent(m);
  r.view->Typespec(RefTs(s, bus_rec));
  VectorOfio_decl* elems = s->MakeIo_declVec();
  for (auto [name, dir] : {std::pair{"req", vpiOutput}, std::pair{"ack", vpiInput}}) {
    io_decl* io = s->MakeIo_decl();
    io->VpiName(name);
    io->VpiDirection(dir);
    io->VpiParent(r.view);
    elems->push_back(io);
  }
  r.view->Io_decls(elems);
  m->Mode_views(Push(s->MakeMode_viewVec(), r.view));

  // Ports.
  VectorOfport* ports = s->MakePortVec();
  port* clk = s->MakePort();
  clk->VpiName("clk");
  clk->VpiDirection(vpiInput);
  clk->VhpiModeP(vhpiInMode);
  port* q = s->MakePort();
  q->VpiName("q");
  q->VpiDirection(vpiOutput);
  q->VhpiModeP(vhpiBufferMode);
  r.bus_port = s->MakePort();
  r.bus_port->VpiName("bus_p");
  r.bus_port->Mode_view(r.view);
  for (port* p : {clk, q, r.bus_port}) {
    p->VpiParent(m);
    ports->push_back(p);
  }
  m->Ports(ports);

  // generic (WIDTH : natural := 8);  constant DEF : integer;  (deferred)
  VectorOfany* params = s->MakeAnyVec();
  parameter* width = s->MakeParameter();
  width->VpiName("WIDTH");
  width->VpiValue("UINT:8");
  parameter* def = s->MakeParameter();
  def->VpiName("DEF");
  def->VpiLocalParam(true);
  def->VhpiIsDeferredP(true);
  for (parameter* p : {width, def}) {
    p->VpiParent(m);
    params->push_back(p);
  }
  m->Parameters(params);

  // shared variable sv : integer;  signal r : std_logic register;
  int_var* sv = s->MakeInt_var();
  sv->VpiName("sv");
  sv->VhpiIsSharedP(true);
  sv->VpiParent(m);
  m->Variables(Push(s->MakeVariablesVec(), sv));
  logic_net* rsig = s->MakeLogic_net();
  rsig->VpiName("r");
  rsig->VhpiSigKindP(vhpiRegister);
  rsig->VpiParent(m);
  m->Nets(Push(s->MakeNetVec(), rsig));

  // function f(constant x : integer) return integer;
  function* f = s->MakeFunction();
  f->VpiName("f");
  f->VhpiIsPureP(true);
  io_decl* fx = s->MakeIo_decl();
  fx->VpiName("x");
  fx->VpiDirection(vpiInput);
  fx->VpiObjectClass(vpiConstantClass);
  fx->VpiParent(f);
  f->Io_decls(Push(s->MakeIo_declVec(), fx));
  function* generic_f = s->MakeFunction();
  generic_f->VpiName("to_string");
  f->Generic_subprograms(Push(s->MakeTask_funcVec(), generic_f));
  f->VpiParent(m);
  m->Task_funcs(Push(s->MakeTask_funcVec(), f));

  // component sub is generic (N : natural); port (a : in std_logic);
  r.sub_comp = s->MakeComp_decl();
  r.sub_comp->VpiName("sub");
  r.sub_comp->VpiParent(m);
  port* a = s->MakePort();
  a->VpiName("a");
  a->VpiDirection(vpiInput);
  a->VpiParent(r.sub_comp);
  r.sub_comp->Ports(Push(s->MakePortVec(), a));
  parameter* n = s->MakeParameter();
  n->VpiName("N");
  n->VpiParent(r.sub_comp);
  r.sub_comp->Parameters(Push(s->MakeAnyVec(), n));
  m->Comp_decls(Push(s->MakeComp_declVec(), r.sub_comp));

  // u1 : component sub generic map (N => 3) port map (a => clk);
  r.u1 = s->MakeModule_inst();
  r.u1->VpiName("u1");
  r.u1->VpiDefName("sub");
  r.u1->VpiFullName("counter.u1");
  r.u1->VpiLanguage(vpiVhdlLanguage);
  r.u1->VhpiCompInstKindP(vhpiComp);
  r.u1->VhpiCompNameP("sub");
  r.u1->VpiArchitectureName("behav");
  r.u1->VpiParent(m);
  m->Modules(Push(s->MakeModule_instVec(), r.u1));

  // postponed process (clk) is begin ... end process;
  r.proc = s->MakeAlways();
  r.proc->VpiAlwaysType(vpiAlways);
  r.proc->VhpiIsPostponedP(true);
  r.proc->VpiParent(m);
  event_control* sens = s->MakeEvent_control();
  sens->VpiCondition(Ref(s, "clk"));
  sens->VpiParent(r.proc);
  named_begin* body = s->MakeNamed_begin();
  body->VpiName("p_count");
  body->VpiParent(sens);
  sens->Stmt(body);
  r.proc->Stmt(sens);
  m->Process(Push(s->MakeProcess_stmtVec(), r.proc));

  // if clk'event then
  if_stmt* if_event = s->MakeIf_stmt();
  r.event_attr = s->MakeAttribute_name();
  r.event_attr->VpiName("event");
  r.event_attr->VhpiPredefAttrP(vhpiEventPA);
  r.event_attr->Prefix(Ref(s, "clk"));
  if_event->VpiCondition(r.event_attr);
  begin* then = s->MakeBegin();
  if_event->VpiStmt(then);
  VectorOfany* body_stmts = s->MakeAnyVec();
  body_stmts->push_back(if_event);
  body->Stmts(body_stmts);
  VectorOfany* stmts = s->MakeAnyVec();
  then->Stmts(stmts);

  // q <= transport q after 1 ns;
  r.transport_assign = s->MakeAssignment();
  r.transport_assign->VpiBlocking(false);
  r.transport_assign->VhpiIsTransportP(true);
  r.transport_assign->Lhs(Ref(s, "q"));
  r.transport_assign->Rhs(Ref(s, "q"));
  stmts->push_back(r.transport_assign);

  // r <= reject 2 ns inertial '1', '0' after 10 ns;
  r.inertial_assign = s->MakeAssignment();
  r.inertial_assign->VpiBlocking(false);
  r.inertial_assign->Lhs(Ref(s, "r"));
  r.inertial_assign->Reject_time(Int(s, 2));
  VectorOfwaveform_elem* wave = s->MakeWaveform_elemVec();
  for (auto [value, time] : {std::pair{1, 0}, std::pair{0, 10}}) {
    waveform_elem* w = s->MakeWaveform_elem();
    w->Value(Int(s, value));
    if (time) w->Time(Int(s, time));
    w->VpiParent(r.inertial_assign);
    wave->push_back(w);
  }
  r.inertial_assign->Waveform_elems(wave);
  stmts->push_back(r.inertial_assign);

  // for i in q'range loop
  //   exit outer when i ?= 3;
  //   next when i mod 2 rol 1;
  // end loop;
  r.loop = s->MakeFor_stmt();
  int_var* i = s->MakeInt_var();
  i->VpiName("i");
  r.loop->Loop_var(i);
  r.range_attr = s->MakeAttribute_name();
  r.range_attr->VpiName("range");
  r.range_attr->VhpiPredefAttrP(vhpiRangePA);
  r.range_attr->Prefix(Ref(s, "q"));
  r.loop->Loop_range(r.range_attr);
  begin* loop_body = s->MakeBegin();
  r.loop->VpiStmt(loop_body);
  VectorOfany* loop_stmts = s->MakeAnyVec();
  r.exit_stmt = s->MakeBreak_stmt();
  r.exit_stmt->VhpiLoopLabelNameP("outer");
  r.match_eq = Op(s, vpiMatchEqOp, {Ref(s, "i"), Int(s, 3)});
  r.exit_stmt->Condition(r.match_eq);
  r.next_stmt = s->MakeContinue_stmt();
  r.mod_rol = Op(s, vpiRolOp,
                 {Op(s, vpiVhdlModOp, {Ref(s, "i"), Int(s, 2)}), Int(s, 1)});
  r.next_stmt->Condition(r.mod_rol);
  loop_stmts->push_back(r.exit_stmt);
  loop_stmts->push_back(r.next_stmt);
  loop_body->Stmts(loop_stmts);
  stmts->push_back(r.loop);

  // wait on clk until abs i for 10 ns;
  r.wait = s->MakeWait_stmt();
  r.abs_op = Op(s, vpiAbsOp, {Ref(s, "i")});
  r.wait->VpiCondition(r.abs_op);
  r.wait->Sensitivities(Push(s->MakeExprVec(), Ref(s, "clk")));
  r.wait->Timeout(Int(s, 10));
  stmts->push_back(r.wait);

  // a := (7 downto 4 => '1', others => '0');
  assignment* agg_assign = s->MakeAssignment();
  agg_assign->VpiBlocking(true);
  agg_assign->Lhs(Ref(s, "a"));
  r.range_choice = s->MakeTagged_pattern();
  range* choice = s->MakeRange();
  choice->Left_expr(Int(s, 7));
  choice->Right_expr(Int(s, 4));
  r.range_choice->Choices(Push(s->MakeAnyVec(), choice));
  r.range_choice->Pattern(Int(s, 1));
  tagged_pattern* others = s->MakeTagged_pattern();
  others->VpiName("default");
  others->Pattern(Int(s, 0));
  agg_assign->Rhs(Op(s, vpiAssignmentPatternOp, {r.range_choice, others}));
  stmts->push_back(agg_assign);

  // An external name, <<signal .tb.dut.r : std_logic>>.
  hier_path* ext = s->MakeHier_path();
  ext->VpiName(".tb.dut.r");
  ext->VpiExternalName(true);
  assignment* ext_assign = s->MakeAssignment();
  ext_assign->Lhs(Ref(s, "a"));
  ext_assign->Rhs(ext);
  stmts->push_back(ext_assign);

  r.d->AllModules(Push(s->MakeModule_instVec(), m));
  r.d->TopModules(Push(s->MakeModule_instVec(), m));
  r.design_h = s->MakeUhdmHandle(uhdmdesign, r.d);
  return r;
}

vpiHandle H(Serializer* s, const any* object) {
  return s->MakeUhdmHandle(object->UhdmType(), object);
}

}  // namespace

// Every new property and relation is reachable through vpi_get / vpi_get_str
// / vpi_handle / vpi_iterate, with the VHPI constant where VHPI has one.
TEST(Vhdl, VpiAccess) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);

  vpiHandle top = H(&s, r.top);
  EXPECT_EQ(vpi_get(vpiType, top), vpiModule);
  EXPECT_EQ(vpi_get(vpiLanguage, top), vpiVhdlLanguage);
  EXPECT_STREQ(vpi_get_str(vpiArchitectureName, top), "rtl");
  EXPECT_STREQ(vpi_get_str(vhpiLibLogicalNameP, top), "work");

  vpiHandle u1 = H(&s, r.u1);
  EXPECT_EQ(vpi_get(vhpiCompInstKindP, u1), vhpiComp);
  EXPECT_STREQ(vpi_get_str(vhpiCompNameP, u1), "sub");

  vpiHandle proc = H(&s, r.proc);
  EXPECT_EQ(vpi_get(vhpiIsPostponedP, proc), 1);
  EXPECT_EQ(vpi_get(vhpiIsPassiveP, proc), 0);

  // The written direction of a range: `0 to 1000000`.
  EXPECT_EQ(vpi_get(vhpiIsUpP, H(&s, r.distance_range)), 1);

  vpiHandle bus = H(&s, r.bus_port);
  vpiHandle view = vpi_handle(vpiModeView, bus);
  ASSERT_NE(view, nullptr);
  EXPECT_EQ(vpi_get(vpiType, view), vpiModeView);
  EXPECT_STREQ(vpi_get_str(vpiName, view), "bus_view");
  int32_t n_elems = 0;
  vpiHandle it = vpi_iterate(vpiIODecl, view);
  while (vpiHandle e = vpi_scan(it)) {
    ++n_elems;
    vpi_release_handle(e);
  }
  EXPECT_EQ(n_elems, 2);

  vpiHandle comp = H(&s, r.sub_comp);
  EXPECT_EQ(vpi_get(vpiType, comp), vpiCompDecl);
  EXPECT_EQ(vpi_get(vpiType, comp), vhpiCompDeclK);

  vpiHandle dist = H(&s, r.distance);
  EXPECT_EQ(vpi_get(vpiType, dist), vhpiPhysTypeDeclK);
  int32_t n_units = 0;
  it = vpi_iterate(vpiPhysicalUnit, dist);
  while (vpiHandle u = vpi_scan(it)) {
    ++n_units;
    vpi_release_handle(u);
  }
  EXPECT_EQ(n_units, 2);

  // A constrained string subtype: string(1 to 5).
  int32_t n_ranges = 0;
  it = vpi_iterate(vpiRange, H(&s, r.str5));
  while (vpiHandle rg = vpi_scan(it)) {
    ++n_ranges;
    EXPECT_EQ(vpi_get(vhpiIsUpP, rg), 1);
    vpi_release_handle(rg);
  }
  EXPECT_EQ(n_ranges, 1);

  // A REAL subtype: real range 20.0 downto 0.0, a subtype of real.
  n_ranges = 0;
  it = vpi_iterate(vpiRange, H(&s, r.rs));
  while (vpiHandle rg = vpi_scan(it)) {
    ++n_ranges;
    EXPECT_EQ(vpi_get(vhpiIsUpP, rg), 0);
    vpiHandle left = vpi_handle(vpiLeftRange, rg);
    ASSERT_NE(left, nullptr);
    EXPECT_EQ(vpi_get(vpiConstType, left), vpiRealConst);
    vpi_release_handle(left);
    vpi_release_handle(rg);
  }
  EXPECT_EQ(n_ranges, 1);
  vpiHandle alias = vpi_handle(vpiTypedefAlias, H(&s, r.rs));
  ASSERT_NE(alias, nullptr);
  vpiHandle base = vpi_handle(vpiActual, alias);
  ASSERT_NE(base, nullptr);
  EXPECT_STREQ(vpi_get_str(vpiName, base), "real");
  vpi_release_handle(base);
  vpi_release_handle(alias);

  vpiHandle ev = H(&s, r.event_attr);
  EXPECT_EQ(vpi_get(vpiType, ev), vhpiSimpAttrNameK);
  EXPECT_EQ(vpi_get(vhpiPredefAttrP, ev), vhpiEventPA);
  EXPECT_NE(vpi_handle(vpiPrefix, ev), nullptr);

  vpiHandle inertial = H(&s, r.inertial_assign);
  EXPECT_NE(vpi_handle(vpiRejectTime, inertial), nullptr);
  int32_t n_wave = 0;
  it = vpi_iterate(vpiWaveformElem, inertial);
  while (vpiHandle w = vpi_scan(it)) {
    EXPECT_EQ(vpi_get(vpiType, w), vhpiWaveformElemK);
    ++n_wave;
    vpi_release_handle(w);
  }
  EXPECT_EQ(n_wave, 2);
  EXPECT_EQ(vpi_get(vhpiIsTransportP, H(&s, r.transport_assign)), 1);

  vpiHandle loop = H(&s, r.loop);
  EXPECT_NE(vpi_handle(vpiRange, loop), nullptr);
  EXPECT_NE(vpi_handle(vpiLoopVars, loop), nullptr);
  vpiHandle exit_h = H(&s, r.exit_stmt);
  EXPECT_STREQ(vpi_get_str(vhpiLoopLabelNameP, exit_h), "outer");
  EXPECT_NE(vpi_handle(vpiCondition, exit_h), nullptr);
  EXPECT_NE(vpi_handle(vpiCondition, H(&s, r.next_stmt)), nullptr);

  vpiHandle wait = H(&s, r.wait);
  EXPECT_NE(vpi_handle(vpiTimeout, wait), nullptr);
  it = vpi_iterate(vpiSensitivity, wait);
  ASSERT_NE(it, nullptr);
  EXPECT_NE(vpi_scan(it), nullptr);

  EXPECT_EQ(vpi_get(vpiOpType, H(&s, r.match_eq)), vpiMatchEqOp);
  it = vpi_iterate(vpiChoice, H(&s, r.range_choice));
  ASSERT_NE(it, nullptr);
  vpiHandle choice = vpi_scan(it);
  ASSERT_NE(choice, nullptr);
  EXPECT_EQ(vpi_get(vpiType, choice), vpiRange);
}

// The VHDL operators and attribute names print in VHDL syntax.
TEST(Vhdl, PrettyPrint) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);
  ExprEval eval;
  auto print = [&](const any* object) {
    std::stringstream out;
    eval.prettyPrint(s, object, 0, out);
    return out.str();
  };
  EXPECT_EQ(print(r.match_eq), "i ?= 3");
  EXPECT_EQ(print(r.mod_rol), "i mod 2 rol 1");
  EXPECT_EQ(print(r.abs_op), "abs i");
  EXPECT_EQ(print(r.event_attr), "clk'event");
  EXPECT_EQ(print(r.range_attr), "q'range");
}

// The visitor reaches the new objects and prints the new properties.
TEST(Vhdl, Visitor) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);
  const std::string dump = designs_to_string({r.design_h});
  for (std::string_view expected :
       {"\\_access_typespec", "\\_file_typespec", "\\_physical_typespec",
        "\\_mode_view", "\\_comp_decl",
        "\\_attribute_name", "\\_waveform_elem", "vpiArchitectureName:rtl",
        "vpiLanguage:1", "vhpiIsPostponedP:1", "vhpiIsTransportP:1",
        "vhpiIsUnconstrainedP:1", "vhpiIsSharedP:1", "vhpiIsDeferredP:1",
        "vhpiLoopLabelNameP:outer", "vpiExternalName:1", "vhpiIsUpP:1"}) {
    EXPECT_NE(dump.find(expected), std::string::npos)
        << "missing " << expected << " in\n" << dump;
  }
}

// A listener enters each new object.  It enters an object every time it
// reaches it (a child's VpiParent reaches it again), so count distinct ones.
TEST(Vhdl, Listener) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);
  struct Counter : public UhdmListener {
    std::set<const any*> physical, view, comp, attr, wave, access, file;
    void enterAccess_typespec(const access_typespec* o) override { access.insert(o); }
    void enterFile_typespec(const file_typespec* o) override { file.insert(o); }
    void enterPhysical_typespec(const physical_typespec* o) override { physical.insert(o); }
    void enterMode_view(const mode_view* o) override { view.insert(o); }
    void enterComp_decl(const comp_decl* o) override { comp.insert(o); }
    void enterAttribute_name(const attribute_name* o) override { attr.insert(o); }
    void enterWaveform_elem(const waveform_elem* o) override { wave.insert(o); }
  } counter;
  counter.listenDesign(r.d);
  EXPECT_EQ(counter.physical.size(), 1);
  EXPECT_EQ(counter.access.size(), 1);
  EXPECT_EQ(counter.file.size(), 1);
  EXPECT_EQ(counter.view.size(), 1);
  EXPECT_EQ(counter.comp.size(), 1);
  EXPECT_EQ(counter.attr.size(), 2);
  EXPECT_EQ(counter.wave.size(), 2);
}

// A deep clone keeps the VHDL properties and relations.
TEST(Vhdl, DeepClone) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);
  ElaboratorContext ctx(&s, /*debug=*/false, /*muteErrors=*/true);
  assignment* copy = r.inertial_assign->DeepClone(nullptr, &ctx);
  ASSERT_NE(copy, nullptr);
  ASSERT_NE(copy->Waveform_elems(), nullptr);
  EXPECT_EQ(copy->Waveform_elems()->size(), 2);
  EXPECT_NE(copy->Waveform_elems()->at(0), r.inertial_assign->Waveform_elems()->at(0));
  EXPECT_NE(copy->Reject_time(), nullptr);
  port* bus = r.bus_port->DeepClone(nullptr, &ctx);
  EXPECT_EQ(bus->Mode_view(), r.view);  // a declaration is referenced, not copied
  wait_stmt* wait = r.wait->DeepClone(nullptr, &ctx);
  ASSERT_NE(wait->Sensitivities(), nullptr);
  EXPECT_EQ(wait->Sensitivities()->size(), 1);
  EXPECT_NE(wait->Timeout(), nullptr);
  break_stmt* exit_stmt = r.exit_stmt->DeepClone(nullptr, &ctx);
  EXPECT_EQ(exit_stmt->VhpiLoopLabelNameP(), "outer");
  EXPECT_NE(exit_stmt->Condition(), nullptr);
}

// Without typespec uniquification, as Surelog elaborates, a tagged_pattern
// whose pattern refers to an object is cloned with its operation: in a copy
// of a function, `(others => x(x'left))` names the copy's x, not another
// copy's (Surelog #4946).  One whose pattern is a constant is shared.
TEST(Vhdl, DeepCloneTaggedPatternWithReference) {
  Serializer s;
  ElaboratorContext ctx(&s, /*debug=*/false, /*muteErrors=*/true);
  ctx.m_elaborator.uniquifyTypespec(false);
  operation* agg = s.MakeOperation();
  agg->VpiOpType(vpiAssignmentPatternOp);
  VectorOfany* operands = s.MakeAnyVec();
  agg->Operands(operands);
  tagged_pattern* byRef = s.MakeTagged_pattern();
  byRef->VpiParent(agg);
  ref_obj* x = s.MakeRef_obj();
  x->VpiName("x");
  x->VpiParent(byRef);
  byRef->Pattern(x);
  operands->push_back(byRef);
  tagged_pattern* byConst = s.MakeTagged_pattern();
  byConst->VpiParent(agg);
  constant* zero = s.MakeConstant();
  zero->VpiValue("UINT:0");
  zero->VpiSize(1);
  zero->VpiParent(byConst);
  byConst->Pattern(zero);
  operands->push_back(byConst);
  operation* copy = agg->DeepClone(nullptr, &ctx);
  ASSERT_NE(copy, nullptr);
  ASSERT_NE(copy->Operands(), nullptr);
  ASSERT_EQ(copy->Operands()->size(), 2);
  const any* clonedRef = copy->Operands()->at(0);
  EXPECT_NE(clonedRef, byRef);
  EXPECT_EQ(clonedRef->VpiParent(), copy);
  const tagged_pattern* tp = any_cast<const tagged_pattern*>(clonedRef);
  ASSERT_NE(tp, nullptr);
  EXPECT_NE(tp->Pattern(), x);
  EXPECT_EQ(copy->Operands()->at(1), byConst);
}

// Save and restore give back the same design.
TEST(Vhdl, Serialization) {
  Serializer s;
  VhdlDesign r = BuildVhdlDesign(&s);
  const std::string orig = designs_to_string({r.design_h});
  const std::string filename = testing::TempDir() + "/vhdl_test.uhdm";
  s.Save(filename);
  Serializer s2;
  const std::vector<vpiHandle> restored = s2.Restore(filename);
  EXPECT_EQ(orig, designs_to_string(restored));
}

// A folded definition's instance keeps its generic map: ref_module
// param_assigns, through the VPI and a save / restore.
TEST(Vhdl, RefModuleGenericMap) {
  Serializer s;
  design* d = s.MakeDesign();
  d->VpiName("d");
  module_inst* m = s.MakeModule_inst();
  m->VpiName("work@top");
  m->VpiDefName("work@top");
  m->VpiParent(d);
  d->AllModules(s.MakeModule_instVec());
  d->AllModules()->push_back(m);
  ref_module* rm = s.MakeRef_module();
  rm->VpiName("u");
  rm->VpiDefName("work@sub");
  rm->VpiParent(m);
  m->Ref_modules(s.MakeRef_moduleVec());
  m->Ref_modules()->push_back(rm);
  param_assign* pa = s.MakeParam_assign();
  pa->VpiParent(rm);
  pa->VpiConnByName(true);
  parameter* formal = s.MakeParameter();
  formal->VpiName("w");
  formal->VpiParent(pa);
  pa->Lhs(formal);
  constant* actual = Int(&s, 4);
  actual->VpiParent(pa);
  pa->Rhs(actual);
  rm->Param_assigns(s.MakeParam_assignVec());
  rm->Param_assigns()->push_back(pa);

  vpiHandle dh = s.MakeUhdmHandle(uhdmdesign, d);
  auto count = [](vpiHandle rmh) {
    int32_t n = 0;
    vpiHandle it = vpi_iterate(vpiParamAssign, rmh);
    while (vpiHandle h = vpi_scan(it)) {
      vpiHandle lhs = vpi_handle(vpiLhs, h);
      EXPECT_STREQ(vpi_get_str(vpiName, lhs), "w");
      vpi_release_handle(lhs);
      vpi_release_handle(h);
      ++n;
    }
    return n;
  };
  EXPECT_EQ(count(s.MakeUhdmHandle(uhdmref_module, rm)), 1);

  const std::string orig = designs_to_string({dh});
  const std::string filename = testing::TempDir() + "/ref_module_test.uhdm";
  s.Save(filename);
  Serializer s2;
  const std::vector<vpiHandle> restored = s2.Restore(filename);
  EXPECT_EQ(orig, designs_to_string(restored));
  EXPECT_NE(orig.find("vpiParamAssign"), std::string::npos);
}

// The lint implements SystemVerilog rules: a VHDL unit calling a library
// subprogram whose package was not analyzed (rising_edge) is not an
// undefined SystemVerilog function.
static int undefinedCalls(int32_t language) {
  std::unique_ptr<Serializer> s(new Serializer);
  int count = 0;
  s->SetErrorHandler([&count](ErrorType type, const std::string&, const any*,
                              const any*) {
    if (type == ErrorType::UHDM_UNDEFINED_TASK_FUNC) count++;
  });
  design* d = s->MakeDesign();
  d->VpiName("d");
  module_inst* m = s->MakeModule_inst();
  m->VpiName("work@m");
  m->VpiDefName("work@m");
  m->VpiFullName("work@m");
  m->VpiTop(true);
  m->VpiTopModule(true);
  m->VpiLanguage(language);
  m->VpiParent(d);
  d->TopModules(s->MakeModule_instVec());
  d->TopModules()->push_back(m);
  cont_assign* ca = s->MakeCont_assign();
  ca->VpiParent(m);
  m->Cont_assigns(s->MakeCont_assignVec());
  m->Cont_assigns()->push_back(ca);
  func_call* fc = s->MakeFunc_call();
  fc->VpiName("rising_edge");
  fc->VpiFile("f");
  fc->VpiLineNo(1);
  fc->VpiParent(ca);
  ca->Rhs(fc);
  std::vector<vpiHandle> designs{s->MakeUhdmHandle(uhdmdesign, d)};
  UhdmLint lint(s.get(), d);
  lint.listenDesigns(designs);
  return count;
}

TEST(Vhdl, LintSkipsVhdlUnits) {
  EXPECT_EQ(undefinedCalls(0), 1);  // SystemVerilog: reported
  EXPECT_EQ(undefinedCalls(vpiVhdlLanguage), 0);
}

namespace {
// A VHDL architecture work@m:
//   constant x : integer := 5;              -- m's parameter x
//   b1 : block is constant k : natural; ... -- gen_scope b1, parameter k
//   process  -- begin with parameter x (10), and function f, hoisted into
//            -- m's task_funcs, whose `return x` the front end bound to it
//   ... << constant ^.b1.k : natural >> ... -- an external name
struct ElabDesign {
  design* d = nullptr;
  module_inst* m = nullptr;
  parameter* processX = nullptr;
  parameter* k = nullptr;
  ref_obj* fx = nullptr;
  ref_obj* leaf = nullptr;
};

parameter* Param(Serializer* s, any* parent, std::string_view name) {
  parameter* p = s->MakeParameter();
  p->VpiName(name);
  p->VpiParent(parent);
  return p;
}

ElabDesign BuildElabDesign(Serializer* s) {
  ElabDesign r;
  r.d = s->MakeDesign();
  r.d->VpiName("d");
  module_inst* m = r.m = s->MakeModule_inst();
  m->VpiName("work@m");
  m->VpiDefName("work@m");
  m->VpiFullName("work@m");
  m->VpiTop(true);
  m->VpiTopModule(true);
  m->VpiLanguage(vpiVhdlLanguage);
  m->VpiParent(r.d);
  r.d->TopModules(Push(s->MakeModule_instVec(), m));
  m->Parameters(Push(s->MakeAnyVec(), Param(s, m, "x")));
  // b1 : block, with its constant k.
  gen_scope_array* gsa = s->MakeGen_scope_array();
  gsa->VpiName("b1");
  gsa->VpiParent(m);
  gen_scope* b1 = s->MakeGen_scope();
  b1->VpiName("b1");
  b1->VpiParent(gsa);
  gsa->Gen_scopes(Push(s->MakeGen_scopeVec(), b1));
  m->Gen_scope_arrays(Push(s->MakeGen_scope_arrayVec(), gsa));
  r.k = Param(s, b1, "k");
  b1->Parameters(Push(s->MakeAnyVec(), r.k));
  // The process and its constant x.
  always* proc = s->MakeAlways();
  proc->VpiParent(m);
  begin* body = s->MakeBegin();
  body->VpiParent(proc);
  proc->Stmt(body);
  r.processX = Param(s, body, "x");
  body->Parameters(Push(s->MakeAnyVec(), r.processX));
  m->Process(Push(s->MakeProcess_stmtVec(), (process_stmt*)proc));
  // function f return integer is begin return x; end;
  function* f = s->MakeFunction();
  f->VpiName("f");
  f->VpiParent(m);
  begin* fb = s->MakeBegin();
  fb->VpiParent(f);
  f->Stmt(fb);
  return_stmt* ret = s->MakeReturn_stmt();
  ret->VpiParent(fb);
  fb->Stmts(Push(s->MakeAnyVec(), ret));
  r.fx = s->MakeRef_obj();
  r.fx->VpiName("x");
  r.fx->VpiParent(ret);
  r.fx->Actual_group(r.processX);
  ret->VpiCondition(r.fx);
  m->Task_funcs(Push(s->MakeTask_funcVec(), (task_func*)f));
  // o <= << constant ^.b1.k : natural >>;
  cont_assign* ca = s->MakeCont_assign();
  ca->VpiParent(m);
  m->Cont_assigns(Push(s->MakeCont_assignVec(), ca));
  hier_path* hp = s->MakeHier_path();
  hp->VpiName("^.b1.k");
  hp->VpiExternalName(true);
  hp->VpiParent(ca);
  ca->Rhs(hp);
  hp->Path_elems(s->MakeAnyVec());
  for (std::string_view n : {"^", "b1", "k"}) {
    ref_obj* e = s->MakeRef_obj();
    e->VpiName(n);
    e->VpiParent(hp);
    hp->Path_elems()->push_back(e);
    r.leaf = e;
  }
  any_cast<ref_obj*>(hp->Path_elems()->at(1))->Actual_group(b1);
  return r;
}
}  // namespace

// A name in a subprogram declared in a process keeps the process's
// declaration the front end bound (Surelog #4783), and the leaf of an
// external name is bound in the region its path names (Surelog #4787).
TEST(Vhdl, ElaborationBindsProcessAndExternalNames) {
  Serializer s;
  ElabDesign r = BuildElabDesign(&s);
  ElaboratorContext ctx(&s, /*debug=*/false, /*muteErrors=*/true);
  std::vector<vpiHandle> designs{s.MakeUhdmHandle(uhdmdesign, r.d)};
  ctx.m_elaborator.listenDesigns(designs);
  const module_inst* top = r.d->TopModules()->front();
  ASSERT_NE(top->Task_funcs(), nullptr);
  const function* f = any_cast<const function*>(top->Task_funcs()->front());
  ASSERT_NE(f, nullptr);
  const begin* fb = any_cast<const begin*>(f->Stmt());
  ASSERT_NE(fb, nullptr);
  const return_stmt* ret = any_cast<const return_stmt*>(fb->Stmts()->front());
  const ref_obj* x = any_cast<const ref_obj*>(ret->VpiCondition());
  ASSERT_NE(x, nullptr);
  const any* xa = x->Actual_group();
  ASSERT_NE(xa, nullptr);
  EXPECT_NE(xa, top->Parameters()->front());  // not the architecture's x
  EXPECT_EQ(xa->VpiParent()->UhdmType(), uhdmbegin);
  const hier_path* hp = any_cast<const hier_path*>(top->Cont_assigns()->front()->Rhs());
  ASSERT_NE(hp, nullptr);
  const ref_obj* leaf = any_cast<const ref_obj*>(hp->Path_elems()->back());
  ASSERT_NE(leaf->Actual_group(), nullptr);
  EXPECT_EQ(leaf->Actual_group()->VpiName(), "k");
  EXPECT_EQ(leaf->Actual_group()->UhdmType(), uhdmparameter);
}
