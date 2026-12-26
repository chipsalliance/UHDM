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
 * File:   VpiListener.h
 * Author: alaindargelas
 *
 * Created on December 14, 2019, 10:03 PM
 */

/// \file VpiListener.h
/// VpiListener: depth-first walk of a design through VPI handles, with an
/// enter and a leave callback per class. Generated from the model. Include it
/// to visit a design through the VPI; ElaboratorListener, UhdmLint,
/// SynthSubset and UhdmAdjuster derive from it.
#ifndef UHDM_VPILISTENER_H
#define UHDM_VPILISTENER_H

#include <uhdm/containers.h>
#include <uhdm/vpi_user.h>

namespace UHDM {
/// Depth-first walker over VPI handles. Derive from it, override the enter
/// and leave callbacks of the classes of interest, and call listenDesigns()
/// with the handles Serializer::Restore() returns (or listenAny() on one
/// handle).
///
/// Relations are followed with vpi_handle() and vpi_iterate(). Single upward
/// relations (vpiParent, vpiInstance, vpiModule, ...) and the task or function
/// of a call are not followed, so the walk does not loop. An object's
/// relations are walked on its first visit only; the callbacks of its class
/// run each time it is reached, enterAny() and leaveAny() on the first visit
/// only. Leaving an uhdmall* relation of the design (AllModules(),
/// AllPackages(), ...) clears `visited`, so the instance tree is walked again
/// where it shares objects with the definitions.
class VpiListener {
protected:
  typedef std::vector<const any *> any_stack_t;

  /// The objects whose relations have been walked.
  VisitedContainer visited;
  /// The objects being walked, the current one last.
  any_stack_t callstack;

public:
  // Use implicit constructor to initialize all members
  // VpiListener()

  virtual ~VpiListener() = default;

public:
  /// Walks the object of `handle` and everything it reaches. The caller keeps
  /// ownership of `handle`.
  void listenAny(vpiHandle handle);
  /// Walks each design in turn; currentDesign() is the one being walked.
  void listenDesigns(const std::vector<vpiHandle>& designs);
  /// \name Typed entry points (generated)
  /// One listen function per concrete class (listenModule_inst(),
  /// listenLogic_net(), ...): walks a handle whose object is of that exact
  /// class. listenAny() dispatches to them.
  /// @{
<VPI_PUBLIC_LISTEN_DECLARATIONS>
  /// @}

  /// Called on the first visit of any object, before the callbacks of its
  /// class.
  virtual void enterAny(const any* object, vpiHandle handle) {}
  /// Called on the first visit of any object, after the callbacks of its
  /// class.
  virtual void leaveAny(const any* object, vpiHandle handle) {}

  /// \name Per-class callbacks (generated)
  /// Two virtual functions per concrete class, e.g. enterModule_inst() and
  /// leaveModule_inst(), taking the typed object and its handle. The enter one
  /// runs before the object's relations are walked, the leave one after. Both do
  /// nothing by default.
  /// @{
<VPI_ENTER_LEAVE_DECLARATIONS>
  /// @}
  /// True while an uhdmall* relation of the design (the definitions:
  /// AllModules(), AllPackages(), ...) is walked, false in the instance tree.
  bool isInUhdmAllIterator() const { return uhdmAllIterator; }
  /// True when an object of class `type` is on the callstack.
  bool inCallstackOfType(UHDM_OBJECT_TYPE type);
  /// Called with true before, and false after, the walk of a port's high conn
  /// (vpiHighConn), whose names belong to the instantiating scope. Does nothing
  /// by default.
  virtual void ignoreLastInstance(bool ignore) {}
  /// The design listenDesigns() is walking; nullptr before (and when the walk
  /// was started with listenAny()).
  design* currentDesign() { return currentDesign_; }
protected:
  bool uhdmAllIterator = false;
  design* currentDesign_ = nullptr;
private:
<VPI_PRIVATE_LISTEN_DECLARATIONS>
};
}  // namespace UHDM

#endif  // UHDM_VPILISTENER_H
