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
 * File:   BaseClass.h
 * Author:
 *
 * Created on December 14, 2019, 10:03 PM
 */

/// \file BaseClass.h
/// The root of the UHDM object model: BaseClass (alias `any`), which every
/// generated class derives from, the contexts passed to DeepClone() and
/// Compare(), and the factory template the Serializer allocates objects with.
/// It also declares the any_cast() family of casts. Included by every
/// generated class header and by `uhdm/uhdm.h`; include it directly only
/// when you need these declarations without the generated classes.
#ifndef UHDM_BASE_CLASS_H
#define UHDM_BASE_CLASS_H

#include <uhdm/RTTI.h>
#include <uhdm/SymbolFactory.h>
#include <uhdm/uhdm_types.h>

#include <deque>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <variant>
#include <vector>

namespace UHDM {
class BaseClass;
class Serializer;
#ifndef SWIG
static inline constexpr std::string_view kEmpty("");
#endif

// The objects a walk has visited.  A walk over a whole design visits
// millions of objects, and a hash set of them was most of the cost of the
// Serializer's garbage collection (12% of a 16K-instance save).  Past a few
// thousand members the set is a bitmap over UhdmId (dense: the Serializer
// numbers every object it makes, and a clone keeps the id of its slot);
// a small walk, as most are, keeps the hash set and never pays for a bitmap
// sized to the design.  The members are also kept in order of insertion,
// for iteration.  Used by UhdmListener and VpiListener.  find() answers
// membership only: it returns end() exactly when the object is absent.
/// The set of objects a listener walk has visited (UhdmListener,
/// VpiListener). It has the subset of the std::set interface those walks
/// use; iteration is in insertion order. find() only tells membership: it
/// returns end() when the object is absent, and some other iterator, not
/// necessarily pointing at the object, when it is present.
class VisitedSet {
 public:
  typedef const BaseClass* value_type;
  typedef const BaseClass* key_type;
  typedef std::vector<const BaseClass*>::const_iterator const_iterator;
  typedef const_iterator iterator;

  /// Adds `object` if absent. The bool is true when it was added; the
  /// iterator is meaningful only in that case.
  std::pair<iterator, bool> insert(const BaseClass* object) {
    if (contains(object)) return {members_.end(), false};
    add(object);
    return {members_.end() - 1, true};
  }
  /// Same as insert().
  std::pair<iterator, bool> emplace(const BaseClass* object) {
    return insert(object);
  }
  /// end() when `object` is absent; otherwise an iterator that is not end().
  iterator find(const BaseClass* object) const {
    return contains(object) ? members_.begin() : members_.end();
  }
  /// 1 when `object` is in the set, 0 otherwise.
  size_t count(const BaseClass* object) const {
    return contains(object) ? 1 : 0;
  }
  /// True when `object` is in the set.
  bool contains(const BaseClass* object) const;
  /// Iterates over the members in the order they were inserted.
  iterator begin() const { return members_.begin(); }
  iterator end() const { return members_.end(); }
  size_t size() const { return members_.size(); }
  bool empty() const { return members_.empty(); }
  /// Removes every member.
  void clear() {
    members_.clear();
    small_.clear();
    bits_.clear();
    noid_.clear();
    dense_ = false;
  }

