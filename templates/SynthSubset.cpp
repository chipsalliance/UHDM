// -*- c++ -*-

/*

 Copyright 2019-2022 Alain Dargelas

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
 * File:   SynthSubset.cpp
 * Author: alaindargelas
 *
 * Created on Feb 16, 2022, 9:03 PM
 */
#include <string.h>
#include <uhdm/ElaboratorListener.h>
#include <uhdm/ExprEval.h>
#include <uhdm/Serializer.h>
#include <uhdm/SynthSubset.h>
#include <uhdm/clone_tree.h>
#include <uhdm/uhdm.h>
#include <uhdm/vpi_visitor.h>

#include <algorithm>

namespace UHDM {

SynthSubset::SynthSubset(Serializer* serializer,
                         std::set<const any*>& nonSynthesizableObjects,
                         design* des, bool reportErrors, bool /*allowFormal*/)
    : serializer_(serializer),
      nonSynthesizableObjects_(nonSynthesizableObjects),
      design_(des),
      reportErrors_(reportErrors) {
  constexpr std::string_view kDollar("$");
  for (auto s :
       {// "display",
        "write", "strobe", "monitor", "monitoron", "monitoroff", "displayb",
        "writeb", "strobeb", "monitorb", "displayo", "writeo", "strobeo",
        "monitoro", "displayh", "writeh", "strobeh", "monitorh", "fopen",
        "fclose", "frewind", "fflush", "fseek", "ftell", "fdisplay", "fwrite",
        "swrite", "fstrobe", "fmonitor", "fread", "fscanf", "fdisplayb",
        "fwriteb", "swriteb", "fstrobeb", "fmonitorb", "fdisplayo", "fwriteo",
        "swriteo", "fstrobeo", "fmonitoro", "fdisplayh", "fwriteh", "swriteh",
        "fstrobeh", "fmonitorh", "sscanf", "sdf_annotate", "sformat",
        // "cast",
        "assertkill", "assertoff", "asserton",
        // "bits",
        // "bitstoshortreal",
        "countones", "coverage_control", "coverage_merge", "coverage_save",
        // "dimensions",
        // "error",
        "exit",
        // "fatal",
        "fell", "get_coverage", "coverage_get", "coverage_get_max",
        // "high",
        //"increment",
        "info", "isunbounded", "isunknown",
        // "left",
        "load_coverage_db",
        // "low",
        "onehot", "past",
        // "readmemb",
        // "readmemh",
        //"right",
        "root", "rose", "sampled", "set_coverage_db_name",
        // "shortrealtobits",
        // "size",
        "stable",
        // "typename",
        // "typeof",
        "unit", "urandom", "srandom", "urandom_range", "set_randstate",
        "get_randstate", "dist_uniform", "dist_normal", "dist_exponential",
        "dist_poisson", "dist_chi_square", "dist_t", "dist_erlang",
        // "warning",
        // "writememb",
        // "writememh",
        "value$plusargs"}) {
    nonSynthSysCalls_.emplace(std::move(std::string(kDollar).append(s)));
  }
  // Display, severity and assertion system functions are kept.
  for (auto s : {"write", "writeb", "writeo", "writeh", "displayb", "displayo",
                 "displayh", "info", "past", "rose", "fell", "stable",
                 "sampled", "onehot", "isunknown", "countones"}) {
    nonSynthSysCalls_.erase(std::string(kDollar).append(s));
  }
}

void SynthSubset::report(std::ostream& out) {
  for (auto object : nonSynthesizableObjects_) {
    VisitedContainer visitedObjects;

    vpiHandle dh =
        object->GetSerializer()->MakeUhdmHandle(object->UhdmType(), object);

    visit_object(dh, out, true);
    vpi_release_handle(dh);
  }
}

void SynthSubset::reportError(const any* object) {
  const any* tmp = object;
  while (tmp && tmp->VpiFile().empty()) {
    tmp = tmp->VpiParent();
  }
  if (tmp) object = tmp;
  if (reportErrors_ && !reportedParent(object)) {
    if (!object->VpiFile().empty()) {
      // Name the construct when it has no name of its own.
      const std::string errMsg(object->VpiName().empty()
                                   ? UhdmName(object->UhdmType())
                                   : std::string(object->VpiName()));
      serializer_->GetErrorHandler()(ErrorType::UHDM_NON_SYNTHESIZABLE, errMsg,
                                     object, nullptr);
    }
  }
  mark(object);
}

void SynthSubset::leaveAny(const any* object, vpiHandle handle) {
  if (inVhdlDesignUnit(object)) {
    leaveVhdl(object);
    return;
  }
  // A subprogram an IEEE / STD package declares without a body (std.env's
  // GETENV, EPOCH, FILE_NAME, ...: the tool implements them) runs nothing
  // here, whatever its formals and result.  A design that calls one is
  // reported where it uses the result.
  if (inVhdlLibraryDeclaration(object)) return;
  // A protected type an IEEE / STD package declares (std.reflection's
  // mirrors): a declaration only.  A variable of it the design declares is
  // reported where it is.
  if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmclass_defn &&
      inVhdlLibraryUnit(object))
    return;
  switch (object->UhdmType()) {
    case UHDM_OBJECT_TYPE::uhdmfinal_stmt:
    case UHDM_OBJECT_TYPE::uhdmdelay_control:
    case UHDM_OBJECT_TYPE::uhdmdelay_term:
    case UHDM_OBJECT_TYPE::uhdmthread_obj:
    case UHDM_OBJECT_TYPE::uhdmwait_stmt:
    case UHDM_OBJECT_TYPE::uhdmwait_fork:
    case UHDM_OBJECT_TYPE::uhdmordered_wait:
    case UHDM_OBJECT_TYPE::uhdmdisable:
    case UHDM_OBJECT_TYPE::uhdmdisable_fork:
    case UHDM_OBJECT_TYPE::uhdmforce:
    case UHDM_OBJECT_TYPE::uhdmdeassign:
    case UHDM_OBJECT_TYPE::uhdmrelease:
    case UHDM_OBJECT_TYPE::uhdmsequence_inst:
    case UHDM_OBJECT_TYPE::uhdmseq_formal_decl:
    case UHDM_OBJECT_TYPE::uhdmsequence_decl:
    case UHDM_OBJECT_TYPE::uhdmprop_formal_decl:
    case UHDM_OBJECT_TYPE::uhdmproperty_inst:
    case UHDM_OBJECT_TYPE::uhdmproperty_spec:
    case UHDM_OBJECT_TYPE::uhdmproperty_decl:
    case UHDM_OBJECT_TYPE::uhdmclocked_property:
    case UHDM_OBJECT_TYPE::uhdmcase_property_item:
    case UHDM_OBJECT_TYPE::uhdmcase_property:
    case UHDM_OBJECT_TYPE::uhdmmulticlock_sequence_expr:
    case UHDM_OBJECT_TYPE::uhdmclocked_seq:
      break;  // Properties and sequences: assertions are kept.
    case UHDM_OBJECT_TYPE::uhdmreal_var:
    case UHDM_OBJECT_TYPE::uhdmtime_var:
    case UHDM_OBJECT_TYPE::uhdmchandle_var:
    case UHDM_OBJECT_TYPE::uhdmchecker_port:
    case UHDM_OBJECT_TYPE::uhdmchecker_inst_port:
    case UHDM_OBJECT_TYPE::uhdmswitch_tran:
    case UHDM_OBJECT_TYPE::uhdmudp:
    case UHDM_OBJECT_TYPE::uhdmmod_path:
    case UHDM_OBJECT_TYPE::uhdmtchk:
    case UHDM_OBJECT_TYPE::uhdmudp_defn:
    case UHDM_OBJECT_TYPE::uhdmtable_entry:
    case UHDM_OBJECT_TYPE::uhdmclocking_block:
    case UHDM_OBJECT_TYPE::uhdmclocking_io_decl:
    case UHDM_OBJECT_TYPE::uhdmprogram_array:
    case UHDM_OBJECT_TYPE::uhdmswitch_array:
    case UHDM_OBJECT_TYPE::uhdmudp_array:
    case UHDM_OBJECT_TYPE::uhdmtchk_term:
    case UHDM_OBJECT_TYPE::uhdmtime_net:
    case UHDM_OBJECT_TYPE::uhdmnamed_event:
    case UHDM_OBJECT_TYPE::uhdmvirtual_interface_var:
    case UHDM_OBJECT_TYPE::uhdmextends:
    case UHDM_OBJECT_TYPE::uhdmclass_defn:
    case UHDM_OBJECT_TYPE::uhdmclass_obj:
    case UHDM_OBJECT_TYPE::uhdmprogram:
    case UHDM_OBJECT_TYPE::uhdmchecker_decl:
    case UHDM_OBJECT_TYPE::uhdmchecker_inst:
    case UHDM_OBJECT_TYPE::uhdmshort_real_typespec:
    case UHDM_OBJECT_TYPE::uhdmreal_typespec:
    case UHDM_OBJECT_TYPE::uhdmtime_typespec:
    case UHDM_OBJECT_TYPE::uhdmchandle_typespec:
    case UHDM_OBJECT_TYPE::uhdmsequence_typespec:
    case UHDM_OBJECT_TYPE::uhdmproperty_typespec:
    case UHDM_OBJECT_TYPE::uhdmuser_systf:
    case UHDM_OBJECT_TYPE::uhdmmethod_func_call:
    case UHDM_OBJECT_TYPE::uhdmmethod_task_call:
    case UHDM_OBJECT_TYPE::uhdmconstraint_ordering:
    case UHDM_OBJECT_TYPE::uhdmconstraint:
    case UHDM_OBJECT_TYPE::uhdmdistribution:
    case UHDM_OBJECT_TYPE::uhdmdist_item:
    case UHDM_OBJECT_TYPE::uhdmimplication:
    case UHDM_OBJECT_TYPE::uhdmconstr_if:
    case UHDM_OBJECT_TYPE::uhdmconstr_if_else:
    case UHDM_OBJECT_TYPE::uhdmconstr_foreach:
    case UHDM_OBJECT_TYPE::uhdmsoft_disable:
    case UHDM_OBJECT_TYPE::uhdmfork_stmt:
    case UHDM_OBJECT_TYPE::uhdmnamed_fork:
    case UHDM_OBJECT_TYPE::uhdmevent_stmt:
    case UHDM_OBJECT_TYPE::uhdmevent_typespec:
      reportError(object);
      break;
    case UHDM_OBJECT_TYPE::uhdmexpect_stmt:
    case UHDM_OBJECT_TYPE::uhdmcover:
    case UHDM_OBJECT_TYPE::uhdmassume:
    case UHDM_OBJECT_TYPE::uhdmrestrict:
    case UHDM_OBJECT_TYPE::uhdmimmediate_assume:
    case UHDM_OBJECT_TYPE::uhdmimmediate_cover:
      break;  // Assertions are kept.
    default:
      break;
  }
}

