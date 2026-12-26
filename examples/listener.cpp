// listener: walk a whole design with the two generated walkers.
//
//   ./out/listener out/design.uhdm
//
// 1. A UhdmListener (objects) that counts the objects of each class.
// 2. A VpiListener (VPI handles) that lists every always block of the
//    instance tree, with its kind, the instance it is in and its event
//    control (the sensitivity list).
//
// Both have one enter<Class>() and one leave<Class>() virtual function per
// class; override the ones you need.  The UhdmListener follows every
// relation, VpiParent() included, so from any object it reaches the whole
// design.  The VpiListener does not follow upward relations, so started on a
// top module it stays inside that instance tree.

#include <uhdm/ExprEval.h>
#include <uhdm/UhdmListener.h>
#include <uhdm/VpiListener.h>
#include <uhdm/uhdm.h>

#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace UHDM;

namespace {

// 1. Counts the objects of each class.  enterAny() runs once per object.
class ClassCounter final : public UhdmListener {
 public:
  std::map<std::string, int> counts;
  void enterAny(const any* const object) final {
    ++counts[UhdmName(object->UhdmType())];
  }
};

// 2. Collects the always blocks of an instance tree.
class AlwaysCollector final : public VpiListener {
 public:
  struct Process {
    std::string instance;     // full name of the enclosing instance
    std::string kind;         // always, always_ff, always_comb, always_latch
    std::string sensitivity;  // the event control, "" if none
    std::string location;     // file:line
  };
  std::vector<Process> processes;

  // The enclosing instance is the last module_inst entered and not yet left.
  void enterModule_inst(const module_inst* object, vpiHandle) final {
    instances_.push_back(object);
  }
  void leaveModule_inst(const module_inst*, vpiHandle) final {
    instances_.pop_back();
  }

  void enterAlways(const always* object, vpiHandle) final {
    Process p;
    p.instance =
        instances_.empty() ? "" : std::string(instances_.back()->VpiFullName());
    switch (object->VpiAlwaysType()) {
      case vpiAlwaysFF:
        p.kind = "always_ff";
        break;
      case vpiAlwaysComb:
        p.kind = "always_comb";
        break;
      case vpiAlwaysLatch:
        p.kind = "always_latch";
        break;
      default:
        p.kind = "always";
    }
    // `always @(...) stmt` is an always whose statement is an event_control;
    // its condition is the event expression (posedge clk or posedge rst is
    // an operation vpiEventOrOp of two vpiPosedgeOp operations).
    if (const event_control* ec = object->Stmt<event_control>()) {
      p.sensitivity = eval_.prettyPrint(ec->VpiCondition());
    }
    p.location = std::string(object->VpiFile()) + ":" +
                 std::to_string(object->VpiLineNo());
    processes.push_back(p);
  }

 private:
  std::vector<const module_inst*> instances_;
  ExprEval eval_;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: " << argv[0] << " <file.uhdm>\n";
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

  ClassCounter counter;
  counter.listenAny(d);
  std::cout << "objects per class:\n";
  for (const auto& [name, count] : counter.counts) {
    std::cout << "  " << name << ": " << count << "\n";
  }

  if (d->TopModules() == nullptr) {
    std::cout << "no instance tree (the file was written without "
                 "elaboration)\n";
    return 0;
  }
  AlwaysCollector collector;
  for (const module_inst* top : *d->TopModules()) {
    vpiHandle h = NewVpiHandle(top);
    collector.listenAny(h);
    vpi_release_handle(h);
  }
  std::cout << "always blocks in the instance tree:\n";
  for (const auto& p : collector.processes) {
    std::cout << "  " << p.instance << ": " << p.kind;
    if (!p.sensitivity.empty()) std::cout << " @(" << p.sensitivity << ")";
    std::cout << "  " << p.location << "\n";
  }
  return 0;
}