 private:
  static constexpr size_t kDenseAt = 4096;
  void add(const BaseClass* object);
  void mark(const BaseClass* object);
  std::vector<const BaseClass*> members_;
  std::unordered_set<const BaseClass*> small_;  // until kDenseAt members
  std::vector<uint64_t> bits_;                  // after: a bit per UhdmId
  std::unordered_set<const BaseClass*> noid_;   // after: objects with no id
  bool dense_ = false;
};

#ifdef STANDARD_VPI
typedef std::set<vpiHandle> VisitedContainer;
#else
/// The visited set of the listeners: a VisitedSet, or a set of handles in a
/// build with STANDARD_VPI defined.
typedef VisitedSet VisitedContainer;
#endif
/// An ordered set of objects, e.g. the objects a Compare() has entered.
typedef std::set<const BaseClass*> AnySet;

/// Base class for application data attached to an object with
/// BaseClass::Data(). Derive from it to hang your own data on UHDM objects.
/// UHDM neither deletes it nor writes it to a .uhdm file: the application
/// owns it.
class ClientData {
 public:
  virtual ~ClientData() = default;
};

/// State shared by one DeepClone() call tree. A clone is made by, and owned
/// by, `m_serializer`. In practice pass an ElaboratorContext
/// (`uhdm/ElaboratorListener.h`), which derives from this class: the
/// generated DeepClone() code uses its elaborator to bind the copied
/// references, so cloning with a plain CloneContext is not supported.
/// Not copyable.
class CloneContext : public RTTI {
  UHDM_IMPLEMENT_RTTI(CloneContext, RTTI)

 public:
  /// `serializer` makes, and owns, every object the clone creates.
  CloneContext(Serializer* serializer) : m_serializer(serializer) {}
  virtual ~CloneContext() = default;

  /// The Serializer the clones are made in.
  Serializer* const m_serializer = nullptr;

 private:
  CloneContext(const CloneContext& rhs) = delete;
  CloneContext& operator=(const CloneContext& rhs) = delete;
};

/// State of one BaseClass::Compare() call tree. Create one per comparison.
/// After a non-zero result, `m_failedLhs` and `m_failedRhs` point at the
/// objects where the two trees first differed (one of them may be nullptr
/// when only one side has the object). Not copyable.
class CompareContext : public RTTI {
  UHDM_IMPLEMENT_RTTI(CompareContext, RTTI)

 public:
  CompareContext() = default;
  virtual ~CompareContext() = default;

  /// The objects already compared; each is compared once, which also stops
  /// the walk on cycles.
  AnySet m_visited;
  /// The left-hand object at the first difference, or nullptr.
  const BaseClass* m_failedLhs = nullptr;
  /// The right-hand object at the first difference, or nullptr.
  const BaseClass* m_failedRhs = nullptr;

 private:
  CompareContext(const CompareContext& rhs) = delete;
  CompareContext& operator=(const CompareContext& rhs) = delete;
};

/// The root of every UHDM class; `UHDM::any` is an alias of it. It holds
/// what every object has: its Serializer, its UhdmId, its parent and its
/// source location. It also declares the virtual members the VPI layer
/// (vpi_user.cpp) and the tools call on any object.
///
/// Objects are made only by a Serializer (e.g. MakeModule_inst()), which
/// owns them: never `new` or `delete` one. An object lives until its Serializer
/// is destroyed, purged or restored again, or the object is erased
/// (Serializer::Erase(), Serializer::GarbageCollect()).
///
/// To test or change the class of an object, use UhdmType() for an exact
/// class test and any_cast() or Cast() (RTTI.h) to cast to a class or to an
/// abstract base, not `dynamic_cast`. The setters of this class return true.
class BaseClass : public RTTI {
  UHDM_IMPLEMENT_RTTI(BaseClass, RTTI)
  friend Serializer;

 public:
  // Use implicit constructor to initialize all members
  // BaseClass()

  virtual ~BaseClass() = default;

  /// The Serializer that made, and owns, this object.
  Serializer* GetSerializer() const { return serializer_; }

  /// The id the Serializer numbered this object with when it made it
  /// (from 1, unique among the objects it made). A clone gets an id of its
  /// own. 0 when the object was not made by a Serializer.
  uint32_t UhdmId() const { return uhdmId_; }
  bool UhdmId(uint32_t data) {
    uhdmId_ = data;
    return true;
  }