void SynthSubset::leaveTask(const task* topobject, vpiHandle handle) {
  if (inVhdlDesignUnit(topobject)) return;  // leaveVhdl
  // Give specific error for non-synthesizable tasks
  std::function<void(const any*, const any*)> inst_visit =
      [&inst_visit, this](const any* stmt, const any* top) {
        UHDM_OBJECT_TYPE type = stmt->UhdmType();
        UHDM::VectorOfany* stmts = nullptr;
        if (type == UHDM_OBJECT_TYPE::uhdmbegin) {
          begin* b = (begin*)stmt;
          stmts = b->Stmts();
        } else if (type == UHDM_OBJECT_TYPE::uhdmnamed_begin) {
          named_begin* b = (named_begin*)stmt;
          stmts = b->Stmts();
        }
        if (stmts) {
          for (auto st : *stmts) {
            UHDM_OBJECT_TYPE sttype = st->UhdmType();
            switch (sttype) {
              case UHDM_OBJECT_TYPE::uhdmwait_stmt:
              case UHDM_OBJECT_TYPE::uhdmwait_fork:
              case UHDM_OBJECT_TYPE::uhdmordered_wait:
              case UHDM_OBJECT_TYPE::uhdmdisable:
              case UHDM_OBJECT_TYPE::uhdmdisable_fork:
              case UHDM_OBJECT_TYPE::uhdmforce:
              case UHDM_OBJECT_TYPE::uhdmdeassign:
              case UHDM_OBJECT_TYPE::uhdmrelease:
              case UHDM_OBJECT_TYPE::uhdmsoft_disable:
              case UHDM_OBJECT_TYPE::uhdmfork_stmt:
              case UHDM_OBJECT_TYPE::uhdmnamed_fork:
              case UHDM_OBJECT_TYPE::uhdmevent_stmt: {
                reportError(top);
                break;
              }
              default: {
              }
            }
            inst_visit(st, top);
          }
        }
      };

  if (const any* stmt = topobject->Stmt()) {
    inst_visit(stmt, topobject);
  }
}

