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
 * File:   vpi_uhdm.h
 * Author:
 *
 * Created on December 14, 2019, 10:03 PM
 */

/// \file vpi_uhdm.h
/// The UHDM side of the VPI: uhdm_handle, the object a vpiHandle points to,
/// and the helpers that convert between handles and UHDM objects and
/// between VPI values and their text form. Included by Serializer.h and
/// `uhdm/uhdm.h`; the VPI routines themselves (vpi_iterate(), vpi_scan(),
/// vpi_get(), ...) are declared in vpi_user.h.
#ifndef VPI_UHDM_H
#define VPI_UHDM_H

#include <uhdm/uhdm_types.h>

#include <string>
#include <string_view>

namespace UHDM {
class Serializer;
class design;
};  // namespace UHDM

/// What a vpiHandle of UHDM points to. To get the object of a handle `h`,
/// use `(const BaseClass*)((const uhdm_handle*)h)->object`. A handle is
/// allocated on the heap: release every handle you get with
/// vpi_release_handle(). Releasing a handle does not delete its object,
/// which the Serializer owns.
struct uhdm_handle {
  uhdm_handle(UHDM::UHDM_OBJECT_TYPE type, const void* object)
      : type(type), object(object), index(0) {}
  /// The UHDM type of the object; for an iterator, the type of the
  /// relation iterated over.
  const UHDM::UHDM_OBJECT_TYPE type;
  /// The object, a BaseClass; for an iterator from vpi_iterate(), the
  /// vector of objects iterated over.
  const void* object;
  /// The position of the next vpi_scan() of an iterator; 0 otherwise.
  uint32_t index;
};

/// Makes the handles of Serializer::MakeUhdmHandle(). It does not keep
/// them: release each handle with vpi_release_handle().
class uhdm_handleFactory {
  friend UHDM::Serializer;

 public:
  vpiHandle Make(UHDM::UHDM_OBJECT_TYPE type, const void* object) {
    return (vpiHandle) new uhdm_handle(type, object);
  }

  bool Erase(vpiHandle handle) {
    delete (uhdm_handle*)handle;
    return true;
  }

  void Purge() {}
};

/** Obtain a vpiHandle from a BaseClass (any) object */
/// The handle is new, allocated on the heap: release it with
/// vpi_release_handle(). `object` must not be nullptr.
vpiHandle NewVpiHandle(const UHDM::BaseClass* object);

/// Parses the text form of a value, as UHDM stores it (a format prefix and
/// the value: "INT:5", "UINT:5", "SCAL:1", "BIN:0101", "HEX:FF", "OCT:17",
/// "DEC:42", "STRING:abc", "REAL:1.5"), into a new s_vpi_value. An unknown
/// prefix gives a format of 0. The caller owns the result (allocated with
/// `new`), and the string it points to for the string formats.
s_vpi_value* String2VpiValue(std::string_view sv);

/// Parses a delay of the form "#n" into a new s_vpi_delay with one
/// vpiScaledRealTime delay; any other text gives a delay with no delay
/// array (`da` is nullptr). The caller owns the result.
s_vpi_delay* String2VpiDelays(std::string_view sv);

/// The text form of `value` that String2VpiValue() reads back; "" for
/// nullptr.
std::string VpiValue2String(const s_vpi_value* value);

/// The text form "#n" of a vpiScaledRealTime delay; "" for nullptr, for a
/// delay with no delay array, or for another time type.
std::string VpiDelay2String(const s_vpi_delay* delay);

/** Obtain a UHDM::design pointer from a vpiHandle */
/// nullptr when `hdesign` is nullptr or is not the handle of a design,
/// e.g. one of the handles Serializer::Restore() returns.
UHDM::design* UhdmDesignFromVpiHandle(vpiHandle hdesign);

/** Shows unique IDs in vpi_visitor dump (uhdmdump) */
/// When `show` is true, the dump of visit_designs() also prints the
/// UhdmId of each object. A process-wide setting.
void vpi_show_ids(bool show);

#endif