  /// The object this one belongs to, or nullptr (e.g. for a design).
  /// An object shared by several owners, such as a typespec in the
  /// elaborated tree, names one of them only.
  BaseClass* VpiParent() { return vpiParent_; }
  const BaseClass* VpiParent() const { return vpiParent_; }
  /// The parent cast to `T`: nullptr when there is no parent or when it is
  /// not a `T` (or a subclass of it).
  template <typename T>
  T* VpiParent() {
    return (vpiParent_ == nullptr) ? nullptr : vpiParent_->template Cast<T*>();
  }
  template <typename T>
  const T* VpiParent() const {
    return (vpiParent_ == nullptr) ? nullptr
                                   : vpiParent_->template Cast<const T*>();
  }
  /// Sets the parent. It does not add this object to any member of the
  /// parent: set that member as well.
  bool VpiParent(BaseClass* data) {
    vpiParent_ = data;
    return true;
  }

  /// The source file of the object, "" when unknown. The text is stored in
  /// the Serializer's symbol table: the view stays valid as long as the
  /// Serializer holds it.
  std::string_view VpiFile() const;
  /// Sets the source file. Requires the object to have a Serializer.
  bool VpiFile(std::string_view data);

  /// First line of the object in VpiFile(), from 1; 0 when unknown.
  uint32_t VpiLineNo() const { return vpiLineNo_; }
  bool VpiLineNo(uint32_t data) {
    vpiLineNo_ = data;
    return true;
  }

  /// First column of the object on VpiLineNo(); 0 when unknown.
  uint32_t VpiColumnNo() const { return vpiColumnNo_; }
  bool VpiColumnNo(uint32_t data) {
    vpiColumnNo_ = data;
    return true;
  }

  /// Last line of the object in VpiFile(); 0 when unknown.
  uint32_t VpiEndLineNo() const { return vpiEndLineNo_; }
  bool VpiEndLineNo(uint32_t data) {
    vpiEndLineNo_ = data;
    return true;
  }

  /// End column of the object on VpiEndLineNo(); 0 when unknown.
  uint32_t VpiEndColumnNo() const { return vpiEndColumnNo_; }
  bool VpiEndColumnNo(uint32_t data) {
    vpiEndColumnNo_ = data;
    return true;
  }

  /// The name of the object. "" here; classes that have a name override
  /// it, so it can be called on any object without a cast.
  virtual std::string_view VpiName() const { return kEmpty; }
  /// The definition name (e.g. the module name of a module_inst). ""
  /// unless the class stores one.
  virtual std::string_view VpiDefName() const { return kEmpty; }

  /// The VPI object type constant of the class, e.g. vpiModule or vpiRefObj
  /// (vpi_user.h, sv_vpi_user.h, uhdm_vpi_user.h).
  virtual uint32_t VpiType() const = 0;
  /// The UHDM class of the object, e.g. uhdmmodule_inst
  /// (`uhdm/uhdm_types.h`). Always a concrete class, never an abstract one.
  virtual UHDM_OBJECT_TYPE UhdmType() const = 0;

  /// The application data attached to the object, or nullptr. See
  /// ClientData; the object does not own it.
  ClientData* Data() { return clientData_; }
  const ClientData* Data() const { return clientData_; }
  /// Attaches application data. The previous data, if any, is not deleted.
  void Data(ClientData* data) { clientData_ = data; }

  // TODO: Make the next three functions pure-virtual after transition to pygen.
  /// The first object among the members of this object whose VpiName() is
  /// `name`, or nullptr. vpi_handle_by_name() tries it first, before a
  /// hierarchical name.
  virtual const BaseClass* GetByVpiName(std::string_view name) const;

  /// The members of this object for the VPI relation `type` (e.g.
  /// vpiParent, vpiTypespec). Used by vpi_handle() and vpi_iterate().
  /// \return the object of a relation to one object (or nullptr), the UHDM
  /// type of a relation to many objects, and the vector of that relation
  /// (or nullptr). All three are null or zero when the class has no such
  /// relation.
  virtual std::tuple<const BaseClass*, UHDM_OBJECT_TYPE,
                     const std::vector<const BaseClass*>*>
  GetByVpiType(int32_t type) const;