void SynthSubset::leaveSys_task_call(const sys_task_call* object,
                                     vpiHandle handle) {
  if (inVhdlDesignUnit(object)) return;  // leaveVhdl
  const std::string_view name = object->VpiName();
  if (nonSynthSysCalls_.find(name) != nonSynthSysCalls_.end()) {
    reportError(object);
    scheduleRemoval(object);
  }
}

any* SynthSubset::makeRemovedStmt(const any* object) {
  begin* b = serializer_->MakeBegin();
  b->VpiParent(const_cast<any*>(object->VpiParent()));
  b->VpiFile(object->VpiFile());
  b->VpiLineNo(object->VpiLineNo());
  b->VpiColumnNo(object->VpiColumnNo());
  b->VpiEndLineNo(object->VpiEndLineNo());
  b->VpiEndColumnNo(object->VpiEndColumnNo());
  return b;
}

void SynthSubset::removeFromVector(VectorOfany* vec, const any* object) {
  VectorOfany::iterator itr = vec->begin();
  for (auto s : *vec) {
    if (s == object) {
      vec->erase(itr);
      break;
    }
    itr++;
  }
}

void SynthSubset::removeFromStmt(any* parent, const any* object) {
  if (parent->UhdmType() == uhdmfor_stmt) {
    for_stmt* st = (for_stmt*)parent;
    st->VpiStmt(makeRemovedStmt(object));
  } else if (parent->UhdmType() == uhdmif_stmt) {
    if_stmt* st = (if_stmt*)parent;
    st->VpiStmt(makeRemovedStmt(object));
  } else if (parent->UhdmType() == uhdmif_else) {
    if_else* st = (if_else*)parent;
    if (st->VpiStmt() && (st->VpiStmt() == object))
      st->VpiStmt(makeRemovedStmt(object));
    else if (st->VpiElseStmt() && (st->VpiElseStmt() == object))
      st->VpiElseStmt(makeRemovedStmt(object));
  } else if (parent->UhdmType() == uhdminitial) {
    initial* st = (initial*)parent;
    st->Stmt(makeRemovedStmt(object));
  }
}

// ---------------------------------------------------------------- VHDL

// True for an object of a VHDL design unit that is not one of the IEEE / STD
// libraries (their bodies are reached through calls, never synthesized).
bool SynthSubset::inVhdlDesignUnit(const any* object) {
  for (const any* p = object; p != nullptr; p = p->VpiParent()) {
    // any_cast, not dynamic_cast: this runs for every parent of every object
    // the walk leaves, and dynamic_cast compares type names.
    if (const instance* inst = any_cast<const instance*>(p)) {
      auto [it, inserted] = vhdlUnit_.emplace(inst, false);
      if (inserted) {
        std::string_view name = inst->VpiDefName();
        if (name.empty()) name = inst->VpiName();
        it->second = inst->VpiLanguage() == vpiVhdlLanguage &&
                     name.rfind("ieee@", 0) != 0 && name.rfind("std@", 0) != 0;
      }
      return it->second;
    }
    if (p->UhdmType() == uhdmdesign) return false;
  }
  return false;
}

// True for an object of one of the IEEE / STD libraries' VHDL units.
bool SynthSubset::inVhdlLibraryUnit(const any* object) {
  for (const any* p = object; p != nullptr; p = p->VpiParent()) {
    if (const instance* inst = any_cast<const instance*>(p))
      return inst->VpiLanguage() == vpiVhdlLanguage && !inVhdlDesignUnit(inst);
    if (p->UhdmType() == uhdmdesign) return false;
  }
  return false;
}

bool SynthSubset::inVhdlLibraryDeclaration(const any* object) {
  for (const any* p = object; p != nullptr; p = p->VpiParent()) {
    if (const task_func* tf = any_cast<const task_func*>(p))
      return tf->Stmt() == nullptr && inVhdlLibraryUnit(tf);
    if (any_cast<const instance*>(p) || p->UhdmType() == uhdmdesign)
      return false;
  }
  return false;
}

static bool isRealOrTimeTypespec(const any* object) {
  const expr* e = dynamic_cast<const expr*>(object);
  if (e == nullptr || e->Typespec() == nullptr) return false;
  const typespec* ts = e->Typespec()->Actual_typespec();
  if (ts == nullptr) return false;
  switch (ts->UhdmType()) {
    case uhdmreal_typespec:
    case uhdmshort_real_typespec:
    case uhdmtime_typespec:
      return true;
    default:
      return false;
  }
}

// The names an expression reads.
static void readNames(const any* e, std::set<std::string_view>& out) {
  if (e == nullptr) return;
  if (const ref_obj* r = any_cast<const ref_obj*>(e)) {
    out.insert(r->VpiName());
  } else if (const operation* op = any_cast<const operation*>(e)) {
    if (op->Operands())
      for (const any* o : *op->Operands()) readNames(o, out);
  } else if (const bit_select* b = any_cast<const bit_select*>(e)) {
    out.insert(b->VpiName());
  } else if (const part_select* ps = any_cast<const part_select*>(e)) {
    out.insert(ps->VpiName());
  } else if (const func_call* f = any_cast<const func_call*>(e)) {
    if (f->Tf_call_args())
      for (const any* a : *f->Tf_call_args()) readNames(a, out);
  }
}

