// -*- c++ -*-

/*

 Copyright 2019-2020 Alain Dargelas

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
 * File:   ElaboratorListener.h
 * Author: alaindargelas
 *
 * Created on May 6, 2020, 10:03 PM
 */

#include <uhdm/ElaboratorListener.h>
#include <uhdm/clone_tree.h>
#include <uhdm/uhdm.h>

#include <iostream>

namespace UHDM {
static void propagateParamAssign(param_assign* pass, const any* target) {
  UHDM_OBJECT_TYPE targetType = target->UhdmType();
  Serializer& s = *pass->GetSerializer();
  switch (targetType) {
    case UHDM_OBJECT_TYPE::uhdmclass_defn: {
      class_defn* defn = (class_defn*)target;
      const any* lhs = pass->Lhs();
      const std::string_view name = lhs->VpiName();
      if (VectorOfany* params = defn->Parameters()) {
        for (any* param : *params) {
          if (param->VpiName() == name) {
            VectorOfparam_assign* passigns = defn->Param_assigns();
            if (passigns == nullptr) {
              defn->Param_assigns(s.MakeParam_assignVec());
              passigns = defn->Param_assigns();
            }
            param_assign* pa = s.MakeParam_assign();
            pa->VpiParent(defn);
            pa->Lhs(param);
            pa->Rhs((any*)pass->Rhs());
            passigns->push_back(pa);
          }
        }
      }
      if (const UHDM::extends* ext = defn->Extends()) {
        if (const ref_typespec* rt = ext->Class_typespec()) {
          propagateParamAssign(pass, rt->Actual_typespec<class_typespec>());
        }
      }
      if (const auto vars = defn->Variables()) {
        for (auto var : *vars) {
          propagateParamAssign(pass, var);
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmclass_var: {
      class_var* var = (class_var*)target;
      if (const ref_typespec* rt = var->Typespec()) {
        propagateParamAssign(pass, rt->Actual_typespec());
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmclass_typespec: {
      class_typespec* defn = (class_typespec*)target;
      const any* lhs = pass->Lhs();
      const std::string_view name = lhs->VpiName();
      if (VectorOfany* params = defn->Parameters()) {
        for (any* param : *params) {
          if (param->VpiName() == name) {
            VectorOfparam_assign* passigns = defn->Param_assigns();
            if (passigns == nullptr) {
              defn->Param_assigns(s.MakeParam_assignVec());
              passigns = defn->Param_assigns();
            }
            param_assign* pa = s.MakeParam_assign();
            pa->VpiParent(defn);
            pa->Lhs(param);
            pa->Rhs((any*)pass->Rhs());
            passigns->push_back(pa);
          }
        }
      }
      if (const class_defn* def = defn->Class_defn()) {
        propagateParamAssign(pass, def);
      }
      break;
    }
    default:
      break;
  }
}

void ElaboratorListener::enterVariables(const variables* object,
                                        vpiHandle handle) {
  if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmclass_var) {
    if (!inHierarchy_)
      return;  // Only do class var propagation while in elaboration
    const class_var* cv = (class_var*)object;
    class_var* const rw_cv = (class_var*)cv;
    if (const ref_typespec* tps = cv->Typespec()) {
      ref_typespec* ctps = tps->DeepClone(rw_cv, context_);
      rw_cv->Typespec(ctps);
      if (const class_typespec* cctps =
              ctps->Actual_typespec<class_typespec>()) {
        if (VectorOfparam_assign* params = cctps->Param_assigns()) {
          for (param_assign* pass : *params) {
            propagateParamAssign(pass, cctps->Class_defn());
          }
        }
      }
    }
  }
}

void ElaboratorListener::enterAny(const any* object, vpiHandle handle) {
  if (const variables* const var = any_cast<const variables*>(object)) {
    enterVariables(var, handle);
  }
}

void ElaboratorListener::leaveDesign(const design* object, vpiHandle handle) {
  const_cast<design*>(object)->VpiElaborated(true);
}

static std::string_view ltrim_until(std::string_view str, char c) {
  auto it = str.find(c);
  if (it != std::string_view::npos) str.remove_prefix(it + 1);
  return str;
}

void ElaboratorListener::enterModule_inst(const module_inst* object,
                                          vpiHandle handle) {
  bool topLevelModule = object->VpiTopModule();
  const std::string_view instName = object->VpiName();
  const std::string_view defName = object->VpiDefName();
  bool flatModule =
      instName.empty() && ((object->VpiParent() == 0) ||
                           ((object->VpiParent() != 0) &&
                            (object->VpiParent()->VpiType() != vpiModule)));
  // false when it is a module in a hierachy tree
  if (debug_)
    std::cout << "Module: " << defName << " (" << instName
              << ") Flat:" << flatModule << ", Top:" << topLevelModule
              << std::endl;

  if (flatModule) {
    // Flat list of module (unelaborated)
    flatComponentMap_.emplace(object->VpiDefName(), object);
  } else {
    // Hierachical module list (elaborated)
    inHierarchy_ = true;

    // Collect instance elaborated nets
    ComponentMap netMap;
    if (object->Nets()) {
      for (net* net : *object->Nets()) {
        if (!net->VpiName().empty()) {
          netMap.emplace(net->VpiName(), net);
        }
      }
    }

    if (object->Variables()) {
      for (variables* var : *object->Variables()) {
        if (!var->VpiName().empty()) {
          netMap.emplace(var->VpiName(), var);
        }
        if (var->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
          enum_var* evar = (enum_var*)var;
          if (const ref_typespec* rt = evar->Typespec()) {
            if (const enum_typespec* etps =
                    rt->Actual_typespec<enum_typespec>()) {
              for (auto c : *etps->Enum_consts()) {
                if (!c->VpiName().empty()) {
                  netMap.emplace(c->VpiName(), c);
                }
              }
            }
          }
        }
      }
    }

    if (object->Interfaces()) {
      for (interface_inst* inter : *object->Interfaces()) {
        if (!inter->VpiName().empty()) {
          netMap.emplace(inter->VpiName(), inter);
        }
      }
    }
    if (object->Interface_arrays()) {
      for (interface_array* inter : *object->Interface_arrays()) {
        if (VectorOfinstance* instances = inter->Instances()) {
          for (instance* interf : *instances) {
            if (!interf->VpiName().empty()) {
              netMap.emplace(interf->VpiName(), interf);
            }
          }
        }
      }
    }

    if (object->Ports()) {
      for (port* port : *object->Ports()) {
        if (const ref_obj* low = port->Low_conn<ref_obj>()) {
          if (const modport* actual = low->Actual_group<modport>()) {
            // If the interface of the modport is not yet in the map
            if (!port->VpiName().empty()) {
              netMap.emplace(port->VpiName(), actual);
            }
          }
        }
      }
    }
    if (object->Array_nets()) {
      for (array_net* net : *object->Array_nets()) {
        if (!net->VpiName().empty()) {
          netMap.emplace(net->VpiName(), net);
        }
      }
    }

    if (object->Named_events()) {
      for (named_event* var : *object->Named_events()) {
        if (!var->VpiName().empty()) {
          netMap.emplace(var->VpiName(), var);
        }
      }
    }

    // Collect instance parameters, defparams
    ComponentMap paramMap;
    if (muteErrors_ == true) {
      // In final hier_path binding we need the formal parameter, not the actual
      if (object->Param_assigns()) {
        for (param_assign* passign : *object->Param_assigns()) {
          if (!passign->Lhs()->VpiName().empty()) {
            paramMap.emplace(passign->Lhs()->VpiName(), passign->Rhs());
          }
        }
      }
    }
    if (object->Parameters()) {
      for (any* param : *object->Parameters()) {
        ComponentMap::iterator itr = paramMap.find(param->VpiName());
        if ((itr != paramMap.end()) && ((*itr).second == nullptr)) {
          paramMap.erase(itr);
        }
        if (!param->VpiName().empty()) {
          paramMap.emplace(param->VpiName(), param);
        }
      }
    }
    if (object->Def_params()) {
      for (def_param* param : *object->Def_params()) {
        if (!param->VpiName().empty()) {
          paramMap.emplace(param->VpiName(), param);
        }
      }
    }

    if (object->Typespecs()) {
      for (typespec* tps : *object->Typespecs()) {
        if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
          enum_typespec* etps = (enum_typespec*)tps;
          for (auto c : *etps->Enum_consts()) {
            if (!c->VpiName().empty()) {
              paramMap.emplace(c->VpiName(), c);
            }
          }
        }
      }
    }
    if (object->Ports()) {
      for (ports* port : *object->Ports()) {
        if (const ref_obj* low = port->Low_conn<ref_obj>()) {
          if (const interface_inst* actual =
                  low->Actual_group<interface_inst>()) {
            if (!port->VpiName().empty()) {
              netMap.emplace(port->VpiName(), actual);
            }
          }
        }
      }
    }

    // Collect func and task declaration
    ComponentMap funcMap;
    if (object->Task_funcs()) {
      for (task_func* var : *object->Task_funcs()) {
        if (!var->VpiName().empty()) {
          funcMap.emplace(var->VpiName(), var);
        }
      }
    }

    ComponentMap modMap;

    // Check if Module instance has a definition, collect enums
    ComponentMap::iterator itrDef = flatComponentMap_.find(defName);
    if (itrDef != flatComponentMap_.end()) {
      const BaseClass* comp = (*itrDef).second;
      int32_t compType = comp->VpiType();
      switch (compType) {
        case vpiModule: {
          module_inst* defMod = (module_inst*)comp;
          if (defMod->Typespecs()) {
            for (typespec* tps : *defMod->Typespecs()) {
              if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
                enum_typespec* etps = (enum_typespec*)tps;
                for (enum_const* econst : *etps->Enum_consts()) {
                  if (!econst->VpiName().empty()) {
                    paramMap.emplace(econst->VpiName(), econst);
                  }
                }
              }
            }
          }
        }
      }
    }

    // Collect gen_scope
    if (object->Gen_scope_arrays()) {
      for (gen_scope_array* gsa : *object->Gen_scope_arrays()) {
        if (!gsa->VpiName().empty()) {
          for (gen_scope* gs : *gsa->Gen_scopes()) {
            netMap.emplace(gsa->VpiName(), gs);
          }
        }
      }
    }

    // Module itself
    std::string_view modName = ltrim_until(object->VpiName(), '@');
    if (!modName.empty()) {
      modMap.emplace(modName, object);  // instance
    }
    modName = ltrim_until(object->VpiDefName(), '@');
    if (!modName.empty()) {
      modMap.emplace(modName, object);  // definition
    }

    if (object->Modules()) {
      for (module_inst* mod : *object->Modules()) {
        if (!mod->VpiName().empty()) {
          modMap.emplace(mod->VpiName(), mod);
        }
      }
    }

    if (object->Module_arrays()) {
      for (module_array* mod : *object->Module_arrays()) {
        if (!mod->VpiName().empty()) {
          modMap.emplace(mod->VpiName(), mod);
        }
      }
    }

    if (const clocking_block* block = object->Default_clocking()) {
      if (!block->VpiName().empty()) {
        modMap.emplace(block->VpiName(), block);
      }
    }

    if (const clocking_block* block = object->Global_clocking()) {
      if (!block->VpiName().empty()) {
        modMap.emplace(block->VpiName(), block);
      }
    }

    if (object->Clocking_blocks()) {
      for (clocking_block* block : *object->Clocking_blocks()) {
        if (!block->VpiName().empty()) {
          modMap.emplace(block->VpiName(), block);
        }
      }
    }

    // Push instance context on the stack
    instStack_.emplace_back(object, netMap, paramMap, funcMap, modMap);
  }
  if (muteErrors_ == false) {
    elabModule_inst(object, handle);
  }
}

void ElaboratorListener::elabModule_inst(const module_inst* object,
                                         vpiHandle handle) {
  module_inst* inst = const_cast<module_inst*>(object);
  bool topLevelModule = object->VpiTopModule();
  const std::string_view instName = object->VpiName();
  const std::string_view defName = object->VpiDefName();
  bool flatModule =
      instName.empty() && ((object->VpiParent() == 0) ||
                           ((object->VpiParent() != 0) &&
                            (object->VpiParent()->VpiType() != vpiModule)));
  // false when it is a module in a hierachy tree
  if (debug_)
    std::cout << "Module: " << defName << " (" << instName
              << ") Flat:" << flatModule << ", Top:" << topLevelModule
              << std::endl;

  if (flatModule) {
    // Flat list of module (unelaborated)
    flatComponentMap_.emplace(object->VpiDefName(), object);
  } else {
    // Do not elab modules used in hier_path base, that creates a loop
    if (inCallstackOfType(uhdmhier_path)) {
      return;
    }
    if (!clone_) return;
    // Hierachical module list (elaborated)
    inHierarchy_ = true;
    ComponentMap::iterator itrDef = flatComponentMap_.find(defName);
    // Check if Module instance has a definition
    if (itrDef != flatComponentMap_.end()) {
      const BaseClass* comp = (*itrDef).second;
      if (comp->VpiType() != vpiModule) return;
      module_inst* defMod = (module_inst*)comp;
<MODULE_ELABORATOR_LISTENER>
    }
  }
}

void ElaboratorListener::leaveModule_inst(const module_inst* object,
                                          vpiHandle handle) {
  bindScheduledTaskFunc();
  if (inHierarchy_ && !instStack_.empty() &&
      (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
    if (instStack_.empty()) {
      inHierarchy_ = false;
    }
  }
}

void ElaboratorListener::enterPackage(const package* object, vpiHandle handle) {
  ComponentMap netMap;

  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        netMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        netMap.emplace(var->VpiName(), var);
      }
      if (var->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
        enum_var* evar = (enum_var*)var;
        if (const ref_typespec* rt = evar->Typespec()) {
          if (const enum_typespec* etps =
                  rt->Actual_typespec<enum_typespec>()) {
            for (auto c : *etps->Enum_consts()) {
              if (!c->VpiName().empty()) {
                netMap.emplace(c->VpiName(), c);
              }
            }
          }
        }
      }
    }
  }

  if (object->Named_events()) {
    for (named_event* var : *object->Named_events()) {
      if (!var->VpiName().empty()) {
        netMap.emplace(var->VpiName(), var);
      }
    }
  }
  // A package declares variables only, but Surelog models an all-logic packed
  // struct variable (`st s;`) as a NET, so collect those too: a package task
  // writing `s.v` left `s` unbound (ivtest sv_wildcard_import1/6).
  if (object->Nets()) {
    for (nets* n : *object->Nets()) {
      if (!n->VpiName().empty()) netMap.emplace(n->VpiName(), n);
    }
  }

  // Collect instance parameters, defparams
  ComponentMap paramMap;
  if (object->Parameters()) {
    for (any* param : *object->Parameters()) {
      if (!param->VpiName().empty()) {
        paramMap.emplace(param->VpiName(), param);
      }
    }
  }

  // Collect func and task declaration
  ComponentMap funcMap;
  ComponentMap modMap;
  // Push instance context on the stack
  instStack_.emplace_back(object, netMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leavePackage(const package* object, vpiHandle handle) {
  if (clone_) {
    if (auto vec = object->Task_funcs()) {
      auto clone_vec = serializer_->MakeTask_funcVec();
      ((package*)object)->Task_funcs(clone_vec);
      for (auto obj : *vec) {
        enterTask_func(obj, nullptr);
        auto* tf = obj->DeepClone((package*)object, context_);
        if (!tf->VpiName().empty()) {
          ComponentMap& funcMap =
              std::get<3>(instStack_.at(instStack_.size() - 2));
          auto it = funcMap.find(tf->VpiName());
          if (it != funcMap.end()) funcMap.erase(it);
          funcMap.emplace(tf->VpiName(), tf);
        }
        leaveTask_func(obj, nullptr);
        tf->VpiParent((package*)object);
        clone_vec->push_back(tf);
        // Remember it (keyed by the original and by itself) so instances
        // that import it can share it -- see sharePackageTaskFuncs().
        packageTaskFuncClones_[obj] = tf;
        packageTaskFuncClones_[tf] = tf;
      }
    }
  }
  bindScheduledTaskFunc();
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterClass_defn(const class_defn* object,
                                         vpiHandle handle) {
  ComponentMap varMap;
  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;

  const class_defn* defn = object;
  while (defn != nullptr) {
    // Collect instance elaborated nets
    if (defn->Variables()) {
      for (variables* var : *defn->Variables()) {
        if (!var->VpiName().empty()) {
          varMap.emplace(var->VpiName(), var);
        }
        if (var->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
          enum_var* evar = (enum_var*)var;
          if (const ref_typespec* rt = evar->Typespec()) {
            if (const enum_typespec* etps = rt->Actual_typespec<enum_typespec>()) {
              for (auto c : *etps->Enum_consts()) {
                if (!c->VpiName().empty()) {
                  varMap.emplace(c->VpiName(), c);
                }
              }
            }
          }
        }
      }
    }

    if (defn->Named_events()) {
      for (named_event* var : *defn->Named_events()) {
        if (!var->VpiName().empty()) {
          varMap.emplace(var->VpiName(), var);
        }
      }
    }

    // Collect instance parameters, defparams
    if (defn->Parameters()) {
      for (any* param : *defn->Parameters()) {
        if (!param->VpiName().empty()) {
          paramMap.emplace(param->VpiName(), param);
        }
      }
    }

    // Collect func and task declaration
    if (defn->Task_funcs()) {
      for (task_func* tf : *defn->Task_funcs()) {
        if (funcMap.find(tf->VpiName()) == funcMap.end()) {
          if (!tf->VpiName().empty()) {
            // Bind to overriden function in sub-class
            funcMap.emplace(tf->VpiName(), tf);
          }
        }
      }
    }

    const class_defn* base_defn = nullptr;
    if (const extends* ext = defn->Extends()) {
      if (const ref_typespec* rt = ext->Class_typespec()) {
        if (const class_typespec* ctps =
                rt->Actual_typespec<class_typespec>()) {
          base_defn = ctps->Class_defn();
        }
      }
    }
    defn = base_defn;
  }

  // Push class defn context on the stack
  // Class context is going to be pushed in case of:
  //   - imbricated classes
  //   - inheriting classes (Through the extends relation)
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
  if (muteErrors_ == false) {
    elabClass_defn(object, handle);
  }
}

void ElaboratorListener::elabClass_defn(const class_defn* object,
                                        vpiHandle handle) {
  if (!clone_) return;
  class_defn* cl = (class_defn*)object;
<CLASS_ELABORATOR_LISTENER>
}

// Whether `a` and `b` are the same declaration: one may be the other's
// elaborated clone.
static bool sameDeclaration(const any* a, const any* b) {
  return a->VpiName() == b->VpiName() && a->VpiFile() == b->VpiFile() &&
         a->VpiLineNo() == b->VpiLineNo() &&
         a->VpiColumnNo() == b->VpiColumnNo();
}

// Whether `a` and `b` have the same full name, both set.  The stored names
// only: VpiFullName() computes and keeps one when none is set, which made a
// clone keep its definition's name (work@Example.flip, not
// work@top.e2.flip).
static bool sameFullName(const scope* a, const scope* b) {
  const SymbolId id = a->VpiFullNameSymbolId();
  return static_cast<bool>(id) && id == b->VpiFullNameSymbolId();
}

// The subprogram a call of a VHDL unit, bound to `orig` before elaboration,
// designates among the declarations of that name: `found`, the one the
// lookup by name returned, when it is `orig` or its clone; else the clone
// of `orig` declared next to `found`; else `orig` itself.  VHDL overloads
// subprograms (LRM 4.5.2) and the builder resolved the call to its overload;
// rebinding it by name picked whichever overload the lookup met.  VUnit's
// get_logger(id) calls the nested get_logger(lineage, parent), which calls
// itself on a shorter lineage: both were rebound to get_logger(name,
// parent), and the evaluation of those calls never ended.  A method call
// too: `c2.get` in the body of a protected type's own `get` (an alias of
// the method of a private variable) was rebound to the enclosing `get`,
// a call of itself.  One declaration in a for generate declares one
// subprogram per iteration (`g : for i in 0 to 3 generate function f is new
// affine generic map (M => i + 1)`), all of one name and place: the one of
// the call's own iteration, `u.g[1].f`, has its full name, and the lookup
// by name met `u.g[0].f` first (#4816).
template <typename T>
static T* sameOverload(T* found, T* orig) {
  if (found == nullptr || orig == nullptr || found == orig) return found;
  const bool same = sameDeclaration(found, orig);
  if (same && sameFullName(found, orig)) return found;
  const instance* unit = nullptr;
  for (const any* p = orig->VpiParent(); p != nullptr; p = p->VpiParent()) {
    if ((unit = any_cast<const instance*>(p)) != nullptr) break;
  }
  if (unit == nullptr || unit->VpiLanguage() != vpiVhdlLanguage) return found;
  const instance* scope = any_cast<const instance*>(found->VpiParent());
  if (scope != nullptr && scope->Task_funcs() && orig->VpiFullNameSymbolId()) {
    for (task_func* tf : *scope->Task_funcs()) {
      if (T* t = any_cast<T*>(tf)) {
        if (sameDeclaration(t, orig) && sameFullName(t, orig)) return t;
      }
    }
  }
  if (same) return found;
  if (scope != nullptr && scope->Task_funcs()) {
    for (task_func* tf : *scope->Task_funcs()) {
      if (T* t = any_cast<T*>(tf)) {
        if (sameDeclaration(t, orig)) return t;
      }
    }
  }
  return orig;
}

void ElaboratorListener::bindScheduledTaskFunc() {
  for (auto& call_prefix : scheduledTfCallBinding_) {
    tf_call* call = call_prefix.first;
    const class_var* prefix = call_prefix.second;
    if (call->UhdmType() == UHDM_OBJECT_TYPE::uhdmfunc_call) {
      func_call* fc = (func_call*)call;
      if (function* f = sameOverload(
              any_cast<function*>(bindTaskFunc(call->VpiName(), prefix)),
              fc->Function())) {
        fc->Function(f);
      }
    } else if (call->UhdmType() == UHDM_OBJECT_TYPE::uhdmtask_call) {
      task_call* tc = (task_call*)call;
      if (task* f = sameOverload(
              any_cast<task*>(bindTaskFunc(call->VpiName(), prefix)),
              tc->Task())) {
        tc->Task(f);
      }
    } else if (call->UhdmType() == UHDM_OBJECT_TYPE::uhdmmethod_func_call) {
      method_func_call* fc = (method_func_call*)call;
      if (function* f = sameOverload(
              any_cast<function*>(bindTaskFunc(call->VpiName(), prefix)),
              fc->Function())) {
        fc->Function(f);
      }
    } else if (call->UhdmType() == UHDM_OBJECT_TYPE::uhdmmethod_task_call) {
      method_task_call* tc = (method_task_call*)call;
      if (task* f = sameOverload(
              any_cast<task*>(bindTaskFunc(call->VpiName(), prefix)),
              tc->Task())) {
        tc->Task(f);
      }
    }
  }
  scheduledTfCallBinding_.clear();
}

void ElaboratorListener::leaveClass_defn(const class_defn* object,
                                         vpiHandle handle) {
  bindScheduledTaskFunc();
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterInterface_inst(const interface_inst* object,
                                             vpiHandle handle) {
  const std::string_view instName = object->VpiName();
  const std::string_view defName = object->VpiDefName();
  bool flatModule =
      instName.empty() && ((object->VpiParent() == 0) ||
                           ((object->VpiParent() != 0) &&
                            (object->VpiParent()->VpiType() != vpiModule)));
  // false when it is an interface in a hierachy tree
  if (debug_)
    std::cout << "Module: " << defName << " (" << instName
              << ") Flat:" << flatModule << std::endl;

  if (flatModule) {
    // Flat list of module (unelaborated)
    flatComponentMap_.emplace(object->VpiDefName(), object);
  } else {
    // Hierachical module list (elaborated)
    inHierarchy_ = true;

    // Collect instance elaborated nets
    ComponentMap netMap;
    if (object->Nets()) {
      for (net* net : *object->Nets()) {
        if (!net->VpiName().empty()) {
          netMap.emplace(net->VpiName(), net);
        }
      }
    }
    if (object->Array_nets()) {
      for (array_net* net : *object->Array_nets()) {
        if (!net->VpiName().empty()) {
          netMap.emplace(net->VpiName(), net);
        }
      }
    }

    if (object->Variables()) {
      for (variables* var : *object->Variables()) {
        if (!var->VpiName().empty()) {
          netMap.emplace(var->VpiName(), var);
        }
        if (var->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
          enum_var* evar = (enum_var*)var;
          if (const ref_typespec* rt = evar->Typespec()) {
            if (const enum_typespec* etps =
                    rt->Actual_typespec<enum_typespec>()) {
              for (auto c : *etps->Enum_consts()) {
                if (!c->VpiName().empty()) {
                  netMap.emplace(c->VpiName(), c);
                }
              }
            }
          }
        }
      }
    }

    if (object->Interfaces()) {
      for (interface_inst* inter : *object->Interfaces()) {
        if (!inter->VpiName().empty()) {
          netMap.emplace(inter->VpiName(), inter);
        }
      }
    }
    if (object->Interface_arrays()) {
      for (interface_array* inter : *object->Interface_arrays()) {
        for (instance* interf : *inter->Instances())
          if (!interf->VpiName().empty()) {
            netMap.emplace(interf->VpiName(), interf);
          }
      }
    }
    if (object->Named_events()) {
      for (named_event* var : *object->Named_events()) {
        if (!var->VpiName().empty()) {
          netMap.emplace(var->VpiName(), var);
        }
      }
    }

    // Collect instance parameters, defparams
    ComponentMap paramMap;
    if (object->Param_assigns()) {
      for (param_assign* passign : *object->Param_assigns()) {
        if (!passign->Lhs()->VpiName().empty()) {
          paramMap.emplace(passign->Lhs()->VpiName(), passign->Rhs());
        }
      }
    }
    if (object->Parameters()) {
      for (any* param : *object->Parameters()) {
        if (!param->VpiName().empty()) {
          ComponentMap::iterator itr = paramMap.find(param->VpiName());
          if ((itr != paramMap.end()) && ((*itr).second == nullptr)) {
            paramMap.erase(itr);
          }
          paramMap.emplace(param->VpiName(), param);
        }
      }
    }

    if (object->Ports()) {
      for (ports* port : *object->Ports()) {
        if (!port->VpiName().empty()) {
          if (const ref_obj* ro = port->Low_conn<ref_obj>()) {
            if (const any* actual = ro->Actual_group()) {
              if (actual->UhdmType() == UHDM_OBJECT_TYPE::uhdminterface_inst) {
                netMap.emplace(port->VpiName(), actual);
              } else if (actual->UhdmType() == UHDM_OBJECT_TYPE::uhdmmodport) {
                // If the interface of the modport is not yet in the map
                netMap.emplace(port->VpiName(), actual);
              }
            }
          }
        }
      }
    }

    // Collect func and task declaration
    ComponentMap funcMap;
    if (object->Task_funcs()) {
      for (task_func* var : *object->Task_funcs()) {
        if (!var->VpiName().empty()) {
          funcMap.emplace(var->VpiName(), var);
        }
      }
    }

    // Check if Module instance has a definition, collect enums
    ComponentMap::iterator itrDef = flatComponentMap_.find(defName);
    if (itrDef != flatComponentMap_.end()) {
      const BaseClass* comp = (*itrDef).second;
      int32_t compType = comp->VpiType();
      switch (compType) {
        case vpiModule: {
          module_inst* defMod = (module_inst*)comp;
          if (defMod->Typespecs()) {
            for (typespec* tps : *defMod->Typespecs()) {
              if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
                enum_typespec* etps = (enum_typespec*)tps;
                for (enum_const* econst : *etps->Enum_consts()) {
                  if (!econst->VpiName().empty()) {
                    paramMap.emplace(econst->VpiName(), econst);
                  }
                }
              }
            }
          }
        }
      }
    }

    // Collect gen_scope
    if (object->Gen_scope_arrays()) {
      for (gen_scope_array* gsa : *object->Gen_scope_arrays()) {
        if (!gsa->VpiName().empty()) {
          for (gen_scope* gs : *gsa->Gen_scopes()) {
            netMap.emplace(gsa->VpiName(), gs);
          }
        }
      }
    }
    ComponentMap modMap;

    if (const clocking_block* block = object->Default_clocking()) {
      if (!block->VpiName().empty()) {
        modMap.emplace(block->VpiName(), block);
      }
    }

    if (const clocking_block* block = object->Global_clocking()) {
      if (!block->VpiName().empty()) {
        modMap.emplace(block->VpiName(), block);
      }
    }

    if (object->Clocking_blocks()) {
      for (clocking_block* block : *object->Clocking_blocks()) {
        if (!block->VpiName().empty()) {
          modMap.emplace(block->VpiName(), block);
        }
      }
    }

    // Push instance context on the stack
    instStack_.emplace_back(object, netMap, paramMap, funcMap, modMap);

    // Check if Module instance has a definition
    if (itrDef != flatComponentMap_.end()) {
      const BaseClass* comp = (*itrDef).second;
      int32_t compType = comp->VpiType();
      switch (compType) {
        case vpiInterface: {
          //  interface* defMod = (interface*)comp;
          if (clone_) {
            // Don't activate yet  <INTERFACE//regexp
            // trap//_ELABORATOR_LISTENER> We need to enter/leave modports and
            // perform binding so not to loose the binding performed loosely
            // during Surelog elab
          }
          break;
        }
        default:
          break;
      }
    }
  }
}

void ElaboratorListener::leaveInterface_inst(const interface_inst* object,
                                             vpiHandle handle) {
  bindScheduledTaskFunc();
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

// Hardcoded implementations

// Whether the scope `frame` of the stack is a VHDL design unit: a name in
// it, or in a scope nested in it, never designates a declaration of the
// instance above it.  A VHDL entity sees only its own declarations and those
// it imports from packages (LRM 12.1-12.4); the instantiating architecture,
// with its signals and its generate parameters, is not visible in it.  The
// stack is the INSTANCE hierarchy: walking past the unit found, in a
// function of an entity instantiated under `gen: for i`, the generate
// parameter `i` of the instantiating architecture instead of the function's
// own loop index (Surelog #4692).  A Verilog module keeps the upward walk.
static bool vhdlUnitScope(const BaseClass* frame) {
  const instance* inst = any_cast<const instance*>(frame);
  return inst != nullptr && inst->VpiLanguage() == vpiVhdlLanguage;
}

any* ElaboratorListener::bindNet(std::string_view name) const {
  if (name.empty()) return nullptr;
  bool stop = false;
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    if (ignoreLastInstance_) {
      if (i == instStack_.rbegin()) continue;
    }
    if (stop) break;
    stop = vhdlUnitScope(std::get<0>(*i));
    const ComponentMap& netMap = std::get<1>(*i);
    ComponentMap::const_iterator netItr = netMap.find(name);
    if (netItr != netMap.end()) {
      const any* p = netItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      return const_cast<any*>(p);
    }
  }
  return nullptr;
}

// Bind to a net or parameter in the current instance
// Whether `ref` is in a VHDL design unit.
static bool inVhdlUnit(const any* ref) {
  for (const any* p = ref; p != nullptr; p = p->VpiParent()) {
    if (const instance* inst = dynamic_cast<const instance*>(p))
      return inst->VpiLanguage() == vpiVhdlLanguage;
    if (p->UhdmType() == uhdmdesign) return false;
  }
  return false;
}

// Whether `decl`, a variable of the block or subprogram scope `frame`, is
// declared after `ref`, a reference in a VHDL unit: the scope of a VHDL
// declaration starts at the declaration (LRM 12.2), so `ref` does not see
// it.  SystemVerilog keeps its binding: a class member is visible in a
// method before its declaration, and a macro's text has the positions of
// its definition.
static bool declaredAfter(const BaseClass* frame, const any* decl,
                          const any* ref) {
  if (ref == nullptr || decl == nullptr || frame == nullptr) return false;
  switch (frame->UhdmType()) {
    case uhdmbegin:
    case uhdmnamed_begin:
    case uhdmfork_stmt:
    case uhdmnamed_fork:
    case uhdmfunction:
    case uhdmtask:
      break;
    default:
      return false;
  }
  if (any_cast<const variables*>(decl) == nullptr) return false;
  if (decl->VpiFile() != ref->VpiFile() || decl->VpiLineNo() == 0 ||
      ref->VpiLineNo() == 0 || !inVhdlUnit(ref))
    return false;
  if (decl->VpiLineNo() != ref->VpiLineNo())
    return decl->VpiLineNo() > ref->VpiLineNo();
  return decl->VpiColumnNo() > ref->VpiColumnNo();
}

// Whether `decl`, found for a reference in a VHDL unit, is in the region
// the front end bound the reference to (`bound`, its declaration in the
// unit's definition).  VHDL front ends resolve visibility themselves: a
// block's port map is written in the enclosing region, and its actual
// `s_axis(1) => s_axis(1)`, or `x => x`, names the enclosing signal though
// the block's port has the same name and the binding sits in the block's
// gen_scope.  A declaration of a gen_scope is that one only when the front
// end's binding is in a gen_scope of the same name.
static bool inBoundRegion(const any* decl, const any* bound) {
  if (decl == nullptr || bound == nullptr || decl == bound) return true;
  const any* dp = decl->VpiParent();
  const any* bp = bound->VpiParent();
  if (dp == nullptr || bp == nullptr) return true;
  const bool dg = dp->UhdmType() == uhdmgen_scope;
  const bool bg = bp->UhdmType() == uhdmgen_scope;
  if (dg != bg) return false;
  return !dg || dp->VpiName() == bp->VpiName();
}

// The declaration the front end bound the VHDL reference `ref` to, when it
// is one of a scope's objects; null otherwise.
static const any* vhdlBinding(const any* ref) {
  const ref_obj* r = any_cast<const ref_obj*>(ref);
  if (r == nullptr || r->Actual_group() == nullptr || !inVhdlUnit(ref))
    return nullptr;
  const any* a = r->Actual_group();
  const any* p = a->VpiParent();
  if (p == nullptr || (any_cast<const instance*>(p) == nullptr &&
                       p->UhdmType() != uhdmgen_scope))
    return nullptr;
  return a;
}

any* ElaboratorListener::bindAny(std::string_view name, const any* ref) const {
  if (name.empty()) return nullptr;
  bool stop = false;
  const any* bound = vhdlBinding(ref);
  // The first declaration found, should none be in the bound region.
  const any* first = nullptr;
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    if (ignoreLastInstance_) {
      if (i == instStack_.rbegin()) continue;
    }
    if (stop) break;
    stop = vhdlUnitScope(std::get<0>(*i));
    const ComponentMap& netMap = std::get<1>(*i);
    ComponentMap::const_iterator netItr = netMap.find(name);
    if (netItr != netMap.end()) {
      const any* p = netItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      if (declaredAfter(std::get<0>(*i), p, ref)) continue;
      if (!inBoundRegion(p, bound)) {
        if (first == nullptr) first = p;
        continue;
      }
      return const_cast<any*>(p);
    }

    const ComponentMap& paramMap = std::get<2>(*i);
    ComponentMap::const_iterator paramItr = paramMap.find(name);
    if (paramItr != paramMap.end()) {
      const any* p = paramItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      return const_cast<any*>(p);
    }

    const ComponentMap& modMap = std::get<4>(*i);
    ComponentMap::const_iterator modItr = modMap.find(name);
    if (modItr != modMap.end()) {
      const any* p = modItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      return const_cast<any*>(p);
    }
  }
  return const_cast<any*>(first);
}

// Bind to a param in the current instance
any* ElaboratorListener::bindParam(std::string_view name) const {
  if (name.empty()) return nullptr;
  bool stop = false;
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    if (ignoreLastInstance_) {
      if (i == instStack_.rbegin()) continue;
    }
    if (stop) break;
    stop = vhdlUnitScope(std::get<0>(*i));
    const ComponentMap& paramMap = std::get<2>(*i);
    ComponentMap::const_iterator paramItr = paramMap.find(name);
    if (paramItr != paramMap.end()) {
      const any* p = paramItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      return const_cast<any*>(p);
    }
  }
  return nullptr;
}

// Bind to a function or task in the current scope
any* ElaboratorListener::bindTaskFunc(std::string_view name,
                                      const class_var* prefix) const {
  if (name.empty()) return nullptr;
  bool stop = false;
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    if (ignoreLastInstance_) {
      if (i == instStack_.rbegin()) continue;
    }
    if (stop) break;
    stop = vhdlUnitScope(std::get<0>(*i));
    const ComponentMap& funcMap = std::get<3>(*i);
    ComponentMap::const_iterator funcItr = funcMap.find(name);
    if (funcItr != funcMap.end()) {
      const any* p = funcItr->second;
      if (const ref_obj* r = any_cast<const ref_obj*>(p)) {
        p = r->Actual_group();
      }
      return const_cast<any*>(p);
    }
  }
  if (prefix) {
    if (const ref_typespec* rt = prefix->Typespec()) {
      if (const class_typespec* tps = rt->Actual_typespec<class_typespec>()) {
        const class_defn* defn = tps->Class_defn();
        while (defn) {
          if (defn->Task_funcs()) {
            for (task_func* tf : *defn->Task_funcs()) {
              if (tf->VpiName() == name) return tf;
            }
          }

          const class_defn* base_defn = nullptr;
          if (const extends* ext = defn->Extends()) {
            if (const ref_typespec* ctps_rt = ext->Class_typespec()) {
              if (const class_typespec* ctps =
                      ctps_rt->Actual_typespec<class_typespec>()) {
                base_defn = ctps->Class_defn();
              }
            }
          }
          defn = base_defn;
        }
      }
    }
  }
  return nullptr;
}

bool ElaboratorListener::isFunctionCall(std::string_view name,
                                        const expr* prefix) const {
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    const ComponentMap& funcMap = std::get<3>(*i);
    ComponentMap::const_iterator funcItr = funcMap.find(name);
    if (funcItr != funcMap.end()) {
      return (funcItr->second->UhdmType() == UHDM_OBJECT_TYPE::uhdmfunction);
    }
  }
  if (prefix) {
    if (const ref_obj* ref = any_cast<const ref_obj*>(prefix)) {
      if (const class_var* vprefix = ref->Actual_group<class_var>()) {
        if (const any* func = bindTaskFunc(name, vprefix)) {
          return (func->UhdmType() == UHDM_OBJECT_TYPE::uhdmfunction);
        }
      }
    }
  }
  return true;
}

