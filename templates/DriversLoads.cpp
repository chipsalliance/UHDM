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

/*
 * File:   DriversLoads.cpp
 *
 * The vpiDriver / vpiLoad relations of nets and variables
 * (chipsalliance/UHDM#1101).  See DriversLoads.h for what is recorded.
 */

#include <uhdm/DriversLoads.h>
#include <uhdm/Serializer.h>
#include <uhdm/uhdm.h>

#include <functional>

namespace UHDM {

DriversLoads::DriversLoads(Serializer* serializer) : serializer_(serializer) {}

bool DriversLoads::firstVisit(const any* object) {
  return seen_.insert(object).second;
}

const any* DriversLoads::target(const any* ref) {
  const ref_obj* r = any_cast<const ref_obj*>(ref);
  if (r == nullptr) return nullptr;
  const any* actual = r->Actual_group();
  if (actual == nullptr) return nullptr;
  if (any_cast<const nets*>(actual) != nullptr ||
      any_cast<const variables*>(actual) != nullptr)
    return actual;
  return nullptr;
}

DriversLoads::Connections& DriversLoads::entry(const any* object) {
  auto [it, inserted] = connections_.try_emplace(object);
  if (inserted) order_.push_back(object);
  return it->second;
}

void DriversLoads::addDriver(const any* object, const any* by) {
  if (object == nullptr || by == nullptr) return;
  if (!drivers_.emplace(object, by).second) return;
  entry(object).drivers.push_back(by);
  ++driverCount_;
}

void DriversLoads::addLoad(const any* object, const any* by) {
  if (object == nullptr || by == nullptr) return;
  if (!loads_.emplace(object, by).second) return;
  entry(object).loads.push_back(by);
  ++loadCount_;
}

const DriversLoads::Connections* DriversLoads::connections(
    const any* object) const {
  auto it = connections_.find(object);
  return it == connections_.end() ? nullptr : &it->second;
}

// The indexes of a select are read, whichever side of the assignment it is
// on.
static void forEachIndex(const any* expr,
                         const std::function<void(const any*)>& read) {
  if (const bit_select* bs = any_cast<const bit_select*>(expr)) {
    read(bs->VpiIndex());
  } else if (const part_select* ps = any_cast<const part_select*>(expr)) {
    read(ps->Left_range());
    read(ps->Right_range());
  } else if (const indexed_part_select* ips =
                 any_cast<const indexed_part_select*>(expr)) {
    read(ips->Base_expr());
    read(ips->Width_expr());
  } else if (const var_select* vs = any_cast<const var_select*>(expr)) {
    if (vs->Exprs() != nullptr)
      for (const any* e : *vs->Exprs()) read(e);
  }
}

void DriversLoads::walkLhs(const any* expr, const any* by) {
  if (expr == nullptr) return;
  auto read = [this, by](const any* e) { walkRhs(e, by); };
  if (const hier_path* hp = any_cast<const hier_path*>(expr)) {
    // s.f, intf.sig, a[i].f: the first net or variable of the path is
    // written; every index of the path is read.
    bool driven = false;
    if (hp->Path_elems() != nullptr) {
      for (const any* elem : *hp->Path_elems()) {
        if (!driven) {
          if (const any* t = target(elem)) {
            addDriver(t, by);
            driven = true;
          }
        }
        forEachIndex(elem, read);
      }
    }
    return;
  }
  if (const ref_obj* r = any_cast<const ref_obj*>(expr)) {
    if (const any* t = target(r)) addDriver(t, by);
    forEachIndex(r, read);
    return;
  }
  if (const operation* op = any_cast<const operation*>(expr)) {
    // {a, b} = ..., '{a, b} = ...: each operand is written.
    if (op->Operands() != nullptr)
      for (const any* o : *op->Operands()) walkLhs(o, by);
    return;
  }
  // Anything else on a left-hand side (a constant on an output port, ...)
  // writes nothing, but may read.
  walkRhs(expr, by);
}

void DriversLoads::walkRhs(const any* expr, const any* by) {
  if (expr == nullptr) return;
  auto read = [this, by](const any* e) { walkRhs(e, by); };
  if (const hier_path* hp = any_cast<const hier_path*>(expr)) {
    bool loaded = false;
    if (hp->Path_elems() != nullptr) {
      for (const any* elem : *hp->Path_elems()) {
        if (!loaded) {
          if (const any* t = target(elem)) {
            addLoad(t, by);
            loaded = true;
          }
        }
        forEachIndex(elem, read);
      }
    }
    return;
  }
  if (const ref_obj* r = any_cast<const ref_obj*>(expr)) {
    if (const any* t = target(r)) addLoad(t, by);
    forEachIndex(r, read);
    return;
  }
  if (const operation* op = any_cast<const operation*>(expr)) {
    if (op->Operands() != nullptr)
      for (const any* o : *op->Operands()) walkRhs(o, by);
    return;
  }
  if (const tf_call* call = any_cast<const tf_call*>(expr)) {
    // A call inside an expression: its arguments are read by the statement
    // that holds the expression.
    callsInExpr_.insert(call);
    if (call->Tf_call_args() != nullptr)
      for (const any* a : *call->Tf_call_args()) walkRhs(a, by);
    if (const method_func_call* m = any_cast<const method_func_call*>(call))
      walkRhs(m->Prefix(), by);
    return;
  }
}

void DriversLoads::walkBoth(const any* expr, const any* by) {
  walkLhs(expr, by);
  walkRhs(expr, by);
}

// -- Continuous assignments

void DriversLoads::enterCont_assign(const cont_assign* object,
                                    vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkLhs(object->Lhs(), object);
  walkRhs(object->Rhs(), object);
}

void DriversLoads::enterCont_assign_bit(const cont_assign_bit* object,
                                        vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkLhs(object->Lhs(), object);
  walkRhs(object->Rhs(), object);
}

// -- Ports

void DriversLoads::handlePort(const ports* object) {
  if (!firstVisit(object)) return;
  switch (object->VpiDirection()) {
    case vpiInput:
      // Driven from outside: the port writes its low conn and reads its
      // high conn.
      walkLhs(object->Low_conn(), object);
      walkRhs(object->High_conn(), object);
      break;
    case vpiOutput:
      walkRhs(object->Low_conn(), object);
      walkLhs(object->High_conn(), object);
      break;
    default:
      // inout, ref, mixed or no direction: both ways on both sides.
      walkBoth(object->Low_conn(), object);
      walkBoth(object->High_conn(), object);
      break;
  }
}

void DriversLoads::enterPort(const port* object, vpiHandle handle) {
  handlePort(object);
}

void DriversLoads::enterPort_bit(const port_bit* object, vpiHandle handle) {
  handlePort(object);
}

// -- Primitive terminals

void DriversLoads::enterPrim_term(const prim_term* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  switch (object->VpiDirection()) {
    case vpiOutput:
      walkLhs(object->Expr(), object);
      break;
    case vpiInput:
      walkRhs(object->Expr(), object);
      break;
    default:
      walkBoth(object->Expr(), object);
      break;
  }
}

// -- Procedural statements

void DriversLoads::enterAssignment(const assignment* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkLhs(object->Lhs(), object);
  walkRhs(object->Rhs(), object);
  // a = @(posedge clk) b;
  if (const event_control* ec = object->Event_control())
    walkRhs(ec->VpiCondition(), object);
}

void DriversLoads::enterAssign_stmt(const assign_stmt* object,
                                    vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkLhs(object->Lhs(), object);
  walkRhs(object->Rhs(), object);
}

void DriversLoads::enterForce(const force* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkLhs(object->Lhs(), object);
  walkRhs(object->Rhs(), object);
}

void DriversLoads::enterIf_stmt(const if_stmt* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterIf_else(const if_else* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterCase_stmt(const case_stmt* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
  if (object->Case_items() != nullptr)
    for (const case_item* item : *object->Case_items())
      if (item->VpiExprs() != nullptr)
        for (const any* e : *item->VpiExprs()) walkRhs(e, object);
}

void DriversLoads::enterWhile_stmt(const while_stmt* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterDo_while(const do_while* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterRepeat(const repeat* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterFor_stmt(const for_stmt* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  // The init and step statements are assignments, walked on their own.
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterForeach_stmt(const foreach_stmt* object,
                                     vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->Variable(), object);
}

void DriversLoads::enterWait_stmt(const wait_stmt* object, vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterReturn_stmt(const return_stmt* object,
                                    vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterEvent_control(const event_control* object,
                                      vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->VpiCondition(), object);
}

void DriversLoads::enterImmediate_assert(const immediate_assert* object,
                                         vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->Expr(), object);
}

void DriversLoads::enterImmediate_assume(const immediate_assume* object,
                                         vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->Expr(), object);
}

void DriversLoads::enterImmediate_cover(const immediate_cover* object,
                                        vpiHandle handle) {
  if (!firstVisit(object)) return;
  walkRhs(object->Expr(), object);
}

void DriversLoads::handleCall(const tf_call* object) {
  // A call inside an expression was walked with the statement holding it;
  // the listener reaches it after that statement (enter callbacks run
  // parent first).
  if (callsInExpr_.count(object) != 0) return;
  if (!firstVisit(object)) return;
  // The arguments of a call made as a statement are read by the call.
  // Output and inout arguments are recorded as loads too: the direction is
  // the callee's, which the call does not carry.
  if (object->Tf_call_args() != nullptr)
    for (const any* a : *object->Tf_call_args()) walkRhs(a, object);
}

void DriversLoads::enterFunc_call(const func_call* object, vpiHandle handle) {
  handleCall(object);
}

void DriversLoads::enterTask_call(const task_call* object, vpiHandle handle) {
  handleCall(object);
}

void DriversLoads::enterSys_func_call(const sys_func_call* object,
                                      vpiHandle handle) {
  handleCall(object);
}

void DriversLoads::enterSys_task_call(const sys_task_call* object,
                                      vpiHandle handle) {
  handleCall(object);
}

void DriversLoads::enterMethod_func_call(const method_func_call* object,
                                         vpiHandle handle) {
  if (callsInExpr_.count(object) == 0 && seen_.count(object) == 0)
    walkRhs(object->Prefix(), object);
  handleCall(object);
}

void DriversLoads::enterMethod_task_call(const method_task_call* object,
                                         vpiHandle handle) {
  if (callsInExpr_.count(object) == 0 && seen_.count(object) == 0)
    walkRhs(object->Prefix(), object);
  handleCall(object);
}

// -- Post action: write the relations

// Appends `found` to `relation`, skipping what it already holds.
static VectorOfany* merge(Serializer* serializer, VectorOfany* relation,
                          const std::vector<const any*>& found) {
  VectorOfany* out = relation;
  std::unordered_set<const any*> present;
  if (out == nullptr) {
    out = serializer->MakeAnyVec();
  } else {
    present.insert(out->begin(), out->end());
  }
  out->reserve(out->size() + found.size());
  for (const any* o : found)
    if (present.insert(o).second) out->push_back(const_cast<any*>(o));
  return out;
}

void DriversLoads::fill() {
  for (const any* object : order_) {
    const Connections& c = connections_.at(object);
    if (nets* n = any_cast<nets*>(const_cast<any*>(object))) {
      if (!c.drivers.empty())
        n->Drivers(merge(serializer_, n->Drivers(), c.drivers));
      if (!c.loads.empty()) n->Loads(merge(serializer_, n->Loads(), c.loads));
    } else if (variables* v = any_cast<variables*>(const_cast<any*>(object))) {
      if (!c.drivers.empty())
        v->Variable_drivers(
            merge(serializer_, v->Variable_drivers(), c.drivers));
      if (!c.loads.empty())
        v->Variable_loads(merge(serializer_, v->Variable_loads(), c.loads));
    }
  }
}

}  // namespace UHDM