// A port's net stays: the interface of the design unit is not ours to drop.
static bool isPortNet(const any* object) {
  const module_inst* m = any_cast<const module_inst*>(object->VpiParent());
  if (m == nullptr || m->Ports() == nullptr) return false;
  for (const port* p : *m->Ports())
    if (p->VpiName() == object->VpiName()) return true;
  return false;
}

void SynthSubset::leaveVhdl(const any* object) {
  switch (object->UhdmType()) {
    case uhdmmodule_inst:
    case uhdmgen_scope:
    case uhdmbegin:
    case uhdmnamed_begin:
    case uhdmtask:
    case uhdmfunction:
    case uhdmpackage:
      vhdlScopes_.push_back(object);
      return;
    case uhdmclass_var:    // a shared variable of a protected type
    case uhdmchandle_var:  // a file or an access (line) object
    case uhdmreal_var:
    case uhdmshort_real_var:
    case uhdmtime_var:
    case uhdmlogic_net:
    case uhdmlogic_var:
    case uhdmint_var:
    case uhdmstruct_var:
    case uhdmarray_var: {
      if (object->UhdmType() != uhdmchandle_var &&
          object->UhdmType() != uhdmclass_var &&
          object->UhdmType() != uhdmreal_var &&
          object->UhdmType() != uhdmshort_real_var &&
          object->UhdmType() != uhdmtime_var && !isRealOrTimeTypespec(object))
        return;
      // Only a declaration of a scope: not a port, a formal or a result.
      if (dynamic_cast<const scope*>(object->VpiParent()) == nullptr) return;
      if (isPortNet(object)) return;
      // A protected-type variable is dropped only when SHARED (declared by
      // an architecture, a block or a package).  A process or subprogram
      // variable of a protected type is an ordinary variable whose methods
      // are inlined, and synthesizes (GHDL builds it).
      if (object->UhdmType() == uhdmclass_var) {
        switch (object->VpiParent()->UhdmType()) {
          case uhdmbegin:
          case uhdmnamed_begin:
          case uhdmtask:
          case uhdmfunction:
          // A protected body's variable (VHDL-2019 also `private variable`)
          // is a member of the enclosing protected object: it is shared
          // only when that object is.
          case uhdmclass_defn:
            return;
          default:
            break;
        }
      }
      if (vhdlDecls_.insert(object).second) vhdlDeclOrder_.push_back(object);
      return;
    }
    // A select of a dropped object (a(b), ptr(0), w(3 downto 0)) is a
    // ref_obj too, and must take its statement with it like a plain name.
    case uhdmref_obj:
    case uhdmbit_select:
    case uhdmpart_select:
    case uhdmindexed_part_select:
    case uhdmvar_select:
      vhdlRefs_.push_back(static_cast<const ref_obj*>(object));
      return;
    case uhdmcont_assign: {
      // clk <= not clk after 5 ns: a delayed assignment reading its own
      // target is an oscillator, which synthesis cannot build.
      const cont_assign* ca = static_cast<const cont_assign*>(object);
      if (ca->Delay() == nullptr || ca->Lhs() == nullptr) return;
      std::set<std::string_view> lhs, rhs;
      readNames(ca->Lhs(), lhs);
      readNames(ca->Rhs(), rhs);
      for (std::string_view n : lhs) {
        if (rhs.count(n) == 0) continue;
        vhdlOscillators_.emplace_back(
            ca, "delayed self-assignment of " + std::string(n));
        return;
      }
      return;
    }
    case uhdmsys_func_call:
    case uhdmsys_task_call:
      if (nonSynthSysCalls_.find(object->VpiName()) != nonSynthSysCalls_.end())
        vhdlEvents_.emplace_back(object, std::string(object->VpiName()));
      return;
    case uhdmfunc_call:
      if (object->VpiName() == "now") vhdlEvents_.emplace_back(object, "now");
      if (const function* f = static_cast<const func_call*>(object)->Function())
        vhdlCalled_.push_back(f);
      return;
    case uhdmtask_call:
      if (const task* t = static_cast<const task_call*>(object)->Task())
        vhdlCalled_.push_back(t);
      return;
    case uhdmwait_stmt: {
      const wait_stmt* w = static_cast<const wait_stmt*>(object);
      const bool timed = w->Timeout() != nullptr;
      const bool forever =
          w->VpiCondition() == nullptr &&
          (w->Sensitivities() == nullptr || w->Sensitivities()->empty()) &&
          !timed;
      if (timed || forever)
        vhdlEvents_.emplace_back(object, timed ? "wait for" : "wait");
      return;
    }
    default:
      return;
  }
}

void SynthSubset::reportDropped(const any* object, const std::string& why) {
  if (!reportErrors_ || object->VpiFile().empty()) return;
  // A subprogram and the copy the elaborated model calls: one report.
  std::string key(object->VpiFile());
  key.append(":")
      .append(std::to_string(object->VpiLineNo()))
      .append(":")
      .append(std::to_string(object->VpiColumnNo()))
      .append(":")
      .append(why);
  if (!vhdlReported_.insert(std::move(key)).second) return;
  serializer_->GetErrorHandler()(ErrorType::UHDM_NON_SYNTHESIZABLE, why, object,
                                 nullptr);
}

// Drops the innermost statement (or concurrent assignment) holding object; a
// wait drops its whole process.
void SynthSubset::dropVhdlStmt(const any* object, const std::string& why) {
  const VhdlDrop d = vhdlDropTarget(object);
  switch (d.kind) {
    case VhdlDrop::Process:
      if (vhdlDroppedProcesses_.insert(d.target).second)
        reportDropped(d.target, "process with " + why);
      return;
    case VhdlDrop::Stmt:
      if (vhdlDroppedStmts_.insert(d.target).second)
        reportDropped(d.target, why);
      return;
    case VhdlDrop::Assign:
      if (vhdlDroppedAssigns_.insert(d.target).second)
        reportDropped(d.target, why);
      return;
    case VhdlDrop::None:
      return;
  }
}

