// vpi_handle_by_name(): hierarchical and full names, and a NULL scope
// (chipsalliance/UHDM#1080).

#include <atomic>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

namespace {

// An elaborated design laid out the way Surelog writes it:
//
//   work@top                       (top module instance, net clk, port clk)
//     u_core                       (net data, port data)
//       u_alu                      (net acc)
//     g[0], g[1]                   (gen_scope_array per iteration, one
//       u                           unnamed gen_scope each, holding u)
//     h                            (gen_scope_array holding gen_scopes
//       h[0], h[1]                  h[0] and h[1], each holding v)
//         v
//     \esc.inst                    (an escaped instance name, net w)
class Design {
 public:
  Serializer s;
  design* d = nullptr;
  module_inst* top = nullptr;
  module_inst* u_core = nullptr;
  module_inst* u_alu = nullptr;
  module_inst* g1_u = nullptr;
  module_inst* h1_v = nullptr;
  module_inst* esc = nullptr;
  logic_net* clk = nullptr;
  logic_net* data = nullptr;
  port* data_port = nullptr;
  logic_net* acc = nullptr;
  logic_net* g1_u_net = nullptr;
  logic_net* esc_w = nullptr;
  vpiHandle dh = nullptr;

  Design() {
    d = s.MakeDesign();
    d->VpiName("work@top");
    d->AllModules(s.MakeModule_instVec());
    module_inst* def = s.MakeModule_inst();
    def->VpiName("work@top");
    def->VpiDefName("work@top");
    def->VpiParent(d);
    d->AllModules()->push_back(def);

    top = Instance("work@top", d, "work@top");
    d->TopModules(s.MakeModule_instVec());
    d->TopModules()->push_back(top);
    clk = Net(top, "clk");
    Port(top, "clk");

    u_core = Instance("u_core", top, "work@top.u_core");
    AddModule(top, u_core);
    data_port = Port(u_core, "data");
    data = Net(u_core, "data");
    u_alu = Instance("u_alu", u_core, "work@top.u_core.u_alu");
    AddModule(u_core, u_alu);
    acc = Net(u_alu, "acc");

    // for (genvar i = 0; i < 2; i++) begin : g  sub u (); end
    top->Gen_scope_arrays(s.MakeGen_scope_arrayVec());
    for (int i = 0; i < 2; ++i) {
      const std::string name = "g[" + std::to_string(i) + "]";
      gen_scope_array* ga = s.MakeGen_scope_array();
      ga->VpiName(name);
      ga->VpiFullName("work@top." + name);
      ga->VpiParent(top);
      top->Gen_scope_arrays()->push_back(ga);
      gen_scope* g = s.MakeGen_scope();
      g->VpiFullName("work@top." + name);
      g->VpiParent(ga);
      ga->Gen_scopes(s.MakeGen_scopeVec());
      ga->Gen_scopes()->push_back(g);
      module_inst* u = Instance("u", g, "work@top." + name + ".u");
      g->Modules(s.MakeModule_instVec());
      g->Modules()->push_back(u);
      logic_net* n = Net(u, "n");
      if (i == 1) {
        g1_u = u;
        g1_u_net = n;
      }
    }
    // A gen_scope_array "h" holding the gen_scopes "h[0]" and "h[1]".
    gen_scope_array* ha = s.MakeGen_scope_array();
    ha->VpiName("h");
    ha->VpiFullName("work@top.h");
    ha->VpiParent(top);
    top->Gen_scope_arrays()->push_back(ha);
    ha->Gen_scopes(s.MakeGen_scopeVec());
    for (int i = 0; i < 2; ++i) {
      const std::string name = "h[" + std::to_string(i) + "]";
      gen_scope* g = s.MakeGen_scope();
      g->VpiName(name);
      g->VpiFullName("work@top." + name);
      g->VpiParent(ha);
      ha->Gen_scopes()->push_back(g);
      module_inst* v = Instance("v", g, "work@top." + name + ".v");
      g->Modules(s.MakeModule_instVec());
      g->Modules()->push_back(v);
      if (i == 1) h1_v = v;
    }

    esc = Instance("\\esc.inst ", top, "work@top.\\esc.inst ");
    AddModule(top, esc);
    esc_w = Net(esc, "w");

    dh = s.MakeUhdmHandle(uhdmdesign, d);
  }
  ~Design() { vpi_release_handle(dh); }

