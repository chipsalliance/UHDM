// hierarchy_html: write the elaborated instance tree of a .uhdm file as one
// static HTML page (no server, no JavaScript): a foldable tree of the
// instances and generate blocks, each with its parameters and ports.
//
//   ./out/hierarchy_html out/surelog/slpp_all/surelog.uhdm out/hierarchy.html
//
// Use a file written with elaboration (`surelog -parse -elabuhdm`): only then
// are the generate blocks resolved (one gen_scope_array per loop iteration,
// none for an `if` whose condition is false) and the parameters folded to
// their values in each instance.  util/uhdm-hier.cpp prints the same tree as
// text.

#include <uhdm/ExprEval.h>  // ExprEval::prettyPrint, a decompiler
#include <uhdm/uhdm.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace UHDM;

namespace {

std::string Escape(std::string_view text) {
  std::string out;
  for (char c : text) {
    switch (c) {
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '&':
        out += "&amp;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        out += c;
    }
  }
  return out;
}

class HtmlWriter {
 public:
  explicit HtmlWriter(std::ostream& out) : out_(out) {}

  void Instance(const module_inst* inst) {
    out_ << "<li><details open><summary><span class=inst>"
         << Escape(inst->VpiName()) << "</span> <span class=def>"
         << Escape(inst->VpiDefName()) << "</span>";
    if (!inst->VpiFile().empty()) {
      out_ << " <span class=loc>" << Escape(inst->VpiFile()) << ":"
           << inst->VpiLineNo() << "</span>";
    }
    out_ << "</summary>\n";
    Parameters(inst->Param_assigns());
    Ports(inst->Ports());
    Children(inst->Modules(), inst->Gen_scope_arrays());
    out_ << "</details></li>\n";
  }

 private:
  // The parameter values of one instance: `param_assign`s, LHS = RHS.  In an
  // elaborated design the RHS is the folded value of this instance.
  void Parameters(const VectorOfparam_assign* assigns) {
    if (assigns == nullptr || assigns->empty()) return;
    out_ << "<div class=params>parameters:";
    for (const param_assign* pa : *assigns) {
      out_ << " <code>" << Escape(pa->Lhs() ? pa->Lhs()->VpiName() : "?")
           << " = " << Escape(Value(pa->Rhs())) << "</code>";
    }
    out_ << "</div>\n";
  }

  void Ports(const VectorOfport* ports) {
    if (ports == nullptr || ports->empty()) return;
    out_ << "<div class=ports>ports:";
    for (const port* p : *ports) {
      const char* dir = p->VpiDirection() == vpiInput    ? "in"
                        : p->VpiDirection() == vpiOutput ? "out"
                                                         : "inout";
      out_ << " <code>" << dir << " " << Escape(p->VpiName());
      if (p->High_conn() != nullptr) {
        out_ << " &larr; " << Escape(Value(p->High_conn()));
      }
      out_ << "</code>";
    }
    out_ << "</div>\n";
  }

  void Children(const VectorOfmodule_inst* modules,
                const VectorOfgen_scope_array* gen_arrays) {
    if ((modules == nullptr || modules->empty()) &&
        (gen_arrays == nullptr || gen_arrays->empty())) {
      return;
    }
    out_ << "<ul>\n";
    if (modules != nullptr) {
      for (const module_inst* m : *modules) Instance(m);
    }
    if (gen_arrays != nullptr) {
      for (const gen_scope_array* ga : *gen_arrays) {
        out_ << "<li><details open><summary><span class=gen>"
             << Escape(ga->VpiName()) << "</span> <span class=def>generate"
             << "</span></summary>\n";
        if (ga->Gen_scopes() != nullptr) {
          for (const gen_scope* g : *ga->Gen_scopes()) {
            // The genvar of a loop iteration is a local parameter of the
            // gen_scope (`i = 0`).
            Genvars(g->Parameters());
            Children(g->Modules(), g->Gen_scope_arrays());
          }
        }
        out_ << "</details></li>\n";
      }
    }
    out_ << "</ul>\n";
  }

  void Genvars(const VectorOfany* params) {
    if (params == nullptr || params->empty()) return;
    out_ << "<div class=params>parameters:";
    for (const any* p : *params) {
      if (const parameter* prm = any_cast<const parameter*>(p)) {
        out_ << " <code>" << Escape(prm->VpiName()) << " = "
             << Escape(ValueOfParameter(prm)) << "</code>";
      }
    }
    out_ << "</div>\n";
  }

  // A parameter object holds its value as a VPI value string ("UINT:0").
  static std::string ValueOfParameter(const parameter* p) {
    std::string v(p->VpiValue());
    const size_t colon = v.find(':');
    return colon == std::string::npos ? v : v.substr(colon + 1);
  }

  std::string Value(const any* object) {
    if (object == nullptr) return "";
    if (const constant* c = any_cast<const constant*>(object)) {
      if (!c->VpiDecompile().empty()) return std::string(c->VpiDecompile());
    }
    return eval_.prettyPrint(object);
  }

  std::ostream& out_;
  ExprEval eval_;
};

const char* const kHead = R"(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Design hierarchy</title>
<style>
body { font-family: sans-serif; }
ul { list-style: none; padding-left: 1.2em; border-left: 1px dotted #aaa; }
summary { cursor: pointer; }
.inst { font-weight: bold; }
.gen { font-weight: bold; color: #7a3e9d; }
.def { color: #2a6f97; }
.loc, .params, .ports { color: #666; font-size: 90%; }
.params, .ports { margin-left: 1.4em; }
code { background: #f3f3f3; padding: 0 0.2em; }
</style></head><body>
)";

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: " << argv[0] << " <file.uhdm> <out.html>\n";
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
  std::ofstream out(argv[2]);
  out << kHead;
  HtmlWriter writer(out);
  for (vpiHandle h : designs) {
    const design* d = UhdmDesignFromVpiHandle(h);
    out << "<h1>" << Escape(d->VpiName()) << "</h1>\n";
    if (d->TopModules() == nullptr) {
      out << "<p>No instance tree: write the file with elaboration.</p>\n";
      continue;
    }
    out << "<ul>\n";
    for (const module_inst* top : *d->TopModules()) writer.Instance(top);
    out << "</ul>\n";
  }
  out << "</body></html>\n";
  std::cout << "wrote " << argv[2] << "\n";
  return 0;
}
