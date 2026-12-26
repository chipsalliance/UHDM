/// \file RTTI.h
/// The run-time type information of UHDM: a light replacement for C++ RTTI
/// and `dynamic_cast`, which works on every class deriving from RTTI
/// (BaseClass, the clone and compare contexts). Each class gets a type id
/// hashed from its name at compile time and the list of the ids of its
/// ancestors, so a cast is a short search of that list. Included by
/// BaseClass.h; use the casts any_cast() and RTTI::Cast() rather than the
/// macros, which the generated classes use.
#ifndef UHDM_RTTI_H
#define UHDM_RTTI_H

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>


namespace UHDM
{
  // Ref: https://gist.github.com/klemens-morgenstern/b75599292667a4f53007
  /// Implementation details of RTTI: compile-time array joining and the
  /// FNV-1a hash of the class names. Not for use outside this header.
  namespace internal
  {
    template<std::size_t ... Size>
    struct num_tuple {};

    template<std::size_t Prepend, typename T>
    struct appender {};

    template<std::size_t Prepend, std::size_t ... Sizes>
    struct appender<Prepend, num_tuple<Sizes...>>
    {
      using type = num_tuple<Prepend, Sizes...>;
    };

    template<std::size_t Size, std::size_t Counter = 0>
    struct counter_tuple
    {
      using type = typename appender<Counter, typename counter_tuple<Size, Counter + 1>::type>::type;
    };

    template<std::size_t Size>
    struct counter_tuple<Size, Size>
    {
      using type = num_tuple<>;
    };

    template<typename T, std::size_t LL, std::size_t RL, std::size_t ... LLs, std::size_t ... RLs>
    constexpr std::array<T, LL + RL> join(
      const std::array<T, LL> rhs, const std::array<T, RL> lhs,
      num_tuple<LLs...>, num_tuple<RLs...>)
    {
      return { rhs[LLs]..., lhs[RLs]... };
    }

    template<typename T, std::size_t LL, std::size_t RL>
    constexpr std::array<T, LL + RL> join(std::array<T, LL> rhs, std::array<T, RL> lhs)
    {
      return join(
        rhs, lhs,
        typename counter_tuple<LL>::type(),
        typename counter_tuple<RL>::type());
    }

    static constexpr uint32_t kFNV1aSeed32 = 0x811C9DC5;
    static constexpr uint32_t kFNV1aPrime32 = 0x01000193;

    inline constexpr uint32_t RTTIHash(const char *const str, uint32_t hash) noexcept
    {
      return (*str == '\0')
        ? hash
        : RTTIHash(str + 1, (hash ^ static_cast<uint32_t>(*str)) * kFNV1aPrime32);
    }
  }

  /// The root of the UHDM run-time type information. A class takes part by
  /// deriving from RTTI (directly or not) and expanding UHDM_IMPLEMENT_RTTI
  /// in its body. Use Cast() to test and cast in one step.
  class RTTI
  {
  protected:
    typedef uint32_t typeid_t;
    typedef RTTI thistype_t;
    static constexpr typeid_t kTypeId = internal::RTTIHash("RTTI", internal::kFNV1aSeed32);
    static constexpr std::array<typeid_t, 1> kTypeIds{ kTypeId };

  protected:
    RTTI() = default;

  public:
    virtual ~RTTI() = default;

  protected:
    virtual typeid_t GetTypeId() const = 0;
    virtual void *AsOfType(typeid_t tid) = 0;
    virtual const void *AsOfType(typeid_t tid) const = 0;
    virtual const typeid_t *GetTypeIds(size_t &count) const = 0;

    inline void *AsOfTypeRecurse(typeid_t tid)
    {
      return (tid == RTTI::kTypeId) ? static_cast<void *>(this) : nullptr;
    }

    inline const void *AsOfTypeRecurse(typeid_t tid) const
    {
      return (tid == RTTI::kTypeId) ? static_cast<const void *>(this) : nullptr;
    }

    inline bool IsOfType(typeid_t tid) const
    {
      size_t count = 0;
      const typeid_t *const typeIds = GetTypeIds(count);
      for (size_t i = 0, j = count - 1; i <= j; ++i, --j)
      {
        if ((typeIds[i] == tid) || (typeIds[j] == tid))
          return true;
      }

      return false;
    }

  public:
    /// Casts this object to `I` (a pointer type or a class) through the
    /// class's AsOfType(): the cast for classes with several bases
    /// (UHDM_IMPLEMENT_RTTI_2_BASES), where the address of the base may
    /// differ. nullptr when the object is not of that class.
    template<
      typename I,
      typename T = typename std::remove_pointer<I>::type,
      typename = typename std::enable_if<std::is_base_of<RTTI, T>::value>::type>
    inline T *VirtualCast()
    {
      return IsOfType(T::kTypeId) ? static_cast<T *>(AsOfType(T::kTypeId)) : nullptr;
    }

