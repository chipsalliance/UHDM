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
 * File:   Serializer.h
 * Author:
 *
 * Created on December 14, 2019, 10:03 PM
 */

/// \file Serializer.h
/// The Serializer, which makes, owns, saves and restores every UHDM object
/// of a design, and the error codes and error handler UHDM reports
/// problems with. Included by `uhdm/uhdm.h`, which is what applications
/// normally include.
#ifndef UHDM_SERIALIZER_H
#define UHDM_SERIALIZER_H

#include <uhdm/SymbolFactory.h>
#include <uhdm/containers.h>
#include <uhdm/vpi_uhdm.h>

#include <filesystem>
#include <functional>
#include <iostream>
#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <vector>

/// The widest value, in bits, ExprEval builds when it folds a constant;
/// a wider one is reported (UHDM_INTERNAL_ERROR_OUT_OF_BOUND) and folded
/// to 0.
#define UHDM_MAX_BIT_WIDTH (1024 * 1024)

#ifndef SWIG
namespace capnp {
class MessageBuilder;
class MessageReader;
}  // namespace capnp
#endif

namespace UHDM {
/// The codes of the problems UHDM reports through the ErrorHandler, e.g.
/// from ExprEval, cloning, the linter (UhdmLint) and the synthesizable
/// subset check (SynthSubset).
enum ErrorType {
  UHDM_UNSUPPORTED_EXPR = 700,
  UHDM_UNSUPPORTED_STMT = 701,
  UHDM_WRONG_OBJECT_TYPE = 703,
  UHDM_UNDEFINED_PATTERN_KEY = 712,
  UHDM_UNMATCHED_FIELD_IN_PATTERN_ASSIGN = 713,
  UHDM_REAL_TYPE_AS_SELECT = 714,
  UHDM_RETURN_VALUE_VOID_FUNCTION = 715,
  UHDM_ILLEGAL_DEFAULT_VALUE = 716,
  UHDM_MULTIPLE_CONT_ASSIGN = 717,
  UHDM_ILLEGAL_WIRE_LHS = 718,
  UHDM_ILLEGAL_PACKED_DIMENSION = 719,
  UHDM_NON_SYNTHESIZABLE = 720,
  UHDM_ENUM_CONST_SIZE_MISMATCH = 721,
  UHDM_DIVIDE_BY_ZERO = 722,
  UHDM_INTERNAL_ERROR_OUT_OF_BOUND = 723,
  UHDM_UNDEFINED_USER_FUNCTION = 724,
  UHDM_UNRESOLVED_HIER_PATH = 725,
  UHDM_UNDEFINED_VARIABLE = 726,
  UHDM_INVALID_CASE_STMT_VALUE = 727,
  UHDM_UNSUPPORTED_TYPESPEC = 728,
  UHDM_UNRESOLVED_PROPERTY = 729,
  UHDM_NON_TEMPORAL_SEQUENCE_USE = 730,
  UHDM_NON_POSITIVE_VALUE = 731,
  UHDM_SIGNED_UNSIGNED_PORT_CONN = 732,
  UHDM_FORCING_UNSIGNED_TYPE = 733,
  UHDM_NON_CONSTANT_EXPRESSION = 734,
  UHDM_INVALID_ENUM_BASE_TYPE = 735,
  UHDM_ILLEGAL_UNPACKED_ARRAY_ASSIGN = 736,
  UHDM_UNDECLARED_IDENTIFIER = 737,
  UHDM_UNDEFINED_TASK_FUNC = 738,
  UHDM_ENUM_ASSIGN_INCOMPATIBLE = 739,
  UHDM_UNKNOWN_BITS_VALUE = 740,
  UHDM_TF_ARG_COUNT = 741,
  UHDM_PATTERN_ELEMENT_COUNT = 742,
  UHDM_ENUM_DUPLICATE_VALUE = 743,
  UHDM_SCOPE_NAME_CLASH = 744,
  UHDM_EMPTY_CONCATENATION = 745,
  UHDM_PACKED_MEMBER_NOT_INTEGRAL = 746,
  UHDM_RECURSIVE_TYPE = 747,
  UHDM_NO_PACKAGE_MEMBER = 748,
  UHDM_TASK_CALLED_AS_FUNCTION = 749,
  UHDM_IMPORTED_NAME_IN_HIER_PATH = 750,
  UHDM_VARIABLE_ON_INOUT = 751,
  UHDM_NOT_ASSIGNABLE = 752,
  UHDM_INVALID_OPERAND_TYPE = 753,
  UHDM_VOID_FUNCTION_VALUE = 754,
  UHDM_EVENT_AS_VALUE = 755,
  UHDM_INCOMPATIBLE_CLASS_HANDLE = 756,
  UHDM_ILLEGAL_CLASS_NEW = 757,
  UHDM_NON_CONSTANT_PROC_CONT_SELECT = 758,
  UHDM_VARIABLE_MULTIPLE_DRIVERS = 759,
  UHDM_TOO_MANY_INDICES = 760,
  UHDM_PATTERN_TO_SCALAR = 761,
  UHDM_UNDEFINED_TYPE = 762,
  UHDM_ENUM_NAME_REDECLARED = 763,
  UHDM_STREAM_TOO_WIDE = 764,
  UHDM_FORK_IN_FUNCTION = 765,
  UHDM_RETURN_IN_FORK = 766,
  UHDM_ILLEGAL_MEMBER_ACCESS = 767,
  UHDM_GATE_ARRAY_TERMINAL_WIDTH = 768
};

#ifndef SWIG
/// Receives the errors UHDM reports: the error code, the message, and up
/// to two objects involved (either may be nullptr). Set one with
/// Serializer::SetErrorHandler().
typedef std::function<void(ErrorType errType, const std::string&,
                           const any* object1, const any* object2)>
    ErrorHandler;

/// The handler a Serializer starts with: prints the message on std::cerr.
void DefaultErrorHandler(ErrorType errType, const std::string& errorMsg,
                         const any* object1, const any* object2);

template <typename T>
class FactoryT;
#endif

/// Makes, owns, saves and restores the UHDM objects of one or more
/// designs. A .uhdm file is a packed Cap'n Proto message; Save() writes one
/// and Restore() reads one.
///
/// Every object is made by one of the Make functions below (one per
/// concrete class, e.g. MakeModule_inst(), and one per vector type, e.g.
/// MakeModule_instVec()) and is owned by the Serializer: never `delete`
/// one. Objects live until the Serializer is destroyed, Purge()d or
/// Restore()d again, or until Erase() or GarbageCollect() drops them; the
/// Serializer must outlive every pointer into it.
///
/// \code
/// Serializer serializer;
/// std::vector<vpiHandle> designs =
///     serializer.Restore(std::string("slpp_all/surelog.uhdm"));
/// const design* d = UhdmDesignFromVpiHandle(designs[0]);
/// serializer.Save(std::string("out.uhdm"));
/// \endcode
///
/// The path overloads take a std::string or a std::filesystem::path; a bare
/// string literal is ambiguous between the two.
class Serializer final {
 public:
#ifndef SWIG
  // Object -> index table for Save(): a sorted vector, ~16 bytes per
  // object where a std::map costs ~64 -- GBs on a design with tens of
  // millions of objects.  Call sort() after the last emplace(); a pointer
  // emplaced twice keeps its first index (stable sort + lower_bound).
  /// A map from object to index: what AllObjects() returns and what Save()
  /// numbers the objects with. find() returns end() for an object that is
  /// not in it.
  class IdMap {
   public:
    using value_type = std::pair<const BaseClass*, uint32_t>;
    using const_iterator = std::vector<value_type>::const_iterator;
    void emplace(const BaseClass* p, uint32_t i) { m_entries.emplace_back(p, i); }
    void sort() {
      std::stable_sort(m_entries.begin(), m_entries.end(),
                       [](const value_type& a, const value_type& b) { return a.first < b.first; });
      // UhdmIds are dense, so a table by id finds an entry without the binary
      // search (one lookup per object reference written: millions on a large
      // design).  An id shared or out of range falls back to the search.
      uint32_t maxId = 0;
      for (const value_type& e : m_entries) maxId = std::max(maxId, e.first->UhdmId());
      if (maxId < 4 * m_entries.size() + 1024) {
        m_byId.assign(static_cast<size_t>(maxId) + 1, kNoEntry);
        for (size_t i = 0; i < m_entries.size(); ++i) {
          uint32_t& slot = m_byId[m_entries[i].first->UhdmId()];
          slot = (slot == kNoEntry) ? static_cast<uint32_t>(i) : kShared;
        }
      } else {
        m_byId.clear();
      }
    }
    const_iterator find(const BaseClass* p) const {
      const uint32_t id = p->UhdmId();
      if (id < m_byId.size()) {
        const uint32_t i = m_byId[id];
        if (i == kNoEntry) return m_entries.cend();
        if (i != kShared && m_entries[i].first == p) return m_entries.cbegin() + i;
      }
      auto it = std::lower_bound(m_entries.cbegin(), m_entries.cend(), p,
                                 [](const value_type& a, const BaseClass* k) { return a.first < k; });
      return (it != m_entries.cend() && it->first == p) ? it : m_entries.cend();
    }
    const_iterator begin() const { return m_entries.cbegin(); }
    const_iterator end() const { return m_entries.cend(); }
    const_iterator cbegin() const { return m_entries.cbegin(); }
    const_iterator cend() const { return m_entries.cend(); }
    size_t size() const { return m_entries.size(); }
   private:
    static constexpr uint32_t kNoEntry = static_cast<uint32_t>(-1);
    static constexpr uint32_t kShared = static_cast<uint32_t>(-2);
    std::vector<value_type> m_entries;
    std::vector<uint32_t> m_byId;
  };
#endif
  static constexpr uint32_t kBadIndex = static_cast<uint32_t>(-1);
  /// The version of the .uhdm format, written by Save(). Restore() reads
  /// only files of this version; a file written by a UHDM with another
  /// format version gives no designs.
  static const uint32_t kVersion;