bool ElaboratorListener::isTaskCall(std::string_view name,
                                    const expr* prefix) const {
  for (InstStack::const_reverse_iterator i = instStack_.rbegin();
       i != instStack_.rend(); ++i) {
    const ComponentMap& funcMap = std::get<3>(*i);
    ComponentMap::const_iterator funcItr = funcMap.find(name);
    if (funcItr != funcMap.end()) {
      return (funcItr->second->UhdmType() == UHDM_OBJECT_TYPE::uhdmtask);
    }
  }
  if (prefix) {
    if (const ref_obj* ref = any_cast<const ref_obj*>(prefix)) {
      if (const class_var* vprefix = ref->Actual_group<class_var>()) {
        if (const any* task = bindTaskFunc(name, vprefix)) {
          return (task->UhdmType() == UHDM_OBJECT_TYPE::uhdmtask);
        }
      }
    }
  }
  return true;
}

void ElaboratorListener::enterTask_func(const task_func* object,
                                        vpiHandle handle) {
  // Collect instance elaborated nets
  ComponentMap varMap;
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Io_decls()) {
    for (io_decl* decl : *object->Io_decls()) {
      if (!decl->VpiName().empty()) {
        varMap.emplace(decl->VpiName(), decl);
      }
    }
  }
  if (!object->VpiName().empty()) {
    varMap.emplace(object->VpiName(), object->Return());
  }

  if (const any* parent = object->VpiParent()) {
    if (parent->UhdmType() == UHDM_OBJECT_TYPE::uhdmclass_defn) {
      const class_defn* defn = (const class_defn*)parent;
      while (defn) {
        if (defn->Variables()) {
          for (any* var : *defn->Variables()) {
            if (!var->VpiName().empty()) {
              varMap.emplace(var->VpiName(), var);
            }
          }
        }

        const class_defn* base_defn = nullptr;
        if (const extends* ext = defn->Extends()) {
          if (const ref_typespec* rt = ext->Class_typespec()) {
            if (const class_typespec* ctps =
                    rt->Actual_typespec<class_typespec>()) {
              base_defn = ctps->Class_defn();
            }
          }
        }
        defn = base_defn;
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveTask_func(const task_func* object,
                                        vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterFor_stmt(const for_stmt* object,
                                       vpiHandle handle) {
  ComponentMap varMap;
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  // A VHDL loop's parameter (`for i in r loop`): it hides any outer `i`
  // in the loop (LRM 12.3).  A clone of a loop clones its parameter before
  // anything else.
  if (const any* lv = object->Loop_var()) {
    if (!lv->VpiName().empty()) varMap.emplace(lv->VpiName(), lv);
  }
  if (object->VpiForInitStmts()) {
    for (any* stmt : *object->VpiForInitStmts()) {
      if (stmt->UhdmType() == UHDM_OBJECT_TYPE::uhdmassignment) {
        assignment* astmt = (assignment*)stmt;
        const any* lhs = astmt->Lhs();
        if (lhs->UhdmType() != UHDM_OBJECT_TYPE::uhdmref_var) {
          if (!lhs->VpiName().empty()) {
            varMap.emplace(lhs->VpiName(), lhs);
          }
        }
      }
    }
  }
  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveFor_stmt(const for_stmt* object,
                                       vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterForeach_stmt(const foreach_stmt* object,
                                           vpiHandle handle) {
  ComponentMap varMap;
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->VpiLoopVars()) {
    for (any* var : *object->VpiLoopVars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveForeach_stmt(const foreach_stmt* object,
                                           vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterBegin(const begin* object, vpiHandle handle) {
  ComponentMap varMap;
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveBegin(const begin* object, vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterNamed_begin(const named_begin* object,
                                          vpiHandle handle) {
  ComponentMap varMap;
  if (!instStack_.empty()) {
    ComponentMap& modMap = std::get<4>(instStack_.back());
    if (!object->VpiName().empty()) {
      modMap.emplace(object->VpiName(), object);
    }
  }
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}
void ElaboratorListener::leaveNamed_begin(const named_begin* object,
                                          vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterFork_stmt(const fork_stmt* object,
                                        vpiHandle handle) {
  ComponentMap varMap;
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}
void ElaboratorListener::leaveFork_stmt(const fork_stmt* object,
                                        vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterNamed_fork(const named_fork* object,
                                         vpiHandle handle) {
  ComponentMap varMap;
  if (!instStack_.empty()) {
    ComponentMap& modMap = std::get<4>(instStack_.back());
    if (!object->VpiName().empty()) {
      modMap.emplace(object->VpiName(), object);
    }
  }
  if (object->Array_vars()) {
    for (variables* var : *object->Array_vars()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }
  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        varMap.emplace(var->VpiName(), var);
      }
    }
  }

  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  instStack_.emplace_back(object, varMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveNamed_fork(const named_fork* object,
                                         vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterFunction(const function* object,
                                       vpiHandle handle) {
  enterTask_func(object, handle);
}

void ElaboratorListener::leaveFunction(const function* object,
                                       vpiHandle handle) {
  leaveTask_func(object, handle);
}

void ElaboratorListener::enterTask(const task* object, vpiHandle handle) {
  enterTask_func(object, handle);
}

void ElaboratorListener::leaveTask(const task* object, vpiHandle handle) {
  leaveTask_func(object, handle);
}

void ElaboratorListener::enterGen_scope(const gen_scope* object,
                                        vpiHandle handle) {
  // Collect instance elaborated nets

  ComponentMap netMap;
  if (object->Nets()) {
    for (net* net : *object->Nets()) {
      if (!net->VpiName().empty()) {
        netMap.emplace(net->VpiName(), net);
      }
    }
  }
  if (object->Array_nets()) {
    for (array_net* net : *object->Array_nets()) {
      if (!net->VpiName().empty()) {
        netMap.emplace(net->VpiName(), net);
      }
    }
  }

  if (object->Variables()) {
    for (variables* var : *object->Variables()) {
      if (!var->VpiName().empty()) {
        netMap.emplace(var->VpiName(), var);
      }
      if (var->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
        enum_var* evar = (enum_var*)var;
        if (const ref_typespec* rt = evar->Typespec()) {
          if (const enum_typespec* etps = rt->Typespec<enum_typespec>()) {
            for (auto c : *etps->Enum_consts()) {
              if (!c->VpiName().empty()) {
                netMap.emplace(c->VpiName(), c);
              }
            }
          }
        }
      }
    }
  }

  if (object->Interfaces()) {
    for (interface_inst* inter : *object->Interfaces()) {
      if (!inter->VpiName().empty()) {
        netMap.emplace(inter->VpiName(), inter);
      }
    }
  }
  if (object->Interface_arrays()) {
    for (interface_array* inter : *object->Interface_arrays()) {
      if (VectorOfinstance* instances = inter->Instances()) {
        for (instance* interf : *instances) {
          if (!interf->VpiName().empty()) {
            netMap.emplace(interf->VpiName(), interf);
          }
        }
      }
    }
  }

  // Collect instance parameters, defparams
  ComponentMap paramMap;
  if (object->Parameters()) {
    for (any* param : *object->Parameters()) {
      if (!param->VpiName().empty()) {
        paramMap.emplace(param->VpiName(), param);
      }
    }
  }
  if (object->Def_params()) {
    for (def_param* param : *object->Def_params()) {
      if (!param->VpiName().empty()) {
        paramMap.emplace(param->VpiName(), param);
      }
    }
  }

  ComponentMap funcMap;
  ComponentMap modMap;

  if (object->Modules()) {
    for (module_inst* mod : *object->Modules()) {
      if (!mod->VpiName().empty()) {
        modMap.emplace(mod->VpiName(), mod);
      }
    }
  }

  if (object->Module_arrays()) {
    for (module_array* mod : *object->Module_arrays()) {
      if (!mod->VpiName().empty()) {
        modMap.emplace(mod->VpiName(), mod);
      }
    }
  }

  // Collect gen_scope
  if (object->Gen_scope_arrays()) {
    for (gen_scope_array* gsa : *object->Gen_scope_arrays()) {
      if (!gsa->VpiName().empty()) {
        for (gen_scope* gs : *gsa->Gen_scopes()) {
          modMap.emplace(gsa->VpiName(), gs);
        }
      }
    }
  }
  instStack_.emplace_back(object, netMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveGen_scope(const gen_scope* object,
                                        vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::pushVar(any* var) {
  ComponentMap netMap;
  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  if (!var->VpiName().empty()) {
    netMap.emplace(var->VpiName(), var);
  }
  instStack_.emplace_back(var, netMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::popVar(any* var) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == var)) {
    instStack_.pop_back();
  }
}

void ElaboratorListener::enterMethod_func_call(const method_func_call* object,
                                               vpiHandle handle) {
  ComponentMap netMap;
  ComponentMap paramMap;
  ComponentMap funcMap;
  ComponentMap modMap;
  if (object->Tf_call_args()) {
    for (auto arg : *object->Tf_call_args()) {
      if (!arg->VpiName().empty()) {
        netMap.emplace(arg->VpiName(), arg);
      }
    }
  }
  instStack_.emplace_back(object, netMap, paramMap, funcMap, modMap);
}

void ElaboratorListener::leaveMethod_func_call(const method_func_call* object,
                                               vpiHandle handle) {
  if (!instStack_.empty() && (std::get<0>(instStack_.back()) == object)) {
    instStack_.pop_back();
  }
}

const enum_const* ElaboratorListener::boundEnumLiteral(const ref_obj* ref) {
  if (ref == nullptr || any_cast<const enum_const*>(ref->Actual_group()) == nullptr ||
      ref->Typespec() == nullptr)
    return nullptr;
  const enum_typespec* et =
      any_cast<const enum_typespec*>(ref->Typespec()->Actual_typespec());
  if (et == nullptr || et->Enum_consts() == nullptr) return nullptr;
  for (const enum_const* ec : *et->Enum_consts())
    if (ec->VpiName() == ref->VpiName()) return ec;
  return nullptr;
}

// `top.g[0]`'s last name, g[0].
static std::string_view lastName(std::string_view n) {
  const size_t dot = n.rfind('.');
  return dot == std::string_view::npos ? n : n.substr(dot + 1);
}

// The member `elem` names of the region the element before it in the
// external name `hp` denotes: a block or generate scope, an instance.
static any* externalNameMember(const hier_path* hp, const ref_obj* elem) {
  const VectorOfany* elems = hp->Path_elems();
  if (elems == nullptr) return nullptr;
  const any* prev = nullptr;
  for (const any* e : *elems) {
    if (e == elem) break;
    prev = e;
  }
  const ref_obj* pr = any_cast<const ref_obj*>(prev);
  if (pr == nullptr || pr->Actual_group() == nullptr) return nullptr;
  const any* region = pr->Actual_group();
  std::string name(elem->VpiName());
  // g(0): the generate scope g[0].
  if (const bit_select* bs = any_cast<const bit_select*>(elem)) {
    const constant* c = any_cast<const constant*>(bs->VpiIndex());
    if (c == nullptr) return nullptr;
    std::string_view v = c->VpiValue();
    const size_t colon = v.find(':');
    if (colon == std::string_view::npos) return nullptr;
    name.append("[").append(v.substr(colon + 1)).append("]");
  }
  auto find = [&](auto* members) -> any* {
    if (members != nullptr)
      for (any* m : *members)
        if (m->VpiName() == name) return m;
    return nullptr;
  };
  any* m = nullptr;
  // r.f: the member f of the record object r.
  if (const any* tsHolder = region;
      tsHolder->UhdmType() == uhdmstruct_net ||
      tsHolder->UhdmType() == uhdmstruct_var ||
      tsHolder->UhdmType() == uhdmparameter) {
    const ref_typespec* rt = nullptr;
    if (const expr* ex = any_cast<const expr*>(tsHolder))
      rt = ex->Typespec();
    if (const parameter* pa = any_cast<const parameter*>(tsHolder))
      rt = pa->Typespec();
    if (const typespec* ts = rt ? rt->Actual_typespec() : nullptr)
      if (const struct_typespec* st = any_cast<const struct_typespec*>(ts))
        if (st->Members())
          for (typespec_member* tm : *st->Members())
            if (tm->VpiName() == name) return tm;
    return nullptr;
  }
  if (const scope* sc = any_cast<const scope*>(region)) {
    if ((m = find(sc->Parameters())) || (m = find(sc->Variables()))) return m;
  }
  if (const gen_scope* gs = any_cast<const gen_scope*>(region)) {
    if ((m = find(gs->Nets())) || (m = find(gs->Array_nets())) ||
        (m = find(gs->Modules())))
      return m;
    if (gs->Gen_scope_arrays())
      for (gen_scope_array* ga : *gs->Gen_scope_arrays())
        if (lastName(ga->VpiName()) == name && ga->Gen_scopes() &&
            !ga->Gen_scopes()->empty())
          return ga->Gen_scopes()->front();
  } else if (const instance* in = any_cast<const instance*>(region)) {
    if ((m = find(in->Nets())) || (m = find(in->Array_nets()))) return m;
    if (const module_inst* mi = any_cast<const module_inst*>(in)) {
      if ((m = find(mi->Modules()))) return m;
      if (mi->Gen_scope_arrays())
        for (gen_scope_array* ga : *mi->Gen_scope_arrays())
          if (lastName(ga->VpiName()) == name && ga->Gen_scopes() &&
              !ga->Gen_scopes()->empty())
            return ga->Gen_scopes()->front();
    }
  }
  return nullptr;
}

void ElaboratorListener::leaveRef_obj(const ref_obj* object, vpiHandle handle) {
  const any* actual = (any_cast<ref_obj*>(object))->Actual_group();
  // An overloaded enumeration literal keeps the type it was resolved to.
  if (const enum_const* ec = boundEnumLiteral(object)) {
    ((ref_obj*)object)->Actual_group((any*)ec);
    return;
  }
  const any* parent = object->VpiParent();
  // A reference inside a UDP definition (its `initial q = 1'b0;`) names the
  // UDP's own port: the instance stack below is the INSTANTIATING module's,
  // so bindAny attached `q` to that module's net of the same name -- a wire,
  // which UhdmLint then rejected as "Illegal lhs of type wire" (ivtest
  // pr298, br_ml20190806a).  Resolve it in the UDP's io_decls instead.
  for (const any* p = parent; p != nullptr; p = p->VpiParent()) {
    if (p->UhdmType() != uhdmudp_defn) continue;
    const udp_defn* defn = any_cast<const udp_defn*>(p);
    if (defn->Io_decls()) {
      for (const io_decl* io : *defn->Io_decls()) {
        if (io->VpiName() == object->VpiName() && io->Expr()) {
          ((ref_obj*)object)->Actual_group((any*)io->Expr());
          return;
        }
      }
    }
    return;
  }
  // An element of a VHDL external name (`<< constant ^.b1.k : natural >>`)
  // after a region: a declaration of that region (Surelog #4787).
  if (actual == nullptr && parent != nullptr &&
      parent->UhdmType() == uhdmhier_path &&
      any_cast<const hier_path*>(parent)->VpiExternalName()) {
    if (any* m = externalNameMember(any_cast<const hier_path*>(parent),
                                    object)) {
      ((ref_obj*)object)->Actual_group(m);
      return;
    }
  }
  // A subprogram declared in a VHDL process is elaborated with the
  // instance's subprograms, outside the process: a name in it that the
  // front end bound to a declaration of that process (`x`, a constant of
  // the process) keeps that binding -- the instance's `x` is another
  // object (Surelog #4783).
  if (actual != nullptr) {
    const any* decl = actual->VpiParent();
    if (decl != nullptr &&
        (decl->UhdmType() == uhdmbegin ||
         decl->UhdmType() == uhdmnamed_begin) &&
        decl->VpiParent() != nullptr &&
        any_cast<const process_stmt*>(decl->VpiParent()) != nullptr) {
      bool inTaskFunc = false;
      bool inDecl = false;
      const module_inst* inst = nullptr;
      for (const any* p = parent; p != nullptr; p = p->VpiParent()) {
        if (p == decl) inDecl = true;
        if (p->UhdmType() == uhdmfunction || p->UhdmType() == uhdmtask)
          inTaskFunc = true;
        if (inst == nullptr && p->UhdmType() == uhdmmodule_inst)
          inst = any_cast<const module_inst*>(p);
      }
      if (inTaskFunc && !inDecl) {
        // The same declaration in this instance's copy of the process.
        if (inst != nullptr && inst->Process()) {
          for (const process_stmt* ps : *inst->Process()) {
            const scope* blk = any_cast<const scope*>(ps->Stmt());
            if (blk == nullptr || blk == decl ||
                blk->VpiLineNo() != decl->VpiLineNo() ||
                blk->VpiColumnNo() != decl->VpiColumnNo() ||
                blk->VpiFile() != decl->VpiFile())
              continue;
            auto bind = [&](auto* members) {
              if (members == nullptr) return false;
              for (any* m : *members) {
                if (m->VpiName() == object->VpiName() &&
                    m->UhdmType() == actual->UhdmType()) {
                  ((ref_obj*)object)->Actual_group(m);
                  return true;
                }
              }
              return false;
            };
            if (bind(blk->Parameters()) || bind(blk->Variables())) return;
          }
        }
        return;
      }
    }
  }
  // A formal of a subprogram named outside the subprogram's body: the
  // bound of an anonymous subtype the subprogram declares, which the front
  // end places in the design unit (VHDL `variable r : iv(x'range)` in
  // `function f (x : iv)`).  The formal hides any name of the unit (a port
  // x, LRM 12.3): it stays bound to a formal -- the one the name lookup
  // finds (in a package, one of its copies of the subprogram), else the one
  // it is bound to (Surelog #4883).
  if (actual != nullptr && actual->UhdmType() == uhdmio_decl &&
      actual->VpiParent() != nullptr &&
      (actual->VpiParent()->UhdmType() == uhdmfunction ||
       actual->VpiParent()->UhdmType() == uhdmtask)) {
    bool inTaskFunc = false;
    for (const any* p = parent; p != nullptr; p = p->VpiParent())
      if (p->UhdmType() == uhdmfunction || p->UhdmType() == uhdmtask)
        inTaskFunc = true;
    if (!inTaskFunc) {
      if (any* res = bindAny(object->VpiName(), object)) {
        if (res->UhdmType() == uhdmio_decl && res->VpiParent() != nullptr &&
            (res->VpiParent()->UhdmType() == uhdmfunction ||
             res->VpiParent()->UhdmType() == uhdmtask)) {
          ((ref_obj*)object)->Actual_group(res);
          return;
        }
      }
      return;
    }
  }
  // Last call binding happens here.
  // Logic net are the default binding (When no proper binding was found).
  // Hier path binding leaf node is more accurately done in the clone_tree operation
  // because of variable name scope shadowing issues. 
  if ((!actual) || (actual && parent && parent->UhdmType() != uhdmhier_path)) {
    if (any* res = bindAny(object->VpiName(), object)) {
      ((ref_obj*)object)->Actual_group(res);
    }
  }
}

void ElaboratorListener::leaveBit_select(const bit_select* object,
                                         vpiHandle handle) {
  leaveRef_obj(object, handle);
}

void ElaboratorListener::leaveIndexed_part_select(
    const indexed_part_select* object, vpiHandle handle) {
  leaveRef_obj(object, handle);
}

void ElaboratorListener::leavePart_select(const part_select* object,
                                          vpiHandle handle) {
  leaveRef_obj(object, handle);
}

void ElaboratorListener::leaveVar_select(const var_select* object,
                                         vpiHandle handle) {
  leaveRef_obj(object, handle);
}

}  // namespace UHDM
