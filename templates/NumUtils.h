/*
 Copyright 2020 Alain Dargelas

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
 * File:   NumUtils.h
 * Author: alain
 *
 * Created on Dec 29, 2020, 10:43 PM
 */

/// \file NumUtils.h
/// Number parsing and bit-string helpers used by UHDM (ExprEval, the VPI
/// value conversions). The parse functions read a number at the start of a
/// string_view, skipping leading white space and a leading '+', and return
/// a pointer one past the last character parsed, or nullptr on failure:
/// always check the return value.
#ifndef UHDM_NUMUTILS_H
#define UHDM_NUMUTILS_H
#pragma once

#include <cctype>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

namespace UHDM {
/// Number parsing and bit-string helpers.
namespace NumUtils {
/// Implementation of the parse functions; use those instead.
namespace internal {
// These functions parse a number from a std::string_view into "result".
// Returns the end of the number on success, nullptr otherwise.
// So this can be used in a simple boolean context for success testing, but
// as well in parsing context where advancing to the next position after the
// number is needed.
// All these functions require to check the return value to verify that
// parsing worked.

// Parse any number type with std::from_chars
template <typename number_type>
const char* strToNum(std::string_view s, int32_t base, number_type* result) {
  while (!s.empty() && std::isspace((int32_t)s.front())) s.remove_prefix(1);
  if (!s.empty() && (s.front() == '+')) s.remove_prefix(1);
  if (s.empty()) return nullptr;
  auto success = std::from_chars(s.data(), s.data() + s.size(), *result, base);
  return (success.ec == std::errc()) ? success.ptr : nullptr;
}

template <typename sint_type, typename uint_type, typename result_type>
const char* strToInt(std::string_view s, int32_t base, result_type* result) {
  // std::from_chars can't deal with leading spaces or plus, so remove them.
  while (!s.empty() && std::isspace((int32_t)s.front())) s.remove_prefix(1);
  if (!s.empty() && (s.front() == '+')) s.remove_prefix(1);
  if (s.empty()) return nullptr;
  std::from_chars_result parse_result;
  // Try parsing as signed first
  sint_type sn = 0;
  parse_result = std::from_chars(s.data(), s.data() + s.size(), sn, base);
  if (parse_result.ec == std::errc()) {
    *result = static_cast<result_type>(sn);
    return parse_result.ptr;
  }

  // If the number surely isn't -ve, try parsing as unsigned
  if ((s.front() != '-') &&
      (parse_result.ec == std::errc::result_out_of_range)) {
    uint_type un = 0;
    parse_result = std::from_chars(s.data(), s.data() + s.size(), un, base);
    if (parse_result.ec == std::errc()) {
      *result = static_cast<result_type>(un);
      return parse_result.ptr;
    }
  }

  return nullptr;
}
}  // namespace internal

/// The binary digits of the hexadecimal digits in `s`, four per digit,
/// e.g. "A" gives "1010". An x, z or ? digit gives four x, z or ? bits
/// ('_' is skipped).
std::string hexToBin(std::string_view s);

/// The uppercase hexadecimal digits of the binary digits in `s`, one per
/// four bits; a bit other than '1' counts as 0. The length of `s` must be a
/// multiple of 4.
std::string binToHex(std::string_view s);

/// `val` as `size` binary digits, most significant first: truncated to
/// `size` bits, or zero-extended past 64. With `size` 0 or less, as many
/// digits as `val` needs (none for 0).
std::string toBinary(int32_t size, uint64_t val);

/// A mask of the `wide` low bits; all ones when `wide` is 64 or more.
uint64_t getMask(uint64_t wide);

// Parse int values.
// Returns the pointer to one char after the parsed value or nullptr on
// failure.

// Parse integer of the given size (int32_t, uint32_t, int64_t, uint64_t),
// but be lenient in the sign interpretation.
// The full signed negative range and positive unsigned range for the integer
// of that size is allowed. The final value is cast to the signed or unsigned
// potentially flipping the sign (but we're leniently allowing that).
/// Parses a decimal integer into a 32- or 64-bit `result_type` (by size),
/// accepting both the signed and the unsigned range of that size.
template <typename result_type>
[[nodiscard]] inline const char* parseIntLenient(std::string_view s,
                                                 result_type* result) {
  if constexpr (sizeof(result_type) == 4) {
    return internal::strToInt<int32_t, uint32_t, result_type>(s, 10, result);
  } else {
    return internal::strToInt<int64_t, uint64_t, result_type>(s, 10, result);
  }
}

// Parse signed int32, stricly matching its range
/// Parses a decimal int32_t; out of range fails.
[[nodiscard]] inline const char* parseInt32(std::string_view s,
                                            int32_t* result) {
  return internal::strToNum(s, 10, result);
}
// Parse uint32, stricly matching its range; no negative numbers
/// Parses a decimal uint32_t; a negative number or out of range fails.
[[nodiscard]] inline const char* parseUint32(std::string_view s,
                                             uint32_t* result) {
  return internal::strToNum(s, 10, result);
}

// Parse signed int64, stricly matching its range; no negative numbers
/// Parses a decimal int64_t, negative numbers included; out of range
/// fails.
[[nodiscard]] inline const char* parseInt64(std::string_view s,
                                            int64_t* result) {
  return internal::strToNum(s, 10, result);
}
// Parse uint64, stricly matching its range; no negative numbers
/// Parses a decimal uint64_t; a negative number or out of range fails.
[[nodiscard]] inline const char* parseUint64(std::string_view s,
                                             uint64_t* result) {
  return internal::strToNum(s, 10, result);
}

/// Parses a base-2 integer, leniently as parseIntLenient() does.
template <typename result_type>
[[nodiscard]] inline const char* parseBinary(std::string_view s,
                                             result_type* result) {
  if constexpr (sizeof(result_type) == 4) {
    return internal::strToInt<int32_t, uint32_t, result_type>(s, 2, result);
  } else {
    return internal::strToInt<int64_t, uint64_t, result_type>(s, 2, result);
  }
}

/// Parses a base-8 integer, leniently as parseIntLenient() does.
template <typename result_type>
[[nodiscard]] inline const char* parseOctal(std::string_view s,
                                            result_type* result) {
  if constexpr (sizeof(result_type) == 4) {
    return internal::strToInt<int32_t, uint32_t, result_type>(s, 8, result);
  } else {
    return internal::strToInt<int64_t, uint64_t, result_type>(s, 8, result);
  }
}

/// Parses a base-16 integer (no 0x prefix), leniently as
/// parseIntLenient() does.
template <typename result_type>
[[nodiscard]] inline const char* parseHex(std::string_view s,
                                          result_type* result) {
  if constexpr (sizeof(result_type) == 4) {
    return internal::strToInt<int32_t, uint32_t, result_type>(s, 16, result);
  } else {
    return internal::strToInt<int64_t, uint64_t, result_type>(s, 16, result);
  }
}

// Parse float value.
// Returns the pointer to one char after the parsed value or nullptr on
// failure.
/// Parses a float.
[[nodiscard]] const char* parseFloat(std::string_view s, float* result);

// Parse double value.
// Returns the pointer to one char after the parsed value or nullptr on
// failure.
/// Parses a double.
[[nodiscard]] const char* parseDouble(std::string_view s, double* result);

// Parse long double value.
// Returns the pointer to one char after the parsed value or nullptr on
// failure.
/// Parses a long double.
[[nodiscard]] const char* parseLongDouble(std::string_view s,
                                          long double* result);
}  // namespace NumUtils
}  // namespace UHDM

#endif /* UHDM_NUMUTILS_H */