  /// Registers the Serializer in the list of live Serializers, which
  /// vpi_handle_by_name() searches when its scope is NULL (LiveDesigns()).
  Serializer();
  /// Deletes every object the Serializer owns (Purge()), and unregisters
  /// the Serializer.
  ~Serializer();
  Serializer(const Serializer&) = delete;
  Serializer& operator=(const Serializer&) = delete;

#ifndef SWIG
  /// The designs of every live Serializer: the Serializers in the order they
  /// were constructed, and the designs of each in the order they were made
  /// or restored. This is "the design" a NULL scope of vpi_handle_by_name()
  /// stands for. With one Serializer it is simply its designs; with several,
  /// pass a design handle as the scope to choose one.
  static std::vector<const design*> LiveDesigns();
  /// Calls `fn` on each design of LiveDesigns(), in the same order, until
  /// it returns true; returns whether one did. The list of live Serializers
  /// stays locked during the calls, so none of them is destroyed meanwhile
  /// (another thread's ~Serializer() waits). `fn` may make or destroy no
  /// Serializer on another thread that it waits for.
  static bool ForEachLiveDesign(const std::function<bool(const design*)>& fn);
#endif

#ifndef SWIG
  /// Writes the designs to the file `filepath`. Runs GarbageCollect()
  /// first unless it is disabled (SetGCEnabled()), so only what the
  /// designs reach is written, and the rest is deleted.
  void Save(const std::filesystem::path& filepath);
  void Save(const std::string& filepath);
  // Serialize to / restore from any stream instead of a file -- e.g. a
  // std::stringstream to keep the model in memory (chipsalliance/UHDM#902).
  // Same packed format as the file overloads: what Save(strm) writes,
  // Restore(path) reads once written to disk, and vice versa.
  /// Save() to a stream.
  void Save(std::ostream& strm);
  /// Restore() from a stream.
  const std::vector<vpiHandle> Restore(std::istream& strm);
  // Adds a saved model to this one, keeping every object this serializer
  // already holds (Restore() purges them first); returns the designs read.
  // Precompiled libraries are linked into a design this way.
  /// Like Restore(), but keeps the objects already held. Returns only the
  /// designs read from the file; no designs when the file cannot be
  /// opened.
  const std::vector<vpiHandle> RestoreAppend(
      const std::filesystem::path& filepath);
  const std::vector<vpiHandle> RestoreAppend(const std::string& filepath);
  const std::vector<vpiHandle> RestoreAppend(std::istream& strm);
  /// Deletes every object, vector and symbol the Serializer owns. Every
  /// pointer into it becomes dangling.
  void Purge();