    template<
      typename I,
      typename T = typename std::remove_pointer<I>::type,
      typename = typename std::enable_if<std::is_base_of<RTTI, T>::value>::type>
    inline const T *VirtualCast() const
    {
      return IsOfType(T::kTypeId) ? static_cast<const T *>(AsOfType(T::kTypeId)) : nullptr;
    }

    /// Casts this object to `I` (a pointer type or a class), e.g.
    /// `obj->Cast<const expr*>()`. nullptr when the object is not of that
    /// class or of a subclass of it. Same result as any_cast(), which also
    /// accepts a nullptr object.
    template<
      typename I,
      typename T = typename std::remove_pointer<I>::type,
      typename = typename std::enable_if<std::is_base_of<RTTI, T>::value>::type>
    inline T *Cast()
    {
      return IsOfType(T::kTypeId) ? static_cast<T *>(this) : nullptr;
    }

    template<
      typename I,
      typename T = typename std::remove_pointer<I>::type,
      typename = typename std::enable_if<std::is_base_of<RTTI, T>::value>::type>
    inline const T *Cast() const
    {
      return IsOfType(T::kTypeId) ? static_cast<const T *>(this) : nullptr;
    }
  };

  inline RTTI::typeid_t RTTI::GetTypeId() const
  {
    return RTTI::kTypeId;
  }

  inline const RTTI::typeid_t *RTTI::GetTypeIds(size_t &count) const
  {
    count = kTypeIds.size();
    return kTypeIds.data();
  }

  inline void *RTTI::AsOfType(typeid_t tid)
  {
    return AsOfTypeRecurse(tid);
  }

  inline const void *RTTI::AsOfType(typeid_t tid) const
  {
    return AsOfTypeRecurse(tid);
  }

} // namespace UHDM

