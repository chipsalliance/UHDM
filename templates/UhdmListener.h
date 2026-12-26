// -*- c++ -*-

/*

 Copyright 2019 Alain Dargelas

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
 * File:   UhdmListener.h
 * Author: hs
 *
 * Created on March 11, 2022, 00:00 AM
 */

/// \file UhdmListener.h
/// UhdmListener: depth-first walk of UHDM objects through the C++ accessors,
/// with an enter and a leave callback per class. Generated from the model.
/// Include it to visit a design without VPI handles; ScopedVpiHandle is a
/// helper to get a handle for an object.
#ifndef UHDM_UHDMLISTENER_H
#define UHDM_UHDMLISTENER_H

#include <uhdm/containers.h>
#include <uhdm/sv_vpi_user.h>

#include <algorithm>
#include <unordered_set>
#include <vector>


namespace UHDM {
/// RAII VPI handle for an object: made with NewVpiHandle() and released when
/// the ScopedVpiHandle is destroyed. Converts to vpiHandle, e.g. to pass an
/// object to vpi_get() or to VpiListener::listenAny().
class ScopedVpiHandle final {
 public:
  ScopedVpiHandle(const UHDM::any *const any);
  ~ScopedVpiHandle();

  operator vpiHandle() const { return handle; }

 private:
  const vpiHandle handle = nullptr;
};

/// Depth-first walker over UHDM objects (no VPI handles). Derive from it,
/// override the enter and leave callbacks of the classes of interest, and call
/// listenAny() on a root, usually a design.
/// \code
/// class CountNets final : public UhdmListener {
///  public:
///   int count = 0;
///   void enterLogic_net(const logic_net* object) final { ++count; }
/// };
/// \endcode
/// Every relation of an object is followed, its VpiParent() included, on the
/// first visit only; `visited` records the objects seen. The callbacks of an
/// object's class run each time it is reached, enterAny() and leaveAny() on
/// the first visit only. The walk itself does not modify the design.
class UhdmListener {
protected:
  typedef VisitedSet any_set_t;
  typedef std::vector<const any *> any_stack_t;

  /// The objects whose relations have been walked.
  any_set_t visited;
  /// The objects being walked, the current one last.
  any_stack_t callstack;

public:
  // Use implicit constructor to initialize all members
  // VpiListener()
  virtual ~UhdmListener() = default;

public:
  /// The objects visited so far; clear it to walk again.
  any_set_t &getVisited() { return visited; }
  const any_set_t &getVisited() const { return visited; }

  /// The objects being walked, the current one last.
  const any_stack_t &getCallstack() const { return callstack; }

  /// True when `what` is being walked.
  bool isOnCallstack(const any *const what) const {
    return std::find(callstack.crbegin(), callstack.crend(), what) !=
           callstack.rend();
  }

  /// True when an object of one of the classes `types` is being walked.
  bool isOnCallstack(const std::unordered_set<UHDM_OBJECT_TYPE> &types) const {
    return std::find_if(callstack.crbegin(), callstack.crend(),
                        [&types](const any *const which) {
                          return types.find(which->UhdmType()) != types.end();
                        }) != callstack.rend();
  }

  /// True when every object `serializer` holds has been visited.
  bool didVisitAll(const Serializer &serializer) const;

  /// Walks `object` and everything it reaches: the entry point of the walk.
  void listenAny(const any *const object);
  /// \name Typed entry points (generated)
  /// One listen function per concrete class (listenModule_inst(),
  /// listenLogic_net(), ...): walks an object of that exact class. listenAny()
  /// dispatches to them by UhdmType().
  /// @{
<UHDM_PUBLIC_LISTEN_DECLARATIONS>
  /// @}

  /// Called on the first visit of any object, before the callbacks of its
  /// class.
  virtual void enterAny(const any* const object) {}
  /// Called on the first visit of any object, after the callbacks of its
  /// class.
  virtual void leaveAny(const any* const object) {}

  /// \name Per-class callbacks (generated)
  /// Two virtual functions per concrete class, e.g. enterModule_inst() and
  /// leaveModule_inst(), taking the typed object. The enter one runs before the
  /// object's relations are walked, the leave one after. Both do nothing by
  /// default.
  /// @{
<UHDM_ENTER_LEAVE_DECLARATIONS>
  /// @}
  /// \name Per-relation callbacks (generated)
  /// Two virtual functions per many-valued relation, named after it, e.g.
  /// enterModules() and leaveModules(), taking the owning object and the vector.
  /// They run around the walk of the elements, when the vector is not null. Both
  /// do nothing by default.
  /// @{
<UHDM_ENTER_LEAVE_VECTOR_DECLARATIONS>
  /// @}
private:
  void listenBaseClass_(const any *const object);
<UHDM_PRIVATE_LISTEN_DECLARATIONS>
};
}  // namespace UHDM


#endif  // UHDM_UHDMLISTENER_H
