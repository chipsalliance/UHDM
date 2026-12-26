// build_in_memory: make a small elaborated design with the factory API, save
// it to a .uhdm file, restore it, and print it.  No Surelog needed: the file
// it writes is the input of the other examples when Surelog is not around.
//
//   ./out/build_in_memory out/design.uhdm
//
// The design is a cut-down data/design.sv, built the way Surelog's
// elaboration (-elabuhdm) lays it out:
//
//   module counter #(WIDTH) (input clk, rst, output [WIDTH-1:0] q);
//     always_ff @(posedge clk or posedge rst) q <= q + 1;
//   endmodule
//   module sync2 (input clk, d, output q); ... endmodule
//   module top (input clk, rst, input [1:0] async_in, output [7:0] q_wide);
//     counter #(.WIDTH(8)) u_wide (.clk(clk), .rst(rst), .q(q_wide));
//     for (genvar i = 0; i < 1; i++) begin : g_sync
//       sync2 u_sync (.clk(clk), .d(async_in[i]), .q());
//     end
//   endmodule
//
// Every class has a Make<Class>() and a Make<Class>Vec() on the Serializer,
// which owns what it makes.  Set the parent of each object (VpiParent): the
// full names, the VPI and the listeners rely on it.

#include <uhdm/ExprEval.h>     // ExprEval::prettyPrint, a decompiler
#include <uhdm/uhdm.h>         // every class, the Serializer and the VPI
#include <uhdm/vpi_visitor.h>  // visit_designs, the uhdm-dump text

#include <iostream>
#include <string>
#include <vector>

using namespace UHDM;

namespace {

// A helper class, so that each object is one call.
class Builder {
 public:
  explicit Builder(Serializer& s) : s_(s) {}

  // `line`: where the instance is in data/design.sv.
  module_inst* Instance(std::string_view name, std::string_view def_name,
                        BaseClass* parent, const std::string& full_name,
                        uint32_t line) {
    module_inst* m = s_.MakeModule_inst();
    m->VpiName(name);
    m->VpiDefName(def_name);
    m->VpiFullName(full_name);
    m->VpiParent(parent);
    m->VpiFile("data/design.sv");
    m->VpiLineNo(line);
    return m;
  }

  logic_net* Net(module_inst* m, std::string_view name) {
    logic_net* n = s_.MakeLogic_net();
    n->VpiName(name);
    n->VpiFullName(std::string(m->VpiFullName()) + "." + std::string(name));
    n->VpiParent(m);
    if (m->Nets() == nullptr) m->Nets(s_.MakeNetVec());
    m->Nets()->push_back(n);
    return n;
  }

  // A reference to a net: what a port connection or an expression holds.
  ref_obj* Ref(logic_net* n, BaseClass* parent) {
    ref_obj* r = s_.MakeRef_obj();
    r->VpiName(n->VpiName());
    r->VpiFullName(n->VpiFullName());
    r->Actual_group(n);  // the object the name resolves to
    r->VpiParent(parent);
    return r;
  }

  // A port of `m`.  `low` is the net inside `m`; `high` is the expression in
  // the parent it is connected to (nullptr for a top module port).
  port* Port(module_inst* m, std::string_view name, int32_t direction,
             logic_net* low, any* high) {
    port* p = s_.MakePort();
    p->VpiName(name);
    p->VpiDirection(direction);
    p->VpiParent(m);
    p->Low_conn(Ref(low, p));
    if (high != nullptr) {
      high->VpiParent(p);
      p->High_conn(high);
    }
    if (m->Ports() == nullptr) m->Ports(s_.MakePortVec());
    m->Ports()->push_back(p);
    return p;
  }

  constant* Int(int64_t value) {
    constant* c = s_.MakeConstant();
    c->VpiConstType(vpiUIntConst);
    c->VpiValue("UINT:" + std::to_string(value));
    c->VpiDecompile(std::to_string(value));
    c->VpiSize(32);
    return c;
  }

