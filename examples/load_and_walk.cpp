// load_and_walk: read a .uhdm file and print its instance tree, with the
// ports of every instance.
//
//   ./out/load_and_walk out/design.uhdm
//   ./out/load_and_walk out/surelog/slpp_all/surelog.uhdm
//   ./out/load_and_walk out/design.uhdm 'top.g_sync[0].u_sync' top.u_wide.clk
//
// The names after the file are looked up with vpi_handle_by_name(), which
// takes a full hierarchical name with a NULL scope: no walk needed to get
// back to an instance whose name you kept.
//
// A design has two trees (see the uhdm-usage skill, "Navigate"):
//  - AllModules(): the module DEFINITIONS, one per module, parameters
//    unresolved;
//  - TopModules(): the INSTANCE tree, top->Modules() and so on, with the
//    generate blocks resolved into gen_scope_array / gen_scope objects.
// This example walks the instance tree with the C++ accessors.  Every
// accessor that returns a vector returns nullptr when the vector is empty.

#include <uhdm/uhdm.h>  // every class, the Serializer and the VPI

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace UHDM;

namespace {

const char* Direction(int32_t direction) {
  switch (direction) {
    case vpiInput:
      return "input";
    case vpiOutput:
      return "output";
    case vpiInout:
      return "inout";
    default:
      return "?";
  }
}

// The text of a port connection: the name of the object it refers to
// (`clk`, `async_in[0]`, ...), or the decompiled expression.
std::string ConnText(const any* conn) {
  if (conn == nullptr) return "(unconnected)";
  if (const ref_obj* ref = any_cast<const ref_obj*>(conn)) {
    std::string text(ref->VpiName());
    if (const bit_select* bs = any_cast<const bit_select*>(conn)) {
      if (const expr* index = bs->VpiIndex()) {
        text += "[" + std::string(index->VpiDecompile()) + "]";
      }
    }
    return text;
  }
  if (const expr* e = any_cast<const expr*>(conn)) {
    return std::string(e->VpiDecompile());
  }
  return std::string(conn->VpiName());
}

void WalkScope(const BaseClass* scope, int depth);

// One instance: its name, its definition, its ports, then what is below it.
void WalkInstance(const module_inst* inst, int depth) {
  const std::string indent(2 * depth, ' ');
  std::cout << indent << inst->VpiName() << " (" << inst->VpiDefName() << ")\n";
  if (inst->Ports() != nullptr) {
    for (const port* p : *inst->Ports()) {
      // High_conn: the expression in the PARENT (what the instance port is
      // connected to); Low_conn: the net or variable inside the instance.
      // A top module has no high connection.
      std::cout << indent << "  port " << Direction(p->VpiDirection()) << " "
                << p->VpiName();
      if (p->High_conn() != nullptr) {
        std::cout << " <- " << ConnText(p->High_conn());
      }
      std::cout << "\n";
    }
  }
  WalkScope(inst, depth + 1);
}

// What a module instance or a generate scope holds: instances, and generate
// blocks.  An elaborated `for (genvar i ...) begin : g` is a gen_scope_array
// per iteration, named g[0], g[1], ..., each with one gen_scope.
void WalkScope(const BaseClass* scope, int depth) {
  const VectorOfmodule_inst* modules = nullptr;
  const VectorOfgen_scope_array* gen_arrays = nullptr;
  if (const module_inst* m = any_cast<const module_inst*>(scope)) {
    modules = m->Modules();
    gen_arrays = m->Gen_scope_arrays();
  } else if (const gen_scope* g = any_cast<const gen_scope*>(scope)) {
    modules = g->Modules();
    gen_arrays = g->Gen_scope_arrays();
  }
  if (modules != nullptr) {
    for (const module_inst* sub : *modules) WalkInstance(sub, depth);
  }
  if (gen_arrays != nullptr) {
    const std::string indent(2 * depth, ' ');
    for (const gen_scope_array* ga : *gen_arrays) {
      std::cout << indent << ga->VpiName() << " (generate block)\n";
      if (ga->Gen_scopes() == nullptr) continue;
      for (const gen_scope* g : *ga->Gen_scopes()) WalkScope(g, depth + 1);
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: " << argv[0] << " <file.uhdm> [full name...]\n";
    return 2;
  }

  // Restore() throws (a kj::Exception) on a file it cannot open.
  if (!std::filesystem::exists(argv[1])) {
    std::cerr << argv[1] << ": no such file\n";
    return 1;
  }
  // The Serializer owns every object it restores; keep it alive while you
  // use them.  Restore() takes a std::string or a std::filesystem::path.
  Serializer serializer;
  const std::vector<vpiHandle> designs =
      serializer.Restore(std::string(argv[1]));
  if (designs.empty()) {
    // A missing file, or one written by a UHDM of another version.
    std::cerr << argv[1] << ": no design\n";
    return 1;
  }

  for (vpiHandle h : designs) {
    const design* d = UhdmDesignFromVpiHandle(h);
    std::cout << "design " << d->VpiName() << "\n";
    if (d->AllModules() != nullptr) {
      std::cout << "module definitions:";
      for (const module_inst* m : *d->AllModules()) {
        std::cout << " " << m->VpiDefName();
      }
      std::cout << "\n";
    }
    if (d->TopModules() == nullptr) {
      std::cout << "no instance tree (the file was written without "
                   "elaboration)\n";
      continue;
    }
    std::cout << "instance tree:\n";
    for (const module_inst* top : *d->TopModules()) WalkInstance(top, 1);
  }

  // Look up full names: a NULL scope searches from the top of the design
  // (the top instances of the designs of the live Serializers); a scope
  // handle makes the name relative to it.  Keep the handles you will use
  // again, and vpi_release_handle() each one only when done with it: a
  // released handle must not be used.  (Or keep the object pointers:
  // the objects live as long as the Serializer.)
  for (int i = 2; i < argc; ++i) {
    vpiHandle h = vpi_handle_by_name(argv[i], nullptr);
    if (h == nullptr) {
      std::cout << argv[i] << ": not found\n";
      continue;
    }
    const any* object = static_cast<const any*>(
        reinterpret_cast<const uhdm_handle*>(h)->object);
    std::cout << argv[i] << ": " << UhdmName(object->UhdmType()) << " "
              << vpi_get_str(vpiFullName, h) << "\n";
    vpi_release_handle(h);
  }
  return 0;
}