/// Expanded in the body of a class `classType` with the single base
/// `baseType` to give it its type id and its RTTI overrides. It ends in a
/// private section.
#define UHDM_IMPLEMENT_RTTI(classType, baseType)                                                                  \
  public:                                                                                                         \
    typedef classType thistype_t;                                                                                 \
    typedef baseType basetype_t;                                                                                  \
    static constexpr typeid_t kTypeId = UHDM::internal::RTTIHash("/" #classType, basetype_t::kTypeId);            \
    static constexpr auto kTypeIds = UHDM::internal::join(                                                        \
      std::array<typeid_t, 1>{thistype_t::kTypeId}, basetype_t::kTypeIds);                                        \
  protected:                                                                                                      \
    friend class UHDM::RTTI;                                                                                      \
    inline virtual RTTI::typeid_t GetTypeId() const override { return thistype_t::kTypeId; }                      \
    inline virtual const RTTI::typeid_t *GetTypeIds(size_t &count) const override                                 \
    { count = thistype_t::kTypeIds.size(); return thistype_t::kTypeIds.data(); }                                  \
    inline void *AsOfTypeRecurse(typeid_t tid)                                                                    \
    { return (tid == thistype_t::kTypeId) ? static_cast<void *>(this) : basetype_t::AsOfTypeRecurse(tid); }       \
    inline const void *AsOfTypeRecurse(typeid_t tid) const                                                        \
    { return (tid == thistype_t::kTypeId) ? static_cast<const void *>(this) : basetype_t::AsOfTypeRecurse(tid); } \
    inline virtual void *AsOfType(typeid_t tid) override { return thistype_t::AsOfTypeRecurse(tid); }             \
    inline virtual const void *AsOfType(typeid_t tid) const override { return thistype_t::AsOfTypeRecurse(tid); } \
  private:

/// UHDM_IMPLEMENT_RTTI for a class with two RTTI bases. Cast objects of
/// such a class with VirtualCast().
#define UHDM_IMPLEMENT_RTTI_2_BASES(classType, baseType1, baseType2)                                                            \
  public:                                                                                                                       \
    typedef classType thistype_t;                                                                                               \
    typedef baseType1 base1type_t;                                                                                              \
    typedef baseType2 base2type_t;                                                                                              \
    static constexpr typeid_t kTypeId = UHDM::internal::RTTIHash("/" #classType, base1type_t::kTypeId ^ base2type_t::kTypeId);  \
    static constexpr auto kTypeIds = UHDM::internal::join(                                                                      \
      std::array<typeid_t, 1>{thistype_t::kTypeId},                                                                             \
      UHDM::internal::join(base1type_t::kTypeIds, base2type_t::kTypeIds));                                                      \
  protected:                                                                                                                    \
    friend class UHDM::RTTI;                                                                                                    \
    inline virtual RTTI::typeid_t GetTypeId() const override { return thistype_t::kTypeId; }                                    \
    inline virtual const RTTI::typeid_t *GetTypeIds(size_t &count) const override                                               \
    { count = thistype_t::kTypeIds.size(); return thistype_t::kTypeIds.data(); }                                                \
    inline void *AsOfTypeRecurse(typeid_t tid) {                                                                                \
      void *p = nullptr;                                                                                                        \
      if (tid == thistype_t::kTypeId) p = static_cast<void *>(this);                                                            \
      if (p == nullptr) p = base1type_t::AsOfTypeRecurse(tid);                                                                  \
      if (p == nullptr) p = base2type_t::AsOfTypeRecurse(tid);                                                                  \
      return p;                                                                                                                 \
    }                                                                                                                           \
    inline const void *AsOfTypeRecurse(typeid_t tid) const {                                                                    \
      const void *p = nullptr;                                                                                                  \
      if (tid == thistype_t::kTypeId) p = static_cast<const void *>(this);                                                      \
      if (p == nullptr) p = base1type_t::AsOfTypeRecurse(tid);                                                                  \
      if (p == nullptr) p = base2type_t::AsOfTypeRecurse(tid);                                                                  \
      return p;                                                                                                                 \
    }                                                                                                                           \
    inline virtual void *AsOfType(typeid_t tid) override { return thistype_t::AsOfTypeRecurse(tid); }                           \
    inline virtual const void *AsOfType(typeid_t tid) const override { return thistype_t::AsOfTypeRecurse(tid); }               \
  private:

/// Defines the free cast functions `fname` for the classes derived from
/// `baseType` (any_cast() is one): on a raw pointer and on a std::shared_ptr,
/// const or not. Each returns nullptr when its argument is nullptr or is
/// not of the requested class.
#define UHDM_IMPLEMENT_RTTI_CAST_FUNCTIONS(fname, baseType)                                                                             \
  template<                                                                                                                             \
    typename I,                                                                                                                         \
    typename T = typename std::remove_pointer<I>::type,                                                                                 \
    typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                                      \
  inline T *fname(baseType *const u) noexcept {                                                                                         \
    return (u == nullptr) ? nullptr : u->template Cast<T>();                                                                            \
  }                                                                                                                                     \
  template<                                                                                                                             \
    typename I,                                                                                                                         \
    typename T = typename std::remove_pointer<I>::type,                                                                                 \
    typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                                      \
  inline const T *fname(const baseType *const u) noexcept {                                                                             \
    return (u == nullptr) ? nullptr : u->template Cast<const T>();                                                                      \
  }                                                                                                                                     \
  template<typename T, typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                   \
  inline std::shared_ptr<T> fname(std::shared_ptr<baseType> const &u) noexcept {                                                        \
    return (u && (u->template Cast<T>() != nullptr)) ? std::static_pointer_cast<T>(u) : std::shared_ptr<T>(nullptr);                    \
  }                                                                                                                                     \
  template<typename T, typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                   \
  inline std::shared_ptr<const T> fname(std::shared_ptr<const baseType> const &u) noexcept {                                            \
    return (u && (u->template Cast<const T>() != nullptr)) ? std::static_pointer_cast<const T>(u) : std::shared_ptr<const T>(nullptr);  \
  }

/// UHDM_IMPLEMENT_RTTI_CAST_FUNCTIONS with VirtualCast(), for classes
/// with several bases.
#define UHDM_IMPLEMENT_RTTI_VIRTUAL_CAST_FUNCTIONS(fname, baseType)                                                                           \
  template<                                                                                                                                   \
    typename I,                                                                                                                               \
    typename T = typename std::remove_pointer<I>::type,                                                                                       \
    typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                                            \
  inline T *fname(baseType *const u) noexcept {                                                                                               \
    return (u == nullptr) ? nullptr : u->template VirtualCast<T>();                                                                           \
  }                                                                                                                                           \
  template<                                                                                                                                   \
    typename I,                                                                                                                               \
    typename T = typename std::remove_pointer<I>::type,                                                                                       \
    typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                                            \
  inline const T *fname(const baseType *const u) noexcept {                                                                                   \
    return (u == nullptr) ? nullptr : u->template VirtualCast<const T>();                                                                     \
  }                                                                                                                                           \
  template<typename T, typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                         \
  inline std::shared_ptr<T> fname(std::shared_ptr<baseType> const &u) noexcept {                                                              \
    return (u && (u->template VirtualCast<T>() != nullptr)) ? std::static_pointer_cast<T>(u) : std::shared_ptr<T>(nullptr);                   \
  }                                                                                                                                           \
  template<typename T, typename = typename std::enable_if<std::is_base_of<baseType, T>::value>::type>                                         \
  inline std::shared_ptr<const T> fname(std::shared_ptr<const baseType> const &u) noexcept {                                                  \
    return (u && (u->template VirtualCast<const T>() != nullptr)) ? std::static_pointer_cast<const T>(u) : std::shared_ptr<const T>(nullptr); \
  }

#endif  /// UHDM_RTTI_H