  // vpi_handle_by_name(), returning the object (nullptr if none) and
  // releasing the handle.
  static const BaseClass* ByName(const std::string& name, vpiHandle scope) {
    std::string copy = name;
    vpiHandle h = vpi_handle_by_name(copy.data(), scope);
    if (h == nullptr) return nullptr;
    const BaseClass* object = static_cast<const BaseClass*>(
        reinterpret_cast<uhdm_handle*>(h)->object);
    vpi_release_handle(h);
    return object;
  }

  const BaseClass* ByNameIn(const std::string& name, const BaseClass* scope) {
    vpiHandle h = NewVpiHandle(scope);
    const BaseClass* object = ByName(name, h);
    vpi_release_handle(h);
    return object;
  }

 private:
  module_inst* Instance(const std::string& name, BaseClass* parent,
                        const std::string& full_name) {
    module_inst* m = s.MakeModule_inst();
    m->VpiName(name);
    m->VpiDefName("work@sub");
    m->VpiFullName(full_name);
    m->VpiParent(parent);
    return m;
  }
  void AddModule(module_inst* parent, module_inst* child) {
    if (parent->Modules() == nullptr) parent->Modules(s.MakeModule_instVec());
    parent->Modules()->push_back(child);
  }
  logic_net* Net(module_inst* m, const std::string& name) {
    logic_net* n = s.MakeLogic_net();
    n->VpiName(name);
    n->VpiFullName(std::string(m->VpiFullName()) + "." + name);
    n->VpiParent(m);
    if (m->Nets() == nullptr) m->Nets(s.MakeNetVec());
    m->Nets()->push_back(n);
    return n;
  }
  port* Port(module_inst* m, const std::string& name) {
    port* p = s.MakePort();
    p->VpiName(name);
    p->VpiParent(m);
    if (m->Ports() == nullptr) m->Ports(s.MakePortVec());
    m->Ports()->push_back(p);
    return p;
  }
};

}  // namespace

TEST(HandleByName, NullScopeAbsoluteFullName) {
  Design t;
  EXPECT_EQ(Design::ByName("work@top.u_core.u_alu", nullptr), t.u_alu);
  // Without the library prefix of the top.
  EXPECT_EQ(Design::ByName("top.u_core.u_alu", nullptr), t.u_alu);
  // The top itself: the instance, not the definition (allModules).
  EXPECT_EQ(Design::ByName("work@top", nullptr), t.top);
  EXPECT_EQ(Design::ByName("top", nullptr), t.top);
  EXPECT_EQ(Design::ByName("work@top.clk", nullptr), t.clk);
}

TEST(HandleByName, DesignScopeAbsoluteName) {
  Design t;
  EXPECT_EQ(Design::ByName("work@top.u_core", t.dh), t.u_core);
  EXPECT_EQ(Design::ByName("top.u_core.u_alu.acc", t.dh), t.acc);
}

TEST(HandleByName, RelativeNameFromAnInstance) {
  Design t;
  EXPECT_EQ(t.ByNameIn("u_core.u_alu", t.top), t.u_alu);
  EXPECT_EQ(t.ByNameIn("u_alu.acc", t.u_core), t.acc);
  // An absolute name from a scope below the top.
  EXPECT_EQ(t.ByNameIn("work@top.u_core.u_alu", t.u_alu), t.u_alu);
  EXPECT_EQ(t.ByNameIn("top.g[1].u", t.u_core), t.g1_u);
}

TEST(HandleByName, GenerateArrayElement) {
  Design t;
  // One gen_scope_array per iteration, named "g[1]".
  EXPECT_EQ(Design::ByName("work@top.g[1].u", nullptr), t.g1_u);
  EXPECT_EQ(Design::ByName("top.g[1].u.n", nullptr), t.g1_u_net);
  EXPECT_EQ(t.ByNameIn("g[1].u", t.top), t.g1_u);
  // A gen_scope_array "h" holding gen_scopes named "h[1]".
  EXPECT_EQ(t.ByNameIn("h[1].v", t.top), t.h1_v);
  EXPECT_EQ(Design::ByName("top.h[1].v", nullptr), t.h1_v);
}

TEST(HandleByName, NetInANestedInstance) {
  Design t;
  EXPECT_EQ(Design::ByName("work@top.u_core.u_alu.acc", nullptr), t.acc);
  // The last component prefers the net to a port of the same name.
  EXPECT_EQ(Design::ByName("work@top.u_core.data", nullptr), t.data);
}

