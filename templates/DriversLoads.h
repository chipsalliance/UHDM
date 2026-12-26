// -*- c++ -*-

/*

 Copyright 2026 The UHDM authors.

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

/// \file DriversLoads.h
/// DriversLoads: fills the vpiDriver / vpiLoad relations of the nets and
/// variables of a design (IEEE 1800-2017 37.17, 37.18), so that
/// vpi_iterate(vpiDriver, net) and vpi_iterate(vpiLoad, net) return what
/// writes and what reads each net or variable.  Surelog runs it with
/// -driversloads (chipsalliance/UHDM#1101).
///
/// What is recorded, for each object (nets::Drivers() / nets::Loads(),
/// variables::Variable_drivers() / variables::Variable_loads()):
///  * a continuous assignment drives the objects of its left-hand side and
///    loads the objects of its right-hand side (`assign b = a;`: b is driven
///    by the cont_assign, a is loaded by it);
///  * a port drives the objects of its low conn (inside the instance) and
///    loads the objects of its high conn (in the parent) when it is an input,
///    the reverse for an output, and both ways on both sides for an inout,
///    a ref or a port without a direction;
///  * a primitive terminal drives the objects of its expression for an
///    output terminal, loads them for an input, both for an inout;
///  * a procedural assignment (`x = y;`, `x <= y;`), an assign, a force:
///    the statement drives its left-hand side and loads its right-hand side;
///  * the condition of an if, case (with the case item expressions), while,
///    do while, repeat, for, wait, return, an event control (`@(posedge clk)`),
///    the expression of an immediate assertion, the array of a foreach and the
///    arguments of a task or function call made as a statement load the
///    objects they read; the statement is the load.
/// An index (`a[i] = ...`) is a load of the statement, not a driver.
/// Granularity is the whole object: `assign b[0] = a;` drives b.  A
/// structure member or an interface signal (`s.f`, `intf.sig`) is recorded
/// on the first net or variable of the path (s, sig).  Drivers and loads are
/// local to the scope of the net: a port is the boundary, the net on the
/// other side of a port is not collapsed with this one.  vpiLocalDriver and
/// vpiLocalLoad are not filled.
#ifndef UHDM_DRIVERS_LOADS_H
#define UHDM_DRIVERS_LOADS_H

#include <uhdm/VpiListener.h>

#include <cstddef>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace UHDM {
class Serializer;

/// VpiListener that collects the drivers and loads of the nets and
/// variables of a design.  Walk the design with listenDesigns() (or
/// listenAny()), then call fill() to write them into the design.
class DriversLoads final : public VpiListener {
 public:
  explicit DriversLoads(Serializer* serializer);
  ~DriversLoads() override = default;

  /// Writes the drivers and loads collected by the walk into the nets and
  /// variables (call it after listenDesigns()).  A driver or load already in
  /// the relation is not added twice, so running the pass again is harmless.
  void fill();

  /// The drivers and loads found for `object` (a nets or a variables), in
  /// the order the walk found them; nullptr when it has none.
  struct Connections {
    std::vector<const any*> drivers;
    std::vector<const any*> loads;
  };
  const Connections* connections(const any* object) const;

  /// The number of (object, driver) and (object, load) pairs found.
  size_t driverCount() const { return driverCount_; }
  size_t loadCount() const { return loadCount_; }

 private:
  void enterCont_assign(const cont_assign* object, vpiHandle handle) override;
  void enterCont_assign_bit(const cont_assign_bit* object,
                            vpiHandle handle) override;
  void enterPort(const port* object, vpiHandle handle) override;
  void enterPort_bit(const port_bit* object, vpiHandle handle) override;
  void enterPrim_term(const prim_term* object, vpiHandle handle) override;
  void enterAssignment(const assignment* object, vpiHandle handle) override;
  void enterAssign_stmt(const assign_stmt* object, vpiHandle handle) override;
  void enterForce(const force* object, vpiHandle handle) override;
  void enterIf_stmt(const if_stmt* object, vpiHandle handle) override;
  void enterIf_else(const if_else* object, vpiHandle handle) override;
  void enterCase_stmt(const case_stmt* object, vpiHandle handle) override;
  void enterWhile_stmt(const while_stmt* object, vpiHandle handle) override;
  void enterDo_while(const do_while* object, vpiHandle handle) override;
  void enterRepeat(const repeat* object, vpiHandle handle) override;
  void enterFor_stmt(const for_stmt* object, vpiHandle handle) override;
  void enterForeach_stmt(const foreach_stmt* object, vpiHandle handle) override;
  void enterWait_stmt(const wait_stmt* object, vpiHandle handle) override;
  void enterReturn_stmt(const return_stmt* object, vpiHandle handle) override;
  void enterEvent_control(const event_control* object,
                          vpiHandle handle) override;
  void enterImmediate_assert(const immediate_assert* object,
                             vpiHandle handle) override;
  void enterImmediate_assume(const immediate_assume* object,
                             vpiHandle handle) override;
  void enterImmediate_cover(const immediate_cover* object,
                            vpiHandle handle) override;
  void enterFunc_call(const func_call* object, vpiHandle handle) override;
  void enterTask_call(const task_call* object, vpiHandle handle) override;
  void enterSys_func_call(const sys_func_call* object,
                          vpiHandle handle) override;
  void enterSys_task_call(const sys_task_call* object,
                          vpiHandle handle) override;
  void enterMethod_func_call(const method_func_call* object,
                             vpiHandle handle) override;
  void enterMethod_task_call(const method_task_call* object,
                             vpiHandle handle) override;

  // True the first time `object` is seen: the listener runs the class
  // callbacks each time an object is reached.
  bool firstVisit(const any* object);
  // A port or a port bit.
  void handlePort(const ports* object);
  // A call made as a statement (one inside an expression was walked with
  // that expression).
  void handleCall(const tf_call* object);
  // `expr` is written by `by`: its nets and variables are driven, its
  // indexes are read.
  void walkLhs(const any* expr, const any* by);
  // `expr` is read by `by`: its nets and variables are loaded.
  void walkRhs(const any* expr, const any* by);
  // `expr` is read and written by `by` (an inout).
  void walkBoth(const any* expr, const any* by);
  // The net or variable a reference resolves to; nullptr when it is
  // neither.
  static const any* target(const any* ref);
  void addDriver(const any* object, const any* by);
  void addLoad(const any* object, const any* by);
  Connections& entry(const any* object);

  struct PairHash {
    size_t operator()(const std::pair<const any*, const any*>& p) const {
      return std::hash<const void*>()(p.first) * 31 +
             std::hash<const void*>()(p.second);
    }
  };

  Serializer* serializer_ = nullptr;
  std::unordered_set<const any*> seen_;
  // The calls an expression walk already went through.
  std::unordered_set<const any*> callsInExpr_;
  // The nets and variables, in the order they were first found.
  std::vector<const any*> order_;
  std::unordered_map<const any*, Connections> connections_;
  std::unordered_set<std::pair<const any*, const any*>, PairHash> drivers_;
  std::unordered_set<std::pair<const any*, const any*>, PairHash> loads_;
  size_t driverCount_ = 0;
  size_t loadCount_ = 0;
};

}  // namespace UHDM

#endif