  operation* Op(int32_t type, std::vector<any*> operands, BaseClass* parent) {
    operation* op = s_.MakeOperation();
    op->VpiOpType(type);
    op->VpiParent(parent);
    op->Operands(s_.MakeAnyVec());
    for (any* o : operands) {
      o->VpiParent(op);
      op->Operands()->push_back(o);
    }
    return op;
  }

 private:
  Serializer& s_;
};

design* BuildDesign(Serializer& s) {
  Builder b(s);
  design* d = s.MakeDesign();
  d->VpiName("examples");

  // The definitions (design::AllModules).  A real front end puts the whole
  // folded module there; here only their names.
  d->AllModules(s.MakeModule_instVec());
  for (const char* def : {"counter", "sync2", "top"}) {
    module_inst* m = s.MakeModule_inst();
    m->VpiDefName(def);
    m->VpiName(def);
    m->VpiParent(d);
    d->AllModules()->push_back(m);
  }

  // The instance tree (design::TopModules).
  module_inst* top = b.Instance("top", "top", d, "top", 32);
  top->VpiTopModule(true);
  d->TopModules(s.MakeModule_instVec());
  d->TopModules()->push_back(top);
  logic_net* clk = b.Net(top, "clk");
  logic_net* rst = b.Net(top, "rst");
  logic_net* async_in = b.Net(top, "async_in");
  logic_net* q_wide = b.Net(top, "q_wide");
  b.Port(top, "clk", vpiInput, clk, nullptr);
  b.Port(top, "rst", vpiInput, rst, nullptr);
  b.Port(top, "async_in", vpiInput, async_in, nullptr);
  b.Port(top, "q_wide", vpiOutput, q_wide, nullptr);

  // counter #(.WIDTH(8)) u_wide (.clk(clk), .rst(rst), .q(q_wide));
  module_inst* u_wide = b.Instance("u_wide", "counter", top, "top.u_wide", 40);
  top->Modules(s.MakeModule_instVec());
  top->Modules()->push_back(u_wide);
  {
    parameter* width = s.MakeParameter();
    width->VpiName("WIDTH");
    width->VpiFullName("top.u_wide.WIDTH");
    width->VpiParent(u_wide);
    u_wide->Parameters(s.MakeAnyVec());
    u_wide->Parameters()->push_back(width);
    param_assign* pa = s.MakeParam_assign();
    pa->VpiParent(u_wide);
    pa->Lhs(width);
    constant* eight = b.Int(8);
    eight->VpiParent(pa);
    pa->Rhs(eight);
    u_wide->Param_assigns(s.MakeParam_assignVec());
    u_wide->Param_assigns()->push_back(pa);
  }
  logic_net* c_clk = b.Net(u_wide, "clk");
  logic_net* c_rst = b.Net(u_wide, "rst");
  logic_net* c_q = b.Net(u_wide, "q");
  b.Port(u_wide, "clk", vpiInput, c_clk, b.Ref(clk, nullptr));
  b.Port(u_wide, "rst", vpiInput, c_rst, b.Ref(rst, nullptr));
  b.Port(u_wide, "q", vpiOutput, c_q, b.Ref(q_wide, nullptr));

  // always_ff @(posedge clk or posedge rst) q <= q + 1;
  {
    always* proc = s.MakeAlways();
    proc->VpiAlwaysType(vpiAlwaysFF);
    proc->VpiParent(u_wide);
    proc->VpiFile("data/design.sv");
    proc->VpiLineNo(14);
    event_control* ec = s.MakeEvent_control();
    ec->VpiParent(proc);
    operation* posedge_clk = b.Op(vpiPosedgeOp, {b.Ref(c_clk, nullptr)}, ec);
    operation* posedge_rst = b.Op(vpiPosedgeOp, {b.Ref(c_rst, nullptr)}, ec);
    ec->VpiCondition(b.Op(vpiEventOrOp, {posedge_clk, posedge_rst}, ec));
    assignment* nba = s.MakeAssignment();
    nba->VpiOpType(vpiAssignmentOp);
    nba->VpiBlocking(false);
    nba->VpiParent(ec);
    nba->Lhs(b.Ref(c_q, nba));
    nba->Rhs(b.Op(vpiAddOp, {b.Ref(c_q, nullptr), b.Int(1)}, nba));
    ec->Stmt(nba);
    proc->Stmt(ec);
    u_wide->Process(s.MakeProcess_stmtVec());
    u_wide->Process()->push_back(proc);
  }

  // for (genvar i = 0; i < 1; i++) begin : g_sync  sync2 u_sync (...); end
  // Elaborated: one gen_scope_array per iteration (g_sync[0]), each holding
  // one gen_scope, which holds the instances of the block.
  {
    gen_scope_array* ga = s.MakeGen_scope_array();
    ga->VpiName("g_sync[0]");
    ga->VpiFullName("top.g_sync[0]");
    ga->VpiParent(top);
    top->Gen_scope_arrays(s.MakeGen_scope_arrayVec());
    top->Gen_scope_arrays()->push_back(ga);
    gen_scope* g = s.MakeGen_scope();
    g->VpiFullName("top.g_sync[0]");
    g->VpiParent(ga);
    ga->Gen_scopes(s.MakeGen_scopeVec());
    ga->Gen_scopes()->push_back(g);

    module_inst* u_sync =
        b.Instance("u_sync", "sync2", g, "top.g_sync[0].u_sync", 45);
    g->Modules(s.MakeModule_instVec());
    g->Modules()->push_back(u_sync);
    logic_net* s_clk = b.Net(u_sync, "clk");
    logic_net* s_d = b.Net(u_sync, "d");
    b.Port(u_sync, "clk", vpiInput, s_clk, b.Ref(clk, nullptr));
    // .d(async_in[0]): a bit-select of the parent's net.
    bit_select* bit = s.MakeBit_select();
    bit->VpiName("async_in");
    bit->VpiFullName(async_in->VpiFullName());
    bit->Actual_group(async_in);
    constant* zero = b.Int(0);
    zero->VpiParent(bit);
    bit->VpiIndex(zero);
    b.Port(u_sync, "d", vpiInput, s_d, bit);
  }
  return d;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string file = argc > 1 ? argv[1] : "design.uhdm";

  {
    Serializer serializer;
    design* d = BuildDesign(serializer);
    // A handle for the VPI side (visit_designs, the listeners, vpi_*).
    vpiHandle dh = serializer.MakeUhdmHandle(uhdmdesign, d);
    serializer.Save(file);
    std::cout << "saved " << file << "\n";
    vpi_release_handle(dh);
  }  // The Serializer and every object it made are gone here.

  // Read it back, with a new Serializer, as any other tool would.
  Serializer serializer;
  const std::vector<vpiHandle> designs = serializer.Restore(file);
  if (designs.empty()) {
    std::cerr << file << ": no design\n";
    return 1;
  }

  // The uhdm-dump text of the whole design.
  visit_designs(designs, std::cout);

  // Decompile one expression: the right-hand side of the always block.
  const design* d = UhdmDesignFromVpiHandle(designs[0]);
  const module_inst* u_wide = d->TopModules()->front()->Modules()->front();
  const always* proc = any_cast<const always*>(u_wide->Process()->front());
  const event_control* ec = proc->Stmt<event_control>();
  const assignment* nba = ec->Stmt<assignment>();
  ExprEval eval;
  std::cout << "u_wide always_ff: " << eval.prettyPrint(ec->VpiCondition())
            << " " << eval.prettyPrint(nba->Lhs())
            << " <= " << eval.prettyPrint(nba->Rhs()) << "\n";
  return 0;
}