TEST(HandleByName, UnknownNamesGiveNull) {
  Design t;
  EXPECT_EQ(Design::ByName("work@top.u_core.nope", nullptr), nullptr);
  EXPECT_EQ(Design::ByName("nope.u_core", nullptr), nullptr);
  EXPECT_EQ(Design::ByName("work@top..u_core", nullptr), nullptr);
  EXPECT_EQ(Design::ByName("work@top.", nullptr), nullptr);
  EXPECT_EQ(Design::ByName("", nullptr), nullptr);
  EXPECT_EQ(t.ByNameIn("u_alu.nope", t.u_core), nullptr);
  EXPECT_EQ(vpi_handle_by_name(nullptr, t.dh), nullptr);
  EXPECT_EQ(vpi_handle_by_name(nullptr, nullptr), nullptr);
}

TEST(HandleByName, EscapedIdentifier) {
  Design t;
  // The dot inside the escaped name does not split it.
  EXPECT_EQ(Design::ByName("work@top.\\esc.inst .w", nullptr), t.esc_w);
  EXPECT_EQ(Design::ByName("work@top.\\esc.inst ", nullptr), t.esc);
  EXPECT_EQ(t.ByNameIn("\\esc.inst .w", t.top), t.esc_w);
  EXPECT_EQ(t.ByNameIn("\\esc.inst", t.top), t.esc);
}

TEST(HandleByName, SingleNameUnchanged) {
  Design t;
  // A direct member, as GetByVpiName() finds it: the port comes first.
  EXPECT_EQ(t.ByNameIn("data", t.u_core), t.u_core->GetByVpiName("data"));
  EXPECT_EQ(t.ByNameIn("data", t.u_core), t.data_port);
  EXPECT_EQ(t.ByNameIn("u_alu", t.u_core), t.u_alu);
  EXPECT_EQ(Design::ByName("work@top", t.dh), t.d->GetByVpiName("work@top"));
}

TEST(HandleByName, AfterSaveAndRestore) {
  std::stringstream strm;
  {
    Design t;
    t.s.Save(strm);
  }
  Serializer s;
  const std::vector<vpiHandle> designs = s.Restore(strm);
  ASSERT_EQ(designs.size(), 1u);
  std::string name = "work@top.g[1].u.n";
  vpiHandle h = vpi_handle_by_name(name.data(), nullptr);
  ASSERT_NE(h, nullptr);
  EXPECT_EQ(vpi_get_str(vpiFullName, h), name);
  vpi_release_handle(h);
  // The restored design is the only live one: the destroyed Serializer's
  // designs are not searched.
  EXPECT_EQ(Serializer::LiveDesigns().size(), 1u);
  for (vpiHandle d : designs) vpi_release_handle(d);
}

TEST(HandleByName, DestroyedSerializerIsNotSearched) {
  {
    Design t;
    EXPECT_EQ(Design::ByName("work@top.u_core", nullptr), t.u_core);
  }
  // No live Serializer: nothing to search, and nothing dangling touched.
  EXPECT_TRUE(Serializer::LiveDesigns().empty());
  EXPECT_EQ(Design::ByName("work@top.u_core", nullptr), nullptr);
  {
    Serializer s;  // a live Serializer with no design
    EXPECT_EQ(Design::ByName("work@top.u_core", nullptr), nullptr);
  }
}

TEST(HandleByName, SeveralSerializersInConstructionOrder) {
  Design first;
  Design second;
  // Both designs have work@top.u_core: the first Serializer's wins.
  EXPECT_EQ(Design::ByName("work@top.u_core", nullptr), first.u_core);
  const std::vector<const design*> live = Serializer::LiveDesigns();
  ASSERT_EQ(live.size(), 2u);
  EXPECT_EQ(live[0], first.d);
  EXPECT_EQ(live[1], second.d);
  // A design scope picks one.
  EXPECT_EQ(Design::ByName("work@top.u_core", second.dh), second.u_core);
}

TEST(HandleByName, SerializersOnSeveralThreads) {
  Design t;
  std::atomic<bool> ok{true};
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&ok, &t]() {
      for (int j = 0; j < 50; ++j) {
        Design other;  // made and destroyed while the others look up
        if (Design::ByName("work@top.u_core.u_alu", nullptr) != t.u_alu) {
          ok = false;
        }
      }
    });
  }
  for (std::thread& th : threads) th.join();
  EXPECT_TRUE(ok);
  EXPECT_EQ(Serializer::LiveDesigns().size(), 1u);
}
