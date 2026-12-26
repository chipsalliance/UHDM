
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
 * File:   SymbolFactory.h
 * Author: alain
 *
 * Created on March 6, 2017, 11:10 PM
 */

/// \file SymbolFactory.h
/// The symbol table of UHDM: interned strings (names, file names, values)
/// that objects store as a SymbolId (SymbolId.h). Each Serializer has one;
/// you normally go through Serializer::MakeSymbol() and
/// Serializer::GetSymbol(), and need this header directly only to use a
/// SymbolFactory of your own.
#ifndef UHDM_SYMBOLFACTORY_H
#define UHDM_SYMBOLFACTORY_H
#pragma once

#include <uhdm/SymbolId.h>

#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace UHDM {
class Serializer;

/// Interns strings: each distinct string is stored once and gets a
/// SymbolId, which stays valid, as do the string views the factory returns,
/// until the factory is destroyed or purged. Id 0 is the bad symbol
/// (getBadSymbol()), registered on construction. Not copyable or movable.
///
/// It has two sets of accessors. The lowercase ones (add(), get(),
/// getSymbol(), ...) report a missing symbol as the bad id or the bad
/// symbol text. The capitalized ones (Make(), GetSymbol(), GetId()), which
/// the Serializer uses, map the empty string to the bad id and back to "".
class SymbolFactory {
 public:
  /// An empty table, holding only the bad symbol.
  SymbolFactory();
  ~SymbolFactory() = default;

  // Must never copy: expensive, and string locations would not be stable.
  // It would also be a programming error.
  SymbolFactory& operator=(const SymbolFactory&) = delete;
  SymbolFactory(SymbolFactory&& s) = delete;
  SymbolFactory& operator=(SymbolFactory&&) = delete;

  // Register given "symbol" string as a symbol and return its id and the
  // canonicalized view. If this is an existing symbol, its existing ID is
  // returned, otherwise a new one is created.
  /// Interns `symbol`. \return its id and the factory's own copy of the
  /// text, valid as long as the factory holds it.
  std::pair<SymbolId, std::string_view> add(std::string_view symbol);

  // Register given "symbol" string as a symbol and return its id.
  // If this is an existing symbol, its ID is returned, otherwise a new one
  // is created.
  /// Interns `symbol` and returns its id.
  SymbolId registerSymbol(std::string_view symbol) { return add(symbol).first; }

  // Find id and canonicalized view of given "symbol" or return bad-ID
  // (see #getBad()) if it doesn't exist.
  /// Looks `symbol` up without adding it. \return its id and text, or
  /// getBadId() and getBadSymbol() when it is not in the table.
  std::pair<SymbolId, std::string_view> get(std::string_view symbol) const;

  // Find id of given "symbol" or return bad-ID (see #getBad()) if it doesn't
  // exist.
  /// The id of `symbol`, or getBadId() when it is not in the table.
  SymbolId getId(std::string_view symbol) const { return get(symbol).first; }

  // Get symbol string identified by given ID or BadSymbol if it doesn't exist
  // (see #getBadSymbol()).
  /// The text of `id`; getBadSymbol() when `id` is not in the table.
  std::string_view getSymbol(SymbolId id) const;

  // Copy input id from corresponding SymbolFactory rhs to this SymbolFactory
  /// Interns here the text that `id` names in `rhs` and returns its id in
  /// this factory; getBadId() for the bad id.
  SymbolId copyFrom(SymbolId id, const SymbolFactory* rhs);

  // Get a vector of all symbols. As a special property, the SymbolID can be
  // used as an index into this  vector to get the corresponding text-symbol.
  /// Every symbol, indexed by its raw id (index 0 is the bad symbol).
  std::vector<std::string_view> getSymbols() const;

  /// The text of the bad symbol, the id-0 entry of every table.
  static std::string_view getBadSymbol() { return BadRawSymbol; }
  /// The bad id (0): what a lookup of a missing symbol returns. A SymbolId
  /// tests false exactly when it is the bad id.
  static SymbolId getBadId() { return BadSymbolId; }
  /// A reserved marker string, "@@EMPTY_MACRO@@", for front ends that need
  /// one; UHDM itself does not use it.
  static std::string_view getEmptyMacroMarker();

  // IMPORTANT NOTE:
  // These are UHDM specific APIs and to be used within UHDM only.
  // An important distinction between these and the above -
  // For invalid id, these will return an empty string
  // unlike the above which return bad symbol.
  /// Interns `symbol`; the empty string and the bad symbol give getBadId().
  SymbolId Make(std::string_view symbol);
  /// The text of `id`; "" for the bad id.
  std::string_view GetSymbol(SymbolId id) const;
  /// The id of `symbol`, or getBadId() when it is empty or not in the table.
  SymbolId GetId(std::string_view symbol) const;

 protected:
  // Create a snapshot of the current symbol table. Private, as this
  // functionality should be explicitly accessed through CreateSnapshot().
  SymbolFactory(const SymbolFactory& parent)
      : m_parent(&parent), m_idOffset(parent.m_idCounter + parent.m_idOffset) {}

 private:
  void Purge();
  void AppendSymbols(int64_t up_to, std::vector<std::string_view>* dest) const;

  typedef std::deque<std::string> Id2SymbolMap;
  typedef std::unordered_map<std::string_view, RawSymbolId> Symbol2IdMap;

  const SymbolFactory *const m_parent;
  const RawSymbolId m_idOffset;

  RawSymbolId m_idCounter = 0;

  // Stable strings whose address doesn't change with reallocations.
  Id2SymbolMap m_id2SymbolMap;

  // The key string_views point to the stable backing buffer provided in
  // m_id2SymbolMap
  Symbol2IdMap m_symbol2IdMap;

  friend Serializer;
};
}  // namespace UHDM

#endif /* UHDM_SYMBOLFACTORY_H */