// What dropVhdlStmt(object) removes: the process, statement or concurrent
// assignment holding object, or nothing.
SynthSubset::VhdlDrop SynthSubset::vhdlDropTarget(const any* object) {
  const bool isWait = object->UhdmType() == uhdmwait_stmt;
  const any* child = object;
  for (const any* p = object->VpiParent(); p != nullptr;
       child = p, p = p->VpiParent()) {
    switch (p->UhdmType()) {
      // A waveform element's delay, or a value after the first (whose value
      // IS the assignment's vpiRhs, parented by the assignment), or an
      // assignment's reject time: all simulation-only, and synthesis keeps
      // the assignment (`q <= d after t` with t a time object).
      case uhdmwaveform_elem:
        return {};
      case uhdmassignment:
        if (static_cast<const assignment*>(p)->Reject_time() == child)
          return {};
        continue;
      case uhdmalways:
        if (static_cast<const always*>(p)->Stmt() == child || isWait) {
          return {VhdlDrop::Process, p};
        }
        continue;
      case uhdmbegin:
      case uhdmnamed_begin: {
        if (isWait) continue;  // up to the process
        // A declaration's initial value (variable t : time := now): the
        // declaration is not a statement of the block.
        const VectorOfany* stmts =
            p->UhdmType() == uhdmbegin
                ? static_cast<const begin*>(p)->Stmts()
                : static_cast<const named_begin*>(p)->Stmts();
        if (stmts == nullptr ||
            std::find(stmts->begin(), stmts->end(), child) == stmts->end())
          return {};
        return {VhdlDrop::Stmt, child};
      }
      case uhdmif_stmt:
      case uhdmif_else:
      case uhdmcase_item:
      case uhdmfor_stmt:
      case uhdmforeach_stmt:
      case uhdmwhile_stmt:
      case uhdmdo_while:
      case uhdmrepeat:
      case uhdmforever_stmt:
      case uhdmtask:
      case uhdmfunction: {
        if (isWait && p->UhdmType() != uhdmtask &&
            p->UhdmType() != uhdmfunction)
          continue;
        const any* slot = nullptr;
        if (const if_else* ie = any_cast<const if_else*>(p)) {
          if (ie->VpiElseStmt() == child) slot = child;
          if (ie->VpiStmt() == child) slot = child;
        } else if (const if_stmt* is = any_cast<const if_stmt*>(p)) {
          if (is->VpiStmt() == child) slot = child;
        } else if (const case_item* ci = any_cast<const case_item*>(p)) {
          if (ci->Stmt() == child) slot = child;
        } else if (const task_func* tf = dynamic_cast<const task_func*>(p)) {
          if (tf->Stmt() == child) slot = child;
        } else if (const for_stmt* f = any_cast<const for_stmt*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        } else if (const foreach_stmt* f = any_cast<const foreach_stmt*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        } else if (const while_stmt* f = any_cast<const while_stmt*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        } else if (const do_while* f = any_cast<const do_while*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        } else if (const repeat* f = any_cast<const repeat*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        } else if (const forever_stmt* f = any_cast<const forever_stmt*>(p)) {
          if (f->VpiStmt() == child) slot = child;
        }
        if (slot == nullptr) continue;  // a condition: drop the statement
        return {VhdlDrop::Stmt, child};
      }
      case uhdmcont_assign:
        return {VhdlDrop::Assign, p};
      default:
        if (dynamic_cast<const instance*>(p) != nullptr ||
            p->UhdmType() == uhdmgen_scope)
          return {};  // a declaration's initial value, a parameter, ...
        continue;
    }
  }
  return {};
}

// True when a process a wait drops holds object.
bool SynthSubset::inDroppedProcess(const any* object) const {
  for (const any* p = object; p != nullptr; p = p->VpiParent())
    if (p->UhdmType() == uhdmalways) return vhdlDroppedProcesses_.count(p) != 0;
  return false;
}

template <typename T>
static void eraseDropped(std::vector<T*>* vec, const std::set<const any*>& s) {
  if (vec == nullptr) return;
  vec->erase(std::remove_if(vec->begin(), vec->end(),
                            [&s](T* o) { return s.count(o) != 0; }),
             vec->end());
}

// The object an assignment target names: the signal, port, formal or
// variable of `s`, `s(3)`, `s(3 downto 0)` or `s.f`.
static const any* targetRoot(const any* lhs) {
  while (lhs != nullptr) {
    if (const hier_path* h = any_cast<const hier_path*>(lhs)) {
      if (h->Path_elems() == nullptr || h->Path_elems()->empty())
        return nullptr;
      lhs = h->Path_elems()->front();
      continue;
    }
    if (const ref_obj* r = dynamic_cast<const ref_obj*>(lhs))
      return r->Actual_group() != nullptr ? r->Actual_group() : lhs;
    return nullptr;
  }
  return nullptr;
}

// True when r names the target of an assignment (s <= ..., s(3) <= ...,
// s.f <= ...), not a value it reads.
static bool isWriteRef(const ref_obj* r) {
  const any* c = r;
  const any* p = r->VpiParent();
  if (const hier_path* h = any_cast<const hier_path*>(p)) {
    if (h->Path_elems() == nullptr || h->Path_elems()->empty() ||
        h->Path_elems()->front() != r)
      return false;
    c = p;
    p = p->VpiParent();
  }
  if (const assignment* a = any_cast<const assignment*>(p))
    return a->Lhs() == c;
  if (const cont_assign* a = any_cast<const cont_assign*>(p))
    return a->Lhs() == c;
  return false;
}

// An object holding simulation-only state whatever its declaration: a
// file, or an access or protected object (a procedure's formal, a member).
static bool isSimOnlyObject(const any* object) {
  const ref_typespec* rt = nullptr;
  if (const io_decl* io = any_cast<const io_decl*>(object)) {
    if (io->VpiObjectClass() == vpiFileClass) return true;
    rt = io->Typespec();
  } else if (const expr* e = dynamic_cast<const expr*>(object)) {
    rt = e->Typespec();
  }
  const typespec* ts = rt != nullptr ? rt->Actual_typespec() : nullptr;
  if (ts == nullptr) return false;
  switch (ts->UhdmType()) {
    case uhdmaccess_typespec:
    case uhdmclass_typespec:
    case uhdmfile_typespec:
      return true;
    default:
      return false;
  }
}

