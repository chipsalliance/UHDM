// connectivity: follow one signal through the hierarchy, port by port.
//
//   ./out/connectivity out/design.uhdm top.clk
//   ./out/connectivity out/surelog/slpp_all/surelog.uhdm top.async_in
//
// UHDM is not a netlist: it does not give the drivers and loads of a signal,
// or a graph of the logic between signals.  (uhdm2rtlil builds that netlist,
// as Yosys RTLIL, from the UHDM design.)  What the elaborated model does give
// is enough to trace a signal across instances:
//  - each port of an instance has a High_conn(), the expression in the parent
//    it is connected to, and a Low_conn(), the net inside the instance;
//  - a reference (ref_obj, bit_select, ...) has an Actual_group(), the net or
//    variable its name resolves to, the same object wherever it is referred.
// This example indexes the ports of the instance tree by the nets on both
// sides, and walks from the given net down into the instances it is
// connected to and up to the parent port it comes from, each net once.  For
// each net it reaches, it also lists the always blocks that refer to it.

#include <uhdm/uhdm.h>

#include <deque>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace UHDM;

namespace {

// One port connection: the parent-side net and the instance-side net.
struct Link {
  const port* p = nullptr;
  const module_inst* inst = nullptr;  // the instance the port belongs to
  const any* high_net = nullptr;      // Actual of High_conn (parent side)
  std::string high_text;              // how the parent connects it
  const any* low_net = nullptr;       // Actual of Low_conn (instance side)
};

// The net or variable a connection expression refers to, if it is a
// reference (`clk`, `async_in[0]`, `q[3:0]`); nullptr for anything else
// (a constant, a concatenation, ...).
const any* ActualOf(const any* conn) {
  if (const ref_obj* r = any_cast<const ref_obj*>(conn)) {
    return r->Actual_group();
  }
  return nullptr;
}

std::string RefText(const any* conn) {
  if (conn == nullptr) return "";
  std::string text(conn->VpiName());
  if (const bit_select* bs = any_cast<const bit_select*>(conn)) {
    if (const expr* index = bs->VpiIndex()) {
      text += "[" + std::string(index->VpiDecompile()) + "]";
    }
  }
  return text;
}

std::string FullName(const any* object) {
  if (object == nullptr) return "?";
  if (const net* n = any_cast<const net*>(object)) {
    return std::string(n->VpiFullName());
  }
  if (const variables* v = any_cast<const variables*>(object)) {
    return std::string(v->VpiFullName());
  }
  return std::string(object->VpiName());
}

class Tracer {
 public:
  void Index(const module_inst* inst) {
    instances_.push_back(inst);
    // The instance each net belongs to.  (Do not rely on the net's
    // VpiParent() for this: in an elaborated design it may be another copy
    // of the instance.)
    if (inst->Nets() != nullptr) {
      for (const net* n : *inst->Nets()) owner_[n] = inst;
    }
    if (inst->Ports() != nullptr) {
      for (const port* p : *inst->Ports()) {
        Link link;
        link.p = p;
        link.inst = inst;
        link.high_net = ActualOf(p->High_conn());
        link.high_text = RefText(p->High_conn());
        link.low_net = ActualOf(p->Low_conn());
        links_.push_back(link);
      }
    }
    IndexScope(inst->Modules(), inst->Gen_scope_arrays());
  }

  // The net whose full name is `name`, in any instance.  Surelog prefixes
  // the top module with its library ("work@top.clk"): both forms match.
  const any* FindNet(const std::string& name) const {
    for (const module_inst* inst : instances_) {
      if (inst->Nets() == nullptr) continue;
      for (const net* n : *inst->Nets()) {
        std::string full(n->VpiFullName());
        if (full == name) return n;
        const size_t at = full.find('@');
        if (at != std::string::npos && full.substr(at + 1) == name) return n;
      }
    }
    return nullptr;
  }

  void Trace(const any* start) {
    std::deque<const any*> todo = {start};
    std::set<const any*> seen = {start};
    while (!todo.empty()) {
      const any* n = todo.front();
      todo.pop_front();
      std::cout << FullName(n) << "\n";
      Uses(n);
      for (const Link& l : links_) {
        // Down: the net is connected to a port of an instance below.
        if (l.high_net == n && l.low_net != nullptr &&
            seen.insert(l.low_net).second) {
          todo.push_back(l.low_net);
          std::cout << "  down  -> " << FullName(l.low_net) << "  (port "
                    << l.p->VpiName() << " of " << l.inst->VpiFullName()
                    << ", connected as " << l.high_text << ")\n";
        }
        // Up: the net is the inside of a port that has a parent connection.
        if (l.low_net == n && l.high_net != nullptr &&
            seen.insert(l.high_net).second) {
          todo.push_back(l.high_net);
          std::cout << "  up    -> " << FullName(l.high_net) << "  (port "
                    << l.p->VpiName() << " of " << l.inst->VpiFullName()
                    << ", connected as " << l.high_text << ")\n";
        }
      }
    }
  }