  /// The value of a VPI property: an integer, or a C string for the
  /// string properties.
  typedef std::variant<int64_t, const char*> vpi_property_value_t;
  /// The value of the VPI property `property` (e.g. vpiLineNo, vpiName).
  /// Used by vpi_get() and vpi_get_str(). A string property that is empty,
  /// or a property the class does not have, gives the default value of the
  /// variant (integer 0).
  virtual vpi_property_value_t GetVpiPropertyValue(int32_t property) const;

  // Create a deep copy of this object.
  /// Deep copy of this object and of the objects it owns, made in the
  /// context's Serializer, with `parent` as the parent of the copy. Pass an
  /// ElaboratorContext as `context` (see CloneContext). The usual entry
  /// point is clone_tree() (`uhdm/clone_tree.h`). Some references (e.g. to a
  /// typespec or to an actual object) are rebound or shared rather than
  /// copied.
  virtual BaseClass* DeepClone(BaseClass* parent,
                               CloneContext* context) const = 0;

  /// Structural comparison with `other`: the type, the name, the definition
  /// name, then, in the generated overrides, the properties and members
  /// recursively. Source locations are not compared.
  /// \return 0 when equal; otherwise non-zero, with the first difference
  /// recorded in `context` (CompareContext::m_failedLhs and m_failedRhs).
  virtual int32_t Compare(const BaseClass* other,
                          CompareContext* context) const;

 protected:
  /// Copies the members of this class into `clone`; called by DeepClone().
  void DeepCopy(BaseClass* clone, BaseClass* parent,
                CloneContext* context) const;

  /// Builds the hierarchical name of the object from the names of its
  /// parents, up to the design. Used by the generated VpiFullName() getters.
  std::string ComputeFullName() const;

  void SetSerializer(Serializer* serial) { serializer_ = serial; }

  /// Compare() of two objects, either of which may be nullptr: 0 when both
  /// are nullptr, 1 or -1 (recorded in `context`) when only one is.
  static int32_t SafeCompare(const BaseClass* lhs, const BaseClass* rhs,
                             CompareContext* context) {
    if ((lhs != nullptr) && (rhs != nullptr)) {
      return lhs->Compare(rhs, context);
    } else if ((lhs != nullptr) && (rhs == nullptr)) {
      context->m_failedLhs = lhs;
      return 1;
    } else if ((lhs == nullptr) && (rhs != nullptr)) {
      context->m_failedRhs = rhs;
      return -1;
    }
    return 0;
  }

  /// Compare() of two member vectors, element by element, either of which
  /// may be nullptr; a nullptr vector equals an empty one. `lhs_obj` and
  /// `rhs_obj` are the objects holding them, recorded on a size mismatch.
  template <typename T>
  static int32_t SafeCompare(const BaseClass* lhs_obj,
                             const std::vector<T*>* lhs,
                             const BaseClass* rhs_obj,
                             const std::vector<T*>* rhs,
                             CompareContext* context) {
    if ((lhs != nullptr) && (rhs != nullptr)) {
      int32_t r = 0;
      if ((r = static_cast<int32_t>(lhs->size() - rhs->size())) != 0) {
        context->m_failedLhs = lhs_obj;
        context->m_failedRhs = rhs_obj;
        return 1;
      }
      for (size_t i = 0, n = lhs->size(); i < n; ++i) {
        if ((r = SafeCompare(lhs->at(i), rhs->at(i), context)) != 0) return r;
      }
    } else if ((lhs != nullptr) && !lhs->empty() && (rhs == nullptr)) {
      context->m_failedLhs = lhs_obj;
      return 1;
    } else if ((lhs == nullptr) && (rhs != nullptr) && !rhs->empty()) {
      context->m_failedRhs = rhs_obj;
      return -1;
    }
    return 0;
  }

 protected:
  Serializer* serializer_ = nullptr;
  ClientData* clientData_ = nullptr;