namespace {
// What a VHDL statement writes: the targets of its signal (`<=`, never
// blocking) and variable assignments, the actuals of the out / inout formals
// of the procedures it calls, and a function's result.  A file, access or
// protected target is simulation-only state, not a write that matters.
class VhdlWrites final : public VpiListener {
 public:
  std::vector<std::pair<const any*, std::string>> writes;

 private:
  void add(const any* lhs, std::string_view what) {
    // An aggregate target, or the actual of an individual association
    // (`p(x(1 to 4) => a, x(0) => b)`): each element is a target of its own.
    if (const operation* op = any_cast<const operation*>(lhs)) {
      if (op->VpiOpType() == vpiAssignmentPatternOp &&
          op->Operands() != nullptr) {
        for (const any* o : *op->Operands()) {
          if (const tagged_pattern* tp = any_cast<const tagged_pattern*>(o))
            o = tp->Pattern();
          add(o, what);
        }
        return;
      }
    }
    std::string name;
    const any* l = lhs;
    if (const hier_path* h = any_cast<const hier_path*>(l)) {
      if (h->Path_elems() && !h->Path_elems()->empty())
        l = h->Path_elems()->front();
    }
    if (l != nullptr) name = l->VpiName();
    const any* root = targetRoot(lhs);
    if (root != nullptr && isSimOnlyObject(root)) return;
    writes.emplace_back(root, std::string(what) + name);
  }
  void leaveAssignment(const assignment* object, vpiHandle) override {
    if (object->Lhs() != nullptr)
      add(object->Lhs(), object->VpiBlocking() ? "variable " : "signal ");
  }
  void leaveCont_assign(const cont_assign* object, vpiHandle) override {
    if (object->Lhs() != nullptr) add(object->Lhs(), "signal ");
  }
  // A function's result: what its callers read.
  void leaveReturn_stmt(const return_stmt* object, vpiHandle) override {
    if (object->VpiCondition() == nullptr) return;
    for (const any* p = object->VpiParent(); p != nullptr; p = p->VpiParent()) {
      if (p->UhdmType() == uhdmfunction) {
        writes.emplace_back(
            nullptr, "the result of function " + std::string(p->VpiName()));
        return;
      }
    }
  }
  void leaveTask_call(const task_call* object, vpiHandle) override {
    const task* t = object->Task();
    if (t == nullptr || t->Io_decls() == nullptr) return;
    const VectorOfany* args = object->Tf_call_args();
    for (size_t i = 0; i < t->Io_decls()->size(); ++i) {
      const io_decl* io = t->Io_decls()->at(i);
      if (io->VpiDirection() != vpiOutput && io->VpiDirection() != vpiInout)
        continue;
      if (isSimOnlyObject(io)) continue;
      const char* what =
          io->VpiObjectClass() == vpiSignalClass ? "signal " : "variable ";
      if (args != nullptr && i < args->size())
        add(args->at(i), what);
      else
        writes.emplace_back(io, what + std::string(io->VpiName()));
    }
  }
};
}  // namespace