 private:
  void IndexScope(const VectorOfmodule_inst* modules,
                  const VectorOfgen_scope_array* gen_arrays) {
    if (modules != nullptr) {
      for (const module_inst* m : *modules) Index(m);
    }
    if (gen_arrays == nullptr) return;
    for (const gen_scope_array* ga : *gen_arrays) {
      if (ga->Gen_scopes() == nullptr) continue;
      for (const gen_scope* g : *ga->Gen_scopes()) {
        IndexScope(g->Modules(), g->Gen_scope_arrays());
      }
    }
  }

  // The always blocks of the net's instance that refer to it.  This is a
  // textual "is used by", not a driver/load analysis.
  void Uses(const any* n) {
    const auto it = owner_.find(n);
    if (it == owner_.end()) return;
    const module_inst* inst = it->second;
    if (inst->Process() == nullptr) return;
    for (const process_stmt* proc : *inst->Process()) {
      if (RefersTo(proc, n)) {
        std::cout << "  used in the always block at " << proc->VpiFile() << ":"
                  << proc->VpiLineNo() << "\n";
      }
    }
  }

  // True if a reference below `object` resolves to `target`.  A small
  // recursive walk over the statement and expression classes this design
  // uses; a UhdmListener or VpiListener does the same for every class.
  static bool RefersTo(const any* object, const any* target) {
    if (object == nullptr) return false;
    if (const ref_obj* r = any_cast<const ref_obj*>(object)) {
      return r->Actual_group() == target;
    }
    if (const operation* op = any_cast<const operation*>(object)) {
      if (op->Operands() != nullptr) {
        for (const any* o : *op->Operands()) {
          if (RefersTo(o, target)) return true;
        }
      }
      return false;
    }
    if (const always* a = any_cast<const always*>(object)) {
      return RefersTo(a->Stmt(), target);
    }
    if (const event_control* ec = any_cast<const event_control*>(object)) {
      return RefersTo(ec->VpiCondition(), target) ||
             RefersTo(ec->Stmt(), target);
    }
    if (const assignment* as = any_cast<const assignment*>(object)) {
      return RefersTo(as->Lhs(), target) || RefersTo(as->Rhs(), target);
    }
    if (const if_else* ie = any_cast<const if_else*>(object)) {
      return RefersTo(ie->VpiCondition(), target) ||
             RefersTo(ie->VpiStmt(), target) ||
             RefersTo(ie->VpiElseStmt(), target);
    }
    if (const if_stmt* is = any_cast<const if_stmt*>(object)) {
      return RefersTo(is->VpiCondition(), target) ||
             RefersTo(is->VpiStmt(), target);
    }
    if (const begin* b = any_cast<const begin*>(object)) {
      if (b->Stmts() != nullptr) {
        for (const any* s : *b->Stmts()) {
          if (RefersTo(s, target)) return true;
        }
      }
    }
    return false;
  }

  std::vector<const module_inst*> instances_;
  std::vector<Link> links_;
  std::map<const any*, const module_inst*> owner_;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: " << argv[0] << " <file.uhdm> <net full name>\n";
    return 2;
  }
  // Restore() throws (a kj::Exception) on a file it cannot open.
  if (!std::filesystem::exists(argv[1])) {
    std::cerr << argv[1] << ": no such file\n";
    return 1;
  }
  Serializer serializer;
  const std::vector<vpiHandle> designs =
      serializer.Restore(std::string(argv[1]));
  if (designs.empty()) {
    std::cerr << argv[1] << ": no design\n";
    return 1;
  }
  const design* d = UhdmDesignFromVpiHandle(designs[0]);
  if (d->TopModules() == nullptr) {
    std::cerr << argv[1] << ": no instance tree (write it with elaboration)\n";
    return 1;
  }
  Tracer tracer;
  for (const module_inst* top : *d->TopModules()) tracer.Index(top);
  const any* start = tracer.FindNet(argv[2]);
  if (start == nullptr) {
    std::cerr << argv[2] << ": no such net\n";
    return 1;
  }
  tracer.Trace(start);
  return 0;
}