  /// Enables (the default) or disables GarbageCollect(), including the one
  /// Save() runs.
  void SetGCEnabled(bool enabled) { m_enableGC = enabled; }
  /// Deletes every object that no design reaches (walking the designs with
  /// a UhdmListener). Pointers to the deleted objects become dangling. Does
  /// nothing when disabled with SetGCEnabled(false).
  void GarbageCollect();

  /// Replaces the handler errors are reported to (DefaultErrorHandler()
  /// by default).
  void SetErrorHandler(ErrorHandler handler) { m_errorHandler = handler; }
  /// The current error handler; call it to report an error.
  ErrorHandler GetErrorHandler() { return m_errorHandler; }

  /// Every object the Serializer holds, reachable or not, each mapped to
  /// its position (from 1) among the objects of its class. Builds a table
  /// over the whole design: costly on a large one (see ForEachObject()).
  IdMap AllObjects() const;

  // Calls `fn` on every live object of exactly `type`, in creation order.
  // Unlike AllObjects(), this walks only that type's factory and allocates
  // nothing -- AllObjects() builds a table over EVERY object of the design,
  // which is gigabytes on a large elaborated design.  `fn` must not create
  // or erase objects of `type` (that would invalidate the walk).
  /// Calls `fn` on each object of exactly class `type`, in creation order,
  /// without allocating. `fn` must not make or erase objects of `type`.
  void ForEachObject(UHDM_OBJECT_TYPE type,
                     const std::function<void(BaseClass*)>& fn) const;
#endif