// The declarations and the statements that use them are known once the
// whole design has been listened to.
//
// A statement that writes a signal, a port, a variable or a function's
// result is never dropped: synthesis would leave its target undriven (or a
// signal later assigned from it) and say nothing.  It is kept, with the
// simulation-only objects it uses and every other statement using them, so
// that the consumer sees what the design computes and reports it (as the
// elaborated model, whose subprogram bodies are copies, always did).  Only a
// statement writing nothing but simulation-only state (an access, file,
// shared, real or time object that is dropped) is dropped.  The same holds
// for a statement using `now`, a non-synthesizable system call or a wait in
// a procedure, and, at the level of the process, for a process with a timed
// or bare wait and for an oscillator.
void SynthSubset::leaveDesign(const design* object, vpiHandle handle) {
  // The elaborated model calls copies of the subprograms, which no scope
  // lists: filter them as the definitions are.
  for (size_t i = 0; i < vhdlCalled_.size(); ++i) {
    const any* sub = vhdlCalled_[i];
    if (visited.find(sub) != visited.end() || !inVhdlDesignUnit(sub)) continue;
    vpiHandle h = serializer_->MakeUhdmHandle(sub->UhdmType(), sub);
    listenAny(h);
    vpi_release_handle(h);
  }
  for (const ref_obj* r : vhdlRefs_)
    if (r->Actual_group() == nullptr && r->VpiName() == "now")
      vhdlEvents_.emplace_back(r, "now");

  // What a statement, a process or a concurrent assignment writes.
  using Writes = std::vector<std::pair<const any*, std::string>>;
  std::map<const any*, Writes> writesOf;
  auto writes = [&](const any* t) -> const Writes& {
    auto [it, inserted] = writesOf.emplace(t, Writes{});
    if (inserted) {
      VhdlWrites finder;
      vpiHandle h = serializer_->MakeUhdmHandle(t->UhdmType(), t);
      finder.listenAny(h);
      vpi_release_handle(h);
      it->second = std::move(finder.writes);
    }
    return it->second;
  };

  // A process with a timed or bare wait, and an oscillator, are test bench
  // constructs: dropped, unless the design observes what they write (a port,
  // or a signal something kept reads).  Then dropping them would leave that
  // signal undriven: they are kept, for the consumer to report.  To a fixed
  // point: a kept process's reads are live too.
  std::map<const any*, std::string> procs;  // process or oscillator -> why
  std::vector<const any*> procOrder;
  for (const auto& [obj, why] : vhdlEvents_) {
    if (obj->UhdmType() != uhdmwait_stmt) continue;
    const VhdlDrop d = vhdlDropTarget(obj);
    if (d.kind != VhdlDrop::Process) continue;
    if (procs.emplace(d.target, why).second) procOrder.push_back(d.target);
  }
  for (const auto& [ca, why] : vhdlOscillators_)
    if (procs.emplace(ca, why).second) procOrder.push_back(ca);
  std::set<const any*> droppedProcs(procOrder.begin(), procOrder.end());
  std::map<const any*, std::string> keptProcs;
  auto inDropped = [&droppedProcs](const any* o) {
    for (const any* p = o; p != nullptr; p = p->VpiParent())
      if (droppedProcs.count(p)) return true;
    return false;
  };
  for (bool changed = !droppedProcs.empty(); changed;) {
    changed = false;
    std::set<const any*> liveReads;
    for (const ref_obj* r : vhdlRefs_) {
      const any* a = r->Actual_group();
      if (a == nullptr || isWriteRef(r) || inDropped(r)) continue;
      liveReads.insert(a);
    }
    for (const any* p : procOrder) {
      if (!droppedProcs.count(p)) continue;
      for (const auto& [target, name] : writes(p)) {
        const bool observed = target == nullptr || isPortNet(target) ||
                              any_cast<const io_decl*>(target) != nullptr ||
                              liveReads.count(target) != 0;
        if (!observed) continue;
        std::string driven = name;
        if (target != nullptr && isPortNet(target) &&
            driven.rfind("signal ", 0) == 0)
          driven.replace(0, 6, "port");
        keptProcs.emplace(p, driven);
        droppedProcs.erase(p);
        changed = true;
        break;
      }
    }
  }
  for (const any* p : procOrder) {
    const std::string& why = procs[p];
    const bool assign = p->UhdmType() == uhdmcont_assign;
    const std::string what = assign ? why : "process with " + why;
    auto k = keptProcs.find(p);
    if (k != keptProcs.end()) {
      reportDropped(p, what + ", kept: it drives " + k->second);
    } else if (assign) {
      if (vhdlDroppedAssigns_.insert(p).second) reportDropped(p, what);
    } else {
      if (vhdlDroppedProcesses_.insert(p).second) reportDropped(p, what);
    }
  }

  // Every statement a simulation-only object, `now`, a non-synthesizable
  // system call or a wait in a procedure would take with it.
  struct Use {
    std::set<const any*> decls;
    std::vector<std::pair<const any*, std::string>> events;
    bool kept = false;
  };
  std::map<const any*, Use> uses;
  std::vector<const any*> useOrder;
  auto use = [&](const any* object) -> Use* {
    const VhdlDrop d = vhdlDropTarget(object);
    if (d.kind == VhdlDrop::None || d.kind == VhdlDrop::Process ||
        inDroppedProcess(d.target))
      return nullptr;
    auto [it, inserted] = uses.emplace(d.target, Use{});
    if (inserted) useOrder.push_back(d.target);
    return &it->second;
  };
  for (const ref_obj* r : vhdlRefs_) {
    const any* a = r->Actual_group();
    if (a == nullptr || !vhdlDecls_.count(a)) continue;
    if (Use* u = use(r)) u->decls.insert(a);
  }
  for (const auto& [obj, why] : vhdlEvents_)
    if (Use* u = use(obj)) u->events.emplace_back(obj, why);
  // Keep the statements writing what stays (not itself a dropped object),
  // the objects they use, and every statement using those, to a fixed point.
  // The kept objects remember what they feed.
  std::map<const any*, std::string> keptDecls;
  std::map<const any*, std::string> keptUses;
  for (bool changed = true; changed;) {
    changed = false;
    for (const any* t : useOrder) {
      Use& u = uses[t];
      if (u.kept) continue;
      std::string signal;
      for (const auto& [target, name] : writes(t)) {
        if (target == nullptr || !vhdlDecls_.count(target) ||
            keptDecls.count(target)) {
          signal = name;
          break;
        }
      }
      if (signal.empty()) {
        for (const any* d : u.decls) {
          auto k = keptDecls.find(d);
          if (k != keptDecls.end()) {
            signal = k->second;
            break;
          }
        }
      }
      if (signal.empty()) continue;
      u.kept = true;
      changed = true;
      keptUses.emplace(t, signal);
      for (const any* d : u.decls) keptDecls.emplace(d, signal);
    }
  }
  for (const any* d : vhdlDeclOrder_) {
    if (!vhdlDeclsReported_.insert(d).second) continue;
    const char* what =
        d->UhdmType() == uhdmchandle_var ? "file or access object "
        : d->UhdmType() == uhdmclass_var ? "shared variable "
                                         : "real or time object ";
    auto k = keptDecls.find(d);
    if (k == keptDecls.end()) {
      reportDropped(d, what + std::string(d->VpiName()));
    } else {
      reportDropped(d, what + std::string(d->VpiName()) + ", kept: it drives " +
                           k->second);
    }
  }
  for (const auto& k : keptDecls) vhdlDecls_.erase(k.first);
  for (const ref_obj* r : vhdlRefs_) {
    if (const any* a = r->Actual_group())
      if (vhdlDecls_.count(a)) dropVhdlStmt(r, std::string(a->VpiName()));
  }
  for (const auto& [obj, why] : vhdlEvents_) {
    const VhdlDrop d = vhdlDropTarget(obj);
    if (d.kind == VhdlDrop::None || d.kind == VhdlDrop::Process ||
        inDroppedProcess(d.target))
      continue;
    auto k = keptUses.find(d.target);
    if (k == keptUses.end())
      dropVhdlStmt(obj, why);
    else
      reportDropped(obj, why + ", kept: it drives " + k->second);
  }
}