  BaseClass* vpiParent_ = nullptr;
  // uhdmId_ beside vpiFile_ (both 32 bits in a release build): the 32-bit
  // columns then fit the size the 16-bit ones had.
  uint32_t uhdmId_ = 0;
  SymbolId vpiFile_;

  uint32_t vpiLineNo_ = 0;
  uint32_t vpiEndLineNo_ = 0;
  // 32 bits: generated RTL writes lines far longer than 65535 bytes.
  uint32_t vpiColumnNo_ = 0;
  uint32_t vpiEndColumnNo_ = 0;
};

/// The allocator of one class (or one vector type) inside a Serializer:
/// the Serializer has one per concrete class, e.g. a module_instFactory,
/// and one per vector type. Only the Serializer can reach the objects; use
/// the Make functions of the Serializer, not a factory.
template <typename T>
class FactoryT final {
  friend Serializer;
  // TODO: make this an arena: iinstead of pointers, store the
  // objects directly with placement-new'ed object using emplace_back()
  // One less indirection and a lot less overhead.
  // (dqque guarantees pointer stability; however, we'd need to
  // do something special in Erase() - can't re-arrange).
  typedef std::deque<T*> objects_t;

 public:
  /// Allocates an object the factory owns. The Make functions of the
  /// Serializer also set its Serializer and UhdmId, which this does not.
  T* Make() {
    T* obj = new T;
    objects_.push_back(obj);
    return obj;
  }

  /// Deletes `obj` if this factory made it. \return true when it did.
  /// Linear in the number of objects of the factory.
  bool Erase(const T* obj) {
    for (typename objects_t::const_iterator itr = objects_.begin();
         itr != objects_.end(); ++itr) {
      if ((*itr) == obj) {
        delete obj;
        objects_.erase(itr);
        return true;
      }
    }
    return false;
  }

  /// Deletes every object not in `container` (which needs find() and
  /// end()); used by Serializer::GarbageCollect().
  template <typename Container>
  void EraseIfNotIn(const Container& container) {
    objects_t keepers;
    for (typename objects_t::reference obj : objects_) {
      if (container.find(obj) == container.end()) {
        delete obj;
      } else {
        keepers.emplace_back(obj);
      }
    }
    keepers.swap(objects_);
  }

  /// Adds each object to `table` with consecutive indices from `index`.
  template <typename Table>
  void MapToIndex(Table& table, uint32_t index = 1) const {
    for (typename objects_t::const_reference obj : objects_) {
      table.emplace(obj, index++);
    }
  }

  /// Deletes every object of the factory.
  void Purge() {
    for (typename objects_t::reference obj : objects_) {
      delete obj;
    }
    objects_.clear();
  }

 private:
  objects_t objects_;
};

/// The factory of the vectors of `any` objects (Serializer::MakeAnyVec()).
typedef FactoryT<std::vector<BaseClass*>> VectorOfBaseClassFactory;
typedef FactoryT<std::vector<BaseClass*>> VectorOfanyFactory;
}  // namespace UHDM

/// clonecontext_cast: casts a CloneContext pointer to a subclass, e.g.
/// ElaboratorContext; nullptr when the context is not of that class.
UHDM_IMPLEMENT_RTTI_CAST_FUNCTIONS(clonecontext_cast, UHDM::CloneContext)
/// comparecontext_cast: casts a CompareContext pointer to a subclass;
/// nullptr when the context is not of that class.
UHDM_IMPLEMENT_RTTI_CAST_FUNCTIONS(comparecontext_cast, UHDM::CompareContext)
/// any_cast: casts an object to a UHDM class or abstract base, e.g.
/// `any_cast<const expr*>(obj)`. Returns nullptr when `obj` is nullptr or
/// is not of that class (or a subclass). Use it instead of `dynamic_cast`.
UHDM_IMPLEMENT_RTTI_CAST_FUNCTIONS(any_cast, UHDM::BaseClass)

#endif