  /// Reads a .uhdm file, after purging every object the Serializer held.
  /// \return a new handle (see vpi_uhdm.h) for each design read; none when
  /// the file was written with another format version (kVersion). Get the
  /// design of a handle with UhdmDesignFromVpiHandle().
  const std::vector<vpiHandle> Restore(const std::filesystem::path& filepath);
  const std::vector<vpiHandle> Restore(const std::string& filepath);
  // Objects per type.  `reachableOnly`: only those reachable from the
  // designs (what GarbageCollect keeps and Save writes), not the
  // temporaries still held by the factories -- how many of those an
  // elaboration creates varies with the compiler and its standard library.
  /// The number of objects of each class, keyed by class name (e.g.
  /// "module_inst").
  std::map<std::string, uint32_t, std::less<>> ObjectStats(
      bool reachableOnly = false) const;
  /// Prints ObjectStats() to `strm`, one line per class with objects,
  /// between header and footer lines that include `infoText`.
  void PrintStats(std::ostream& strm, std::string_view infoText,
                  bool reachableOnly = false) const;

#ifndef SWIG
 private:
  void BuildMessage(::capnp::MessageBuilder& message);
  const std::vector<vpiHandle> RestoreFrom(::capnp::MessageReader& message,
                                          bool append = false);

  // While restoring: the index in each factory of its first restored object,
  // this serializer's id of each saved symbol, and what the saved object ids
  // are moved by.  All zero/identity but for a RestoreAppend.
  static constexpr uint32_t kMaxObjectType = <MAX_OBJECT_TYPE>;
  std::vector<uint32_t> m_restoreBase;
  std::vector<SymbolId> m_restoreSymbols;
  uint32_t m_restoreIdBase = 0;
  uint32_t RestoreIndex(UHDM_OBJECT_TYPE type, uint32_t index) const {
    return m_restoreBase[static_cast<uint32_t>(type)] + index;
  }
  std::string_view RestoreSymbol(RawSymbolId id) const;

  template <typename T>
  T* Make(FactoryT<T>* const factory);

  template <typename T>
  void Make(FactoryT<T>* const factory, uint32_t count);

  template <typename T>
  std::vector<T*>* Make(FactoryT<std::vector<T*>>* const factory);

 public:
  /// \name Factory functions
  /// One Make function per concrete class (e.g. MakeModule_inst()) and one
  /// per vector type (e.g. MakeModule_instVec()), plus MakeAnyVec(). Each
  /// returns a new, empty object owned by the Serializer, with its
  /// Serializer and a fresh UhdmId set. Abstract classes have none.
  /// @{
  <FACTORY_FUNCTION_DECLARATIONS> std::vector<any*>* MakeAnyVec() {
    return anyVectMaker.Make();
  }
  /// @}

  /// Interns `symbol` in the symbol table (SymbolFactory::Make()); the
  /// empty string gives the bad id.
  SymbolId MakeSymbol(std::string_view symbol);
  // The id of `value` in the symbol table.  `stored` is the id the object
  // holds the property under: when the getter returned that symbol's own
  // storage it IS the id, and the string is not hashed again.  Any other
  // value (computed, or not stored) is registered as usual.
  /// The symbol id of `value`, reusing `stored` when it already names it;
  /// used when saving.
  SymbolId SaveSymbol(SymbolId stored, std::string_view value) {
    if (stored) {
      const std::string_view s = symbolMaker.GetSymbol(stored);
      if (s.data() == value.data() && s.size() == value.size()) return stored;
    }
    return symbolMaker.Make(value);
  }
  /// The text of the symbol `id`; "" for the bad id.
  std::string_view GetSymbol(SymbolId id) const;
  /// The id of `symbol`, or the bad id when it is not in the table.
  SymbolId GetSymbolId(std::string_view symbol) const;

  /// A new handle on `object`, of UHDM type `type` (normally
  /// object->UhdmType()), for the VPI routines and VpiListener, e.g.
  /// `MakeUhdmHandle(uhdmdesign, d)`. The caller releases it with
  /// vpi_release_handle().
  vpiHandle MakeUhdmHandle(UHDM_OBJECT_TYPE type, const void* object);

  /// Deletes the object `p`, which this Serializer must have made. It is
  /// not removed from the objects that point to it: clear those first.
  /// \return true when the object was deleted, and for nullptr.
  bool Erase(const BaseClass* p);

 private:
  struct SaveAdapter;
  friend struct SaveAdapter;

  struct RestoreAdapter;
  friend struct RestoreAdapter;

 private:
  BaseClass* GetObject(uint32_t objectType, uint32_t index) const;

  uint64_t m_version = 0;
  uint32_t m_objId = 0;
  bool m_enableGC = true;
  ErrorHandler m_errorHandler = DefaultErrorHandler;

  VectorOfanyFactory anyVectMaker;
  SymbolFactory symbolMaker;
  uhdm_handleFactory uhdm_handleMaker;
<FACTORY_DATA_MEMBERS>
#endif
};
};  // namespace UHDM

#endif