void SynthSubset::filterVhdl() {
  // A statement inside a dropped one is gone with it.
  for (const any* st : vhdlDroppedStmts_) {
    any* p = const_cast<any*>(st->VpiParent());
    if (p == nullptr) continue;
    switch (p->UhdmType()) {
      case uhdmbegin:
        eraseDropped(static_cast<begin*>(p)->Stmts(), vhdlDroppedStmts_);
        break;
      case uhdmnamed_begin:
        eraseDropped(static_cast<named_begin*>(p)->Stmts(), vhdlDroppedStmts_);
        break;
      default: {
        any* empty = makeRemovedStmt(st);
        if (if_else* ie = any_cast<if_else*>(p)) {
          if (ie->VpiStmt() == st) ie->VpiStmt(empty);
          if (ie->VpiElseStmt() == st) ie->VpiElseStmt(empty);
        } else if (if_stmt* is = any_cast<if_stmt*>(p)) {
          is->VpiStmt(empty);
        } else if (case_item* ci = any_cast<case_item*>(p)) {
          ci->Stmt(empty);
        } else if (task_func* tf = dynamic_cast<task_func*>(p)) {
          tf->Stmt(empty);
        } else if (for_stmt* f = any_cast<for_stmt*>(p)) {
          f->VpiStmt(empty);
        } else if (foreach_stmt* f = any_cast<foreach_stmt*>(p)) {
          f->VpiStmt(empty);
        } else if (while_stmt* f = any_cast<while_stmt*>(p)) {
          f->VpiStmt(empty);
        } else if (do_while* f = any_cast<do_while*>(p)) {
          f->VpiStmt(empty);
        } else if (repeat* f = any_cast<repeat*>(p)) {
          f->VpiStmt(empty);
        } else if (forever_stmt* f = any_cast<forever_stmt*>(p)) {
          f->VpiStmt(empty);
        }
        break;
      }
    }
  }
  // Processes, concurrent assignments and declarations, from every scope
  // that lists them (a definition and its instances may share one).
  for (const any* sc : vhdlScopes_) {
    if (module_inst* m = any_cast<module_inst*>(const_cast<any*>(sc))) {
      eraseDropped(m->Process(), vhdlDroppedProcesses_);
      eraseDropped(m->Cont_assigns(), vhdlDroppedAssigns_);
      eraseDropped(m->Nets(), vhdlDecls_);
      eraseDropped(m->Variables(), vhdlDecls_);
    } else if (gen_scope* g = any_cast<gen_scope*>(const_cast<any*>(sc))) {
      eraseDropped(g->Process(), vhdlDroppedProcesses_);
      eraseDropped(g->Cont_assigns(), vhdlDroppedAssigns_);
      eraseDropped(g->Nets(), vhdlDecls_);
      eraseDropped(g->Variables(), vhdlDecls_);
    } else if (scope* s = dynamic_cast<scope*>(const_cast<any*>(sc))) {
      eraseDropped(s->Variables(), vhdlDecls_);
    }
  }
}

void SynthSubset::filterNonSynthesizable() {
  filterVhdl();
  for (auto p : m_scheduledFilteredObjectsInVector) {
    removeFromVector(p.first, p.second);
  }
  for (auto p : m_scheduledFilteredObjectsInStmt) {
    removeFromStmt(p.first, p.second);
  }
}

void SynthSubset::scheduleRemoval(const any* object) {
  const any* parent = object->VpiParent();
  if (parent == nullptr) return;
  if (parent->UhdmType() == uhdmbegin) {
    begin* st = (begin*)parent;
    if (st->Stmts()) {
      m_scheduledFilteredObjectsInVector.emplace_back(st->Stmts(), object);
    }
  } else if (parent->UhdmType() == uhdmnamed_begin) {
    named_begin* st = (named_begin*)parent;
    if (st->Stmts()) {
      m_scheduledFilteredObjectsInVector.emplace_back(st->Stmts(), object);
    }
  } else if (parent->UhdmType() == uhdmfor_stmt) {
    for_stmt* st = (for_stmt*)parent;
    if (st->VpiStmt() == object) {
      m_scheduledFilteredObjectsInStmt.emplace_back(st, object);
    }
  } else if (parent->UhdmType() == uhdmif_stmt) {
    if_stmt* st = (if_stmt*)parent;
    if (st->VpiStmt() == object) {
      m_scheduledFilteredObjectsInStmt.emplace_back(st, object);
    }
  } else if (parent->UhdmType() == uhdmif_else) {
    if_else* st = (if_else*)parent;
    if (st->VpiStmt() == object || st->VpiElseStmt() == object) {
      m_scheduledFilteredObjectsInStmt.emplace_back(st, object);
    }
  } else if (parent->UhdmType() == uhdminitial) {
    initial* st = (initial*)parent;
    if (st->Stmt() == object) {
      m_scheduledFilteredObjectsInStmt.emplace_back(st, object);
    }
  }
}

void SynthSubset::leaveSys_func_call(const sys_func_call* object,
                                     vpiHandle handle) {
  if (inVhdlDesignUnit(object)) return;  // leaveVhdl
  const std::string_view name = object->VpiName();
  if (nonSynthSysCalls_.find(name) != nonSynthSysCalls_.end()) {
    reportError(object);
    scheduleRemoval(object);
  }
}

void SynthSubset::leaveClass_typespec(const class_typespec* object,
                                      vpiHandle handle) {
  // A VHDL protected type: its shared variables are dropped (leaveVhdl).
  if (inVhdlDesignUnit(object) || inVhdlLibraryUnit(object)) return;
  if (const any* def = object->Class_defn())
    reportError(def);
  else
    reportError(object);
}

void SynthSubset::leaveClass_var(const class_var* object, vpiHandle handle) {
  if (inVhdlDesignUnit(object)) return;  // leaveVhdl
  if (const ref_typespec* rt = object->Typespec()) {
    if (const class_typespec* spec = rt->Actual_typespec<class_typespec>()) {
      if (const class_defn* def = spec->Class_defn()) {
        if (reportedParent(def)) {
          mark(object);
          return;
        }
      }
    }
  }
  reportError(object);
}

void SynthSubset::mark(const any* object) {
  nonSynthesizableObjects_.insert(object);
}

bool SynthSubset::reportedParent(const any* object) {
  if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmpackage) {
    if (object->VpiName() == "builtin") return true;
  } else if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmclass_defn) {
    if (object->VpiName() == "work@semaphore" ||
        object->VpiName() == "work@process" ||
        object->VpiName() == "work@mailbox")
      return true;
  }
  if (nonSynthesizableObjects_.find(object) != nonSynthesizableObjects_.end()) {
    return true;
  }
  if (const any* parent = object->VpiParent()) {
    return reportedParent(parent);
  }
  return false;
}

}  // namespace UHDM
