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
 * File:   ExprEval.cpp
 * Author: alaindargelas
 *
 * Created on July 3, 2021, 8:03 PM
 */

#include <string.h>
#include <uhdm/ElaboratorListener.h>
#include <uhdm/ExprEval.h>
#include <uhdm/NumUtils.h>
#include <uhdm/clone_tree.h>
#include <uhdm/uhdm.h>
#include <uhdm/vpi_visitor.h>

#include <algorithm>
#include <bitset>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <regex>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace UHDM {

namespace {
// The scopes evalFunc() builds for the calls it is evaluating, innermost
// last.  A subprogram's locals and formals have a value only in such a scope.
thread_local std::vector<const any *> t_funcFrames;

struct FuncFrameGuard {
  explicit FuncFrameGuard(const any *frame) { t_funcFrames.push_back(frame); }
  ~FuncFrameGuard() { t_funcFrames.pop_back(); }
  FuncFrameGuard(const FuncFrameGuard &) = delete;
  FuncFrameGuard &operator=(const FuncFrameGuard &) = delete;
};

// Whether `inst` is, or is inside, a scope evalFunc() is evaluating a call in.
bool inFuncFrame(const any *inst) {
  if (t_funcFrames.empty()) return false;
  for (const any *p = inst; p != nullptr; p = p->VpiParent())
    if (std::find(t_funcFrames.begin(), t_funcFrames.end(), p) !=
        t_funcFrames.end())
      return true;
  return false;
}

// Whether `decl` is a variable or a formal declared in a task or function:
// such a declaration hides an outer parameter of the same name (VHDL LRM
// 12.3, IEEE 1800-2023 23.9).
bool isSubprogramLocal(const any *decl) {
  if (decl == nullptr) return false;
  if (any_cast<const variables *>(decl) == nullptr &&
      decl->UhdmType() != UHDM_OBJECT_TYPE::uhdmio_decl)
    return false;
  for (const any *p = decl->VpiParent(); p != nullptr; p = p->VpiParent()) {
    if (any_cast<const task_func *>(p) != nullptr) return true;
    switch (p->UhdmType()) {
      case UHDM_OBJECT_TYPE::uhdmbegin:
      case UHDM_OBJECT_TYPE::uhdmnamed_begin:
        continue;
      default:
        return false;
    }
  }
  return false;
}

// The block a VHDL process declares `decl` in, a constant of the process
// (a parameter of the process's begin): null for any other declaration.
const scope *processDeclaration(const any *decl) {
  if (decl == nullptr || decl->UhdmType() != UHDM_OBJECT_TYPE::uhdmparameter)
    return nullptr;
  const any *blk = decl->VpiParent();
  if (blk == nullptr || (blk->UhdmType() != UHDM_OBJECT_TYPE::uhdmbegin &&
                         blk->UhdmType() != UHDM_OBJECT_TYPE::uhdmnamed_begin))
    return nullptr;
  if (blk->VpiParent() == nullptr ||
      any_cast<const process_stmt *>(blk->VpiParent()) == nullptr)
    return nullptr;
  return any_cast<const scope *>(blk);
}
}  // namespace

namespace {
// getValue() resolves a name by scanning the param_assigns / parameters of
// every enclosing scope up to the design.  A scope that imports packages
// carries every imported parameter, so a name that is NOT a parameter (a loop
// index `i`, cloned with each bit_select of every instance) costs a full scan
// of a few hundred entries per scope level.  RSD spent ~59 minutes in that
// scan during -elabuhdm.
//
// NameIndex maps a name to the position of the FIRST element of a vector that
// carries it and is eligible (nameOf returns {eligible, name}), i.e. exactly
// what the linear scan returns.  Vectors grow while the design elaborates, so
// an index is rebuilt whenever the vector's size, storage, or end elements
// change, and every hit is re-checked against the element itself.  Short
// vectors keep the plain scan.
constexpr size_t kNameIndexMinSize = 32;

struct NameIndex {
  size_t size = 0;
  const void *data = nullptr;
  const void *front = nullptr;
  const void *back = nullptr;
  std::unordered_map<std::string_view, size_t> first;
};

template <typename T, typename NameOf>
int64_t findFirstByName(const std::vector<T *> &vec, std::string_view name,
                        NameOf nameOf) {
  if (vec.size() < kNameIndexMinSize) {
    for (size_t i = 0; i < vec.size(); ++i) {
      const auto [ok, n] = nameOf(vec[i]);
      if (ok && n == name) return (int64_t)i;
    }
    return -1;
  }
  static thread_local std::unordered_map<const void *, NameIndex> s_indexes;
  NameIndex &idx = s_indexes[&vec];
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt == 1 || idx.size != vec.size() || idx.data != vec.data() ||
        idx.front != vec.front() || idx.back != vec.back()) {
      idx.first.clear();
      for (size_t i = 0; i < vec.size(); ++i) {
        const auto [ok, n] = nameOf(vec[i]);
        if (ok) idx.first.emplace(n, i);
      }
      idx.size = vec.size();
      idx.data = vec.data();
      idx.front = vec.front();
      idx.back = vec.back();
    }
    auto it = idx.first.find(name);
    if (it == idx.first.end()) return -1;
    if (it->second < vec.size()) {
      const auto [ok, n] = nameOf(vec[it->second]);
      if (ok && n == name) return (int64_t)it->second;
    }
    // An element changed in place: rebuild once.
  }
  for (size_t i = 0; i < vec.size(); ++i) {
    const auto [ok, n] = nameOf(vec[i]);
    if (ok && n == name) return (int64_t)i;
  }
  return -1;
}
}  // namespace
[[nodiscard]] static std::string_view ltrim(std::string_view str, char c) {
  auto pos = str.find(c);
  if (pos != std::string_view::npos) str = str.substr(pos + 1);
  return str;
}

[[nodiscard]] std::string_view rtrim(std::string_view str, char c) {
  auto pos = str.rfind(c);
  if (pos != std::string_view::npos) str = str.substr(0, pos);
  return str;
}

class DetectRefObj : public VpiListener {
 public:
  explicit DetectRefObj() {}
  ~DetectRefObj() override = default;
  void leaveRef_obj(const ref_obj *object, vpiHandle handle) final {
    hasRef_obj = true;
  }
  void leaveBit_select(const bit_select *object, vpiHandle handle) final {
    hasRef_obj = true;
  }
  void leaveIndexed_part_select(const indexed_part_select *object,
                                vpiHandle handle) final {
    hasRef_obj = true;
  }
  void leavePart_select(const part_select *object, vpiHandle handle) final {
    hasRef_obj = true;
  }
  void leaveVar_select(const var_select *object, vpiHandle handle) final {
    hasRef_obj = true;
  }
  void leaveHier_path(const hier_path *object, vpiHandle handle) final {
    hasRef_obj = true;
  }
  bool refObjDetected() const { return hasRef_obj; }

 private:
  bool hasRef_obj = false;
};

bool ExprEval::isFullySpecified(const typespec *tps) {
  if (tps == nullptr) {
    return true;
  }
  DetectRefObj detector;
  vpiHandle h_rhs = NewVpiHandle(tps);
  detector.listenAny(h_rhs);
  vpi_free_object(h_rhs);
  if (detector.refObjDetected()) {
    return false;
  }
  return true;
}

// Bitwise AND / OR / XOR of constants WIDER than 64 bits.  get_value() refuses
// anything above 64 bits, so an expression like
// `320'h0007ffff_00000000 & {32{1'b1}}` evaluated as invalid and every
// parameter derived from it silently fell back to the module's DEFAULT
// (Caliptra's CALIPTRA_SLAVE_ADDR_WIDTH: the nested axi_addr instance then
// elaborated the wrong generate arm and its address regs collapsed).
// Returns nullptr when neither operand is wide or either carries x/z, leaving
// the ordinary 64-bit path in charge.
// Logical shift of a constant WIDER than 64 bits.  get_value() refuses those,
// so `320'h0007ffff_00000000 >> 32` came back invalid and every expression
// built on it (Caliptra's CALIPTRA_SLAVE_ADDR_WIDTH) fell back to a default.
// Shifts the binary string and keeps operand 0's width; nullptr when the
// operand is not a wide constant or carries x/z.
// Signed 64-bit division and modulus with two's-complement wrap-around
// instead of undefined behaviour: INT64_MIN / -1 overflows, and on x86 it
// (and INT64_MIN % -1) raises SIGFPE -- `localparam signed [63:0] q =
// 64'h8000_0000_0000_0000 / 64'hFFFF_FFFF_FFFF_FFFF` killed the whole
// compiler (ivtest br_gh199b).  The divisor must be non-zero.
static int64_t wrapSDiv(int64_t n, int64_t d) {
  if (d == -1) return (int64_t)(0 - (uint64_t)n);
  return n / d;
}
static int64_t wrapSMod(int64_t n, int64_t d) {
  if (d == -1) return 0;
  return n % d;
}

// The declared unpacked bounds [lo, hi] of a constant function's LOCAL
// unpacked array (`reg [31:0] a[1:-1];`), from its own ranges or its
// array_typespec's.  The evaluator stores such an array's elements in an
// array_expr indexed by the raw index; an array with a NEGATIVE low bound has
// no slot for `a[-1]` there (the uint64_t index wrapped and the select was
// left unreduced, so `localparam x = f(-1)` never folded -- ivtest
// br_gh674).  unpackedSlot() shifts such an array by its low bound; an array
// whose low bound is >= 0 keeps the raw index, so nothing that already folded
// moves.
static bool unpackedArrayBounds(ExprEval &eval, const any *decl,
                                const any *inst, const any *pexpr,
                                bool muteError, int64_t &lo, int64_t &hi) {
  const VectorOfrange *rgs = nullptr;
  if (const array_var *av = any_cast<const array_var *>(decl)) {
    rgs = av->Ranges();
    if (rgs == nullptr || rgs->empty()) {
      if (const ref_typespec *rt = av->Typespec())
        if (const array_typespec *at = rt->Actual_typespec<array_typespec>())
          rgs = at->Ranges();
    }
  } else if (const array_typespec *at =
                 any_cast<const array_typespec *>(decl)) {
    rgs = at->Ranges();
  }
  if (rgs == nullptr || rgs->empty()) return false;
  const range *r = rgs->at(0);
  bool inv = false;
  int64_t l = eval.get_value(
      inv, eval.reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError));
  int64_t rr = eval.get_value(
      inv, eval.reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError));
  if (inv) return false;
  lo = std::min(l, rr);
  hi = std::max(l, rr);
  return true;
}

// Storage slot of element `idx`, or -1 when idx is outside [lo, hi].
static int64_t unpackedSlot(int64_t idx, int64_t lo, int64_t hi) {
  if (idx < lo || idx > hi) return -1;
  return lo < 0 ? idx - lo : idx;
}

// IEEE 1800-2017 11.6.1: a concatenation or replication operand is
// self-determined, and a left shift's self-determined width is its LEFT
// operand's.  The shift fold keeps every bit (`1'b1 << 8` is 9 bits, 256),
// which is right under a context at least that wide; as a concatenation
// operand it must be cut back to the left operand's width
// (`{1'b1 << 8, 1'b0}` is 2'b00).  Returns `reduced` unchanged otherwise.
static expr *shiftAtLeftWidth(Serializer &s, ExprEval &eval, const any *orig,
                              expr *reduced, const any *inst, const any *pexpr,
                              bool muteError) {
  if ((orig == nullptr) || (reduced == nullptr)) return reduced;
  const operation *op = any_cast<const operation *>(orig);
  if (op == nullptr) return reduced;
  if ((op->VpiOpType() != vpiLShiftOp) && (op->VpiOpType() != vpiArithLShiftOp))
    return reduced;
  const constant *rc = any_cast<const constant *>(reduced);
  if ((rc == nullptr) || (rc->VpiConstType() != vpiUIntConst)) return reduced;
  if ((op->Operands() == nullptr) || op->Operands()->empty()) return reduced;
  bool inv = false;
  expr *lhs =
      eval.reduceExpr(op->Operands()->at(0), inv, inst, pexpr, muteError);
  if (inv || (lhs == nullptr) ||
      (lhs->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant))
    return reduced;
  const int32_t w0 = lhs->VpiSize();
  if ((w0 <= 0) || (w0 >= 64) || (rc->VpiSize() <= w0)) return reduced;
  uint64_t v = eval.get_uvalue(inv, rc);
  if (inv) return reduced;
  v &= (((uint64_t)1) << w0) - 1;
  constant *c = s.MakeConstant();
  c->VpiValue("UINT:" + std::to_string(v));
  c->VpiDecompile(std::to_string(v));
  c->VpiSize(w0);
  c->VpiConstType(vpiUIntConst);
  return c;
}

expr *ExprEval::atSelfDeterminedWidth(Serializer &s, const any *orig,
                                      expr *reduced, const any *inst,
                                      const any *pexpr, bool muteErrors) {
  return shiftAtLeftWidth(s, *this, orig, reduced, inst, pexpr, muteErrors);
}

static constant *wideShift(Serializer &s, ExprEval &eval, int32_t opType,
                           const expr *e0, uint64_t amount) {
  const constant *c0 = any_cast<const constant *>(e0);
  if ((c0 == nullptr) || (c0->VpiSize() <= 64)) return nullptr;
  std::string b0 = eval.toBinary(c0);
  if (b0.empty()) return nullptr;
  if (b0.find_first_not_of("01") != std::string::npos) return nullptr;
  const size_t w = b0.size();
  std::string res(w, '0');
  if (amount < w) {
    if ((opType == vpiRShiftOp) || (opType == vpiArithRShiftOp)) {
      // logical right shift (the sign bit is not replicated: these constants
      // are unsigned literals)
      res.replace(amount, w - amount, b0.substr(0, w - amount));
    } else {
      res.replace(0, w - amount, b0.substr(amount, w - amount));
    }
  }
  constant *c = s.MakeConstant();
  c->VpiValue("BIN:" + res);
  c->VpiDecompile(res);
  c->VpiSize(static_cast<int32_t>(w));
  c->VpiConstType(vpiBinaryConst);
  return c;
}

// Whether `o` (or, failing a parent chain, `inst`) belongs to a VHDL design
// unit.
static bool inVhdlUnit(const any *o, const any *inst) {
  for (const any *p = o; p != nullptr; p = p->VpiParent()) {
    if (const instance *i = any_cast<const instance *>(p))
      return i->VpiLanguage() == vpiVhdlLanguage;
  }
  if (const instance *i = any_cast<const instance *>(inst))
    return i->VpiLanguage() == vpiVhdlLanguage;
  return false;
}

// VHDL `sll` / `srl` (VHDL-2008 9.2.4): the result has the length of the
// left operand, vacated elements are '0', and a negative amount shifts the
// other way.  The left operand is a bit string, of any width.  Null when it
// is not a constant of 0s and 1s.
static constant *vhdlLogicalShift(Serializer &s, ExprEval &eval, int32_t opType,
                                  const expr *e0, int64_t amount) {
  const constant *c0 = any_cast<const constant *>(e0);
  if ((c0 == nullptr) || (c0->VpiSize() <= 0)) return nullptr;
  std::string b0 = eval.toBinary(c0);
  if (b0.empty()) return nullptr;
  if (b0.size() > (size_t)c0->VpiSize())
    b0 = b0.substr(b0.size() - c0->VpiSize());
  if (b0.size() != (size_t)c0->VpiSize()) return nullptr;
  if (b0.find_first_not_of("01") != std::string::npos) return nullptr;
  bool left = (opType == vpiLShiftOp);
  if (amount < 0) {
    left = !left;
    amount = -amount;
  }
  const size_t w = b0.size();
  std::string res(w, '0');
  if ((uint64_t)amount < w) {
    const size_t a = (size_t)amount;
    if (left)
      res.replace(0, w - a, b0.substr(a, w - a));
    else
      res.replace(a, w - a, b0.substr(0, w - a));
  }
  constant *c = s.MakeConstant();
  c->VpiValue("BIN:" + res);
  c->VpiDecompile(res);
  c->VpiSize(static_cast<int32_t>(w));
  c->VpiConstType(vpiBinaryConst);
  return c;
}

static constant *wideBitop(Serializer &s, ExprEval &eval, int32_t opType,
                           const expr *e0, const expr *e1) {
  const constant *c0 = any_cast<const constant *>(e0);
  const constant *c1 = any_cast<const constant *>(e1);
  if ((c0 == nullptr) || (c1 == nullptr)) return nullptr;
  if ((c0->VpiSize() <= 64) && (c1->VpiSize() <= 64)) return nullptr;
  std::string b0 = eval.toBinary(c0);
  std::string b1 = eval.toBinary(c1);
  if (b0.empty() || b1.empty()) return nullptr;
  const size_t w = std::max(b0.size(), b1.size());
  b0.insert(b0.begin(), w - b0.size(), '0');
  b1.insert(b1.begin(), w - b1.size(), '0');
  std::string res(w, '0');
  for (size_t i = 0; i < w; i++) {
    const char a = b0[i], b = b1[i];
    if (((a != '0') && (a != '1')) || ((b != '0') && (b != '1')))
      return nullptr;  // x/z: leave it to the existing paths
    const int32_t x = (a == '1'), y = (b == '1');
    int32_t v = 0;
    switch (opType) {
      case vpiBitAndOp:
        v = x & y;
        break;
      case vpiBitOrOp:
        v = x | y;
        break;
      case vpiBitXorOp:
        v = x ^ y;
        break;
      default:
        return nullptr;
    }
    res[i] = v ? '1' : '0';
  }
  constant *c = s.MakeConstant();
  c->VpiValue("BIN:" + res);
  c->VpiDecompile(res);
  c->VpiSize(static_cast<int32_t>(w));
  c->VpiConstType(vpiBinaryConst);
  return c;
}

std::string ExprEval::toBinary(const constant *c) {
  std::string result;
  if (c == nullptr) return result;
  int32_t type = c->VpiConstType();
  std::string_view sv = c->VpiValue();
  switch (type) {
    case vpiBinaryConst: {
      sv.remove_prefix(std::string_view("BIN:").length());
      result = sv;
      if (c->VpiSize() >= 0) {
        if (result.size() < (uint32_t)c->VpiSize()) {
          uint32_t rsize = result.size();
          for (uint32_t i = 0; i < (uint32_t)c->VpiSize() - rsize; i++) {
            result = "0" + result;
          }
        }
      }
      break;
    }
    case vpiDecConst: {
      sv.remove_prefix(std::string_view("DEC:").length());
      uint64_t res = 0;
      if (NumUtils::parseIntLenient(sv, &res) == nullptr) {
        res = 0;
      }
      result = NumUtils::toBinary(c->VpiSize(), res);
      break;
    }
    case vpiHexConst: {
      sv.remove_prefix(std::string_view("HEX:").length());
      result = NumUtils::hexToBin(sv);
      if (c->VpiSize() >= 0) {
        if (result.size() < (uint32_t)c->VpiSize()) {
          uint32_t rsize = result.size();
          for (uint32_t i = 0; i < (uint32_t)c->VpiSize() - rsize; i++) {
            result = "0" + result;
          }
        }
      }
      break;
    }
    case vpiOctConst: {
      sv.remove_prefix(std::string_view("OCT:").length());
      result = NumUtils::hexToBin(sv);
      if (c->VpiSize() >= 0) {
        if (result.size() < (uint32_t)c->VpiSize()) {
          uint32_t rsize = result.size();
          for (uint32_t i = 0; i < (uint32_t)c->VpiSize() - rsize; i++) {
            result = "0" + result;
          }
        }
      }
      break;
    }
    case vpiIntConst: {
      sv.remove_prefix(std::string_view("INT:").length());
      uint64_t res = 0;
      if (NumUtils::parseIntLenient(sv, &res) == nullptr) {
        res = 0;
      }
      result = NumUtils::toBinary(c->VpiSize(), res);
      break;
    }
    case vpiUIntConst: {
      sv.remove_prefix(std::string_view("UINT:").length());
      uint64_t res = 0;
      if (NumUtils::parseUint64(sv, &res) == nullptr) {
        res = 0;
      }
      result = NumUtils::toBinary(c->VpiSize(), res);
      break;
    }
    case vpiScalar: {
      sv.remove_prefix(std::string_view("SCAL:").length());
      uint64_t res = 0;
      if (NumUtils::parseBinary(sv, &res) == nullptr) {
        res = 0;
      }
      result = NumUtils::toBinary(c->VpiSize(), res);
      break;
    }
    case vpiStringConst: {
      sv.remove_prefix(std::string_view("STRING:").length());
      if (sv.size() > 32) {
        return result;
      }
      uint64_t res = 0;
      for (uint32_t i = 0; i < sv.size(); i++) {
        res += (sv[i] << ((sv.size() - (i + 1)) * 8));
      }
      result = NumUtils::toBinary(c->VpiSize(), res);
      break;
    }
    case vpiRealConst: {
      // Don't do the double precision math, leave it to client tools
      break;
    }
    default: {
      if (sv.find("UINT:") == 0) {
        sv.remove_prefix(std::string_view("UINT:").length());
        uint64_t res = 0;
        if (NumUtils::parseUint64(sv, &res) == nullptr) {
          res = 0;
        }
        result = NumUtils::toBinary(c->VpiSize(), res);
      } else {
        sv.remove_prefix(std::string_view("INT:").length());
        uint64_t res = 0;
        if (NumUtils::parseIntLenient(sv, &res) == nullptr) {
          res = 0;
        }
        result = NumUtils::toBinary(c->VpiSize(), res);
      }
      break;
    }
  }
  return result;
}

std::vector<std::string_view> ExprEval::tokenizeMulti(
    std::string_view str, std::string_view multichar_separator) {
  std::vector<std::string_view> result;
  if (str.empty()) return result;

  size_t start = 0;
  size_t end = 0;
  const size_t sepSize = multichar_separator.size();
  const size_t stringSize = str.size();
  for (size_t i = 0; i < stringSize; i++) {
    bool isSeparator = true;
    for (size_t j = 0; j < sepSize; j++) {
      if (i + j >= stringSize) break;
      if (str[i + j] != multichar_separator[j]) {
        isSeparator = false;
        break;
      }
    }
    if (isSeparator) {
      result.emplace_back(str.data() + start, end - start);
      start = end = end + sepSize;
      i = i + sepSize - 1;
    } else {
      ++end;
    }
  }
  result.emplace_back(str.data() + start, end - start);
  return result;
}

any *ExprEval::getValue(std::string_view name, const any *inst,
                        const any *pexpr, bool muteError,
                        const any *checkLoop) {
  any *result = nullptr;
  if ((inst == nullptr) && (pexpr == nullptr)) {
    return nullptr;
  }
  Serializer *tmps = nullptr;
  if (inst)
    tmps = inst->GetSerializer();
  else
    tmps = pexpr->GetSerializer();
  Serializer &s = *tmps;
  const any *root = inst;
  const any *tmp = inst;
  while (tmp) {
    root = tmp;
    tmp = tmp->VpiParent();
  }
  const design *des = any_cast<design *>(root);
  if (des) m_design = des;
  std::string_view the_name = name;
  const any *the_instance = inst;
  if (m_design && (name.find("::") != std::string::npos)) {
    std::vector<std::string_view> res = tokenizeMulti(name, "::");
    if (res.size() > 1) {
      const std::string_view packName = res[0];
      const std::string_view varName = res[1];
      the_name = varName;
      package *pack = nullptr;
      if (m_design->TopPackages()) {
        for (auto p : *m_design->TopPackages()) {
          if (p->VpiName() == packName) {
            pack = p;
            break;
          }
        }
      }
      the_instance = pack;
    }
  }

  while (the_instance) {
    VectorOfparam_assign *param_assigns = nullptr;
    VectorOfany *parameters = nullptr;
    VectorOftypespec *typespecs = nullptr;
    if (the_instance->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
    } else if (the_instance->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
      param_assigns = ((design *)the_instance)->Param_assigns();
      typespecs = ((design *)the_instance)->Typespecs();
    } else if (const scope *spe = any_cast<const scope *>(the_instance)) {
      param_assigns = spe->Param_assigns();
      typespecs = spe->Typespecs();
      parameters = spe->Parameters();
    }
    if (param_assigns) {
      const int64_t pos =
          findFirstByName(*param_assigns, the_name, [](const param_assign *pa) {
            return pa->Lhs() ? std::make_pair(true, pa->Lhs()->VpiName())
                             : std::make_pair(false, std::string_view());
          });
      if (pos >= 0) {
        param_assign *p = (*param_assigns)[pos];
        result = (any *)p->Rhs();
        // A >64-bit parameter resolves via its complex-value pattern
        // operation, which carries no typespec of its own; propagate the
        // declaring parameter's typespec so downstream member/element
        // selection knows the struct geometry.
        if (result && (result->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation)) {
          operation *rop = (operation *)result;
          if (rop->Typespec() == nullptr) {
            if (const parameter *lp = any_cast<const parameter *>(p->Lhs())) {
              if (lp->Typespec() && lp->Typespec()->Actual_typespec()) {
                ref_typespec *rt = s.MakeRef_typespec();
                rt->Actual_typespec(
                    (typespec *)lp->Typespec()->Actual_typespec());
                rt->VpiParent(rop);
                rop->Typespec(rt);
              }
            }
          }
        }
      }
    }
    if ((result == nullptr) && parameters) {
      const int64_t pos =
          findFirstByName(*parameters, the_name, [](const any *p) {
            return std::make_pair(p->UhdmType() == uhdmparameter, p->VpiName());
          });
      if (pos >= 0) result = (*parameters)[pos];
    }
    if ((result == nullptr) && (typespecs != nullptr)) {
      for (auto p : *typespecs) {
        if (p->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
          enum_typespec *e = (enum_typespec *)p;
          for (auto c : *e->Enum_consts()) {
            if (c->VpiName() == the_name) {
              constant *cc = s.MakeConstant();
              const std::string_view v = c->VpiValue();
              cc->VpiValue(v);
              cc->VpiSize(c->VpiSize());
              // enum_const has no VpiConstType; derive it from the value
              // prefix so downstream folds (e.g. the concat reduction's
              // switch on VpiConstType) don't misparse the string — an
              // unset type falls into the UINT:/IINT: default branch,
              // which turns "HEX:6f" into 0.
              if (v.find("HEX:") == 0)
                cc->VpiConstType(vpiHexConst);
              else if (v.find("BIN:") == 0)
                cc->VpiConstType(vpiBinaryConst);
              else if (v.find("OCT:") == 0)
                cc->VpiConstType(vpiOctConst);
              else if (v.find("DEC:") == 0)
                cc->VpiConstType(vpiDecConst);
              else if (v.find("UINT:") == 0)
                cc->VpiConstType(vpiUIntConst);
              else if (v.find("INT:") == 0)
                cc->VpiConstType(vpiIntConst);
              else if (v.find("STRING:") == 0)
                cc->VpiConstType(vpiStringConst);
              result = cc;
              break;
            }
          }
        }
      }
    }
    if (result && (result->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation)) {
      operation *op = (operation *)result;
      if (const ref_typespec *rt = op->Typespec()) {
        ExprEval eval;
        if (expr *res = eval.flattenPatternAssignments(s, rt->Actual_typespec(),
                                                       (expr *)result)) {
          if (res->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
            ((operation *)result)->Operands(((operation *)res)->Operands());
          }
        }
      }
    }
    if (result) break;

    the_instance = the_instance->VpiParent();
  }

  if (result) {
    UHDM_OBJECT_TYPE resultType = result->UhdmType();
    if (resultType == UHDM_OBJECT_TYPE::uhdmconstant) {
    } else if (resultType == UHDM_OBJECT_TYPE::uhdmref_obj) {
      if (result->VpiName() != name) {
        if (any *rval = getValue(result->VpiName(), inst, pexpr, muteError)) {
          result = rval;
        }
      }
    } else if ((resultType == UHDM_OBJECT_TYPE::uhdmoperation) ||
               (resultType == UHDM_OBJECT_TYPE::uhdmhier_path) ||
               (resultType == UHDM_OBJECT_TYPE::uhdmbit_select) ||
               (resultType == UHDM_OBJECT_TYPE::uhdmsys_func_call)) {
      bool invalidValue = false;
      if (checkLoop && (result == checkLoop)) {
        return nullptr;
      }
      if (any *rval =
              reduceExpr(result, invalidValue, inst, pexpr, muteError)) {
        result = rval;
      }
    }
  }
  if ((result == nullptr) && getValueFunctor) {
    result = getValueFunctor(name, inst, pexpr);
  }
  return result;
}

any *ExprEval::getObject(std::string_view name, const any *inst,
                         const any *pexpr, bool muteError) {
  any *result = nullptr;
  while (pexpr) {
    if (const scope *spe = any_cast<const scope *>(pexpr)) {
      if (spe->Variables()) {
        for (auto o : *spe->Variables()) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
    }
    if (result) break;
    if (const task_func *s = any_cast<const task_func *>(pexpr)) {
      if (s->Io_decls()) {
        for (auto o : *s->Io_decls()) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && s->Param_assigns()) {
        for (auto o : *s->Param_assigns()) {
          const std::string_view pname = o->Lhs()->VpiName();
          if (pname == name) {
            result = o;
            break;
          }
        }
      }
    }
    if (result) break;
    if (pexpr->UhdmType() == UHDM_OBJECT_TYPE::uhdmforeach_stmt) {
      foreach_stmt *for_stmt = (foreach_stmt *)pexpr;
      if (VectorOfany *loopvars = for_stmt->VpiLoopVars()) {
        for (auto var : *loopvars) {
          if (var->VpiName() == name) {
            result = var;
            break;
          }
        }
      }
    }
    if (pexpr->UhdmType() == UHDM_OBJECT_TYPE::uhdmclass_defn) {
      const class_defn *defn = (class_defn *)pexpr;
      while (defn) {
        if (defn->Variables()) {
          for (variables *member : *defn->Variables()) {
            if (member->VpiName() == name) {
              result = member;
              break;
            }
          }
        }
        if (result) break;

        const class_defn *base_defn = nullptr;
        if (const extends *ext = defn->Extends()) {
          if (const ref_typespec *rt = ext->Class_typespec()) {
            if (const class_typespec *tp =
                    rt->Actual_typespec<class_typespec>()) {
              base_defn = tp->Class_defn();
            }
          }
        }
        defn = base_defn;
      }
    }
    if (result) break;
    pexpr = pexpr->VpiParent();
  }
  if (result == nullptr) {
    while (inst) {
      VectorOfparam_assign *param_assigns = nullptr;
      VectorOfvariables *variables = nullptr;
      VectorOfarray_net *array_nets = nullptr;
      VectorOfnet *nets = nullptr;
      VectorOftypespec *typespecs = nullptr;
      VectorOfscope *scopes = nullptr;
      if (inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
      } else if (inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
        param_assigns = ((design *)inst)->Param_assigns();
        typespecs = ((design *)inst)->Typespecs();
      } else if (const scope *spe = any_cast<const scope *>(inst)) {
        param_assigns = spe->Param_assigns();
        variables = spe->Variables();
        typespecs = spe->Typespecs();
        scopes = spe->Scopes();
        if (const instance *in = any_cast<const instance *>(inst)) {
          array_nets = in->Array_nets();
          nets = in->Nets();
        }
      }
      if ((result == nullptr) && array_nets) {
        for (auto o : *array_nets) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && nets) {
        for (auto o : *nets) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && variables) {
        for (auto o : *variables) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && param_assigns) {
        for (auto o : *param_assigns) {
          const std::string_view pname = o->Lhs()->VpiName();
          if (pname == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && typespecs) {
        for (auto o : *typespecs) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) && scopes) {
        for (auto o : *scopes) {
          if (o->VpiName() == name) {
            result = o;
            break;
          }
        }
      }
      if ((result == nullptr) ||
          (result && (result->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant) &&
           (result->UhdmType() != UHDM_OBJECT_TYPE::uhdmparam_assign))) {
        if (any *tmpresult = getValue(name, inst, pexpr, muteError)) {
          result = tmpresult;
        }
      }
      if (result) break;
      if (inst) {
        if (inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmmodule_inst) {
          break;
        } else {
          inst = inst->VpiParent();
        }
      }
    }
  }

  if (result && (result->UhdmType() == UHDM_OBJECT_TYPE::uhdmref_obj)) {
    ref_obj *ref = (ref_obj *)result;
    const std::string_view refname = ref->VpiName();
    if (refname != name) result = getObject(refname, inst, pexpr, muteError);
    if (result) {
      if (param_assign *passign = any_cast<param_assign *>(result)) {
        result = passign->Rhs();
      }
    }
  }
  if ((result == nullptr) && getObjectFunctor) {
    return getObjectFunctor(name, inst, pexpr);
  }
  return result;
}

long double ExprEval::get_double(bool &invalidValue, const expr *expr) {
  long double result = 0;
  if (const constant *c = any_cast<const constant *>(expr)) {
    int32_t type = c->VpiConstType();
    std::string_view sv = c->VpiValue();
    switch (type) {
      case vpiRealConst: {
        sv.remove_prefix(std::string_view("REAL:").length());
        invalidValue = NumUtils::parseLongDouble(sv, &result) == nullptr;
        break;
      }
      default: {
        result = static_cast<long double>(get_value(invalidValue, expr));
        break;
      }
    }
  } else {
    invalidValue = true;
  }
  return result;
}

uint64_t ExprEval::getValue(const expr *expr) {
  uint64_t result = 0;
  if (expr && expr->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
    constant *c = (constant *)expr;
    std::string_view sv = c->VpiValue();
    int32_t type = c->VpiConstType();
    switch (type) {
      case vpiBinaryConst: {
        sv.remove_prefix(std::string_view("BIN:").length());
        if (NumUtils::parseBinary(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      case vpiDecConst: {
        sv.remove_prefix(std::string_view("DEC:").length());
        if (NumUtils::parseIntLenient(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      case vpiHexConst: {
        sv.remove_prefix(std::string_view("HEX:").length());
        if (NumUtils::parseHex(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      case vpiOctConst: {
        sv.remove_prefix(std::string_view("OCT:").length());
        if (NumUtils::parseOctal(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      case vpiIntConst: {
        sv.remove_prefix(std::string_view("INT:").length());
        if (NumUtils::parseIntLenient(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      case vpiUIntConst: {
        sv.remove_prefix(std::string_view("UINT:").length());
        if (NumUtils::parseUint64(sv, &result) == nullptr) {
          result = 0;
        }
        break;
      }
      default: {
        if (sv.find("UINT:") == 0) {
          sv.remove_prefix(std::string_view("UINT:").length());
          if (NumUtils::parseUint64(sv, &result) == nullptr) {
            result = 0;
          }
        } else {
          sv.remove_prefix(std::string_view("INT:").length());
          if (NumUtils::parseIntLenient(sv, &result) == nullptr) {
            result = 0;
          }
        }
        break;
      }
    }
  }
  return result;
}

void ExprEval::recursiveFlattening(Serializer &s, VectorOfany *flattened,
                                   const VectorOfany *ordered,
                                   std::vector<const typespec *> fieldTypes) {
  // Flattening
  int32_t index = 0;
  for (any *op : *ordered) {
    if (op->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
      tagged_pattern *tp = (tagged_pattern *)op;
      const typespec *ttp = nullptr;
      if (const ref_typespec *rt = tp->Typespec()) {
        ttp = rt->Actual_typespec();
      }
      UHDM_OBJECT_TYPE ttpt = ttp->UhdmType();
      switch (ttpt) {
        case UHDM_OBJECT_TYPE::uhdmint_typespec: {
          flattened->push_back(tp->Pattern());
          break;
        }
        case UHDM_OBJECT_TYPE::uhdminteger_typespec: {
          flattened->push_back(tp->Pattern());
          break;
        }
        case UHDM_OBJECT_TYPE::uhdmstring_typespec: {
          any *sop = (any *)tp->Pattern();
          UHDM_OBJECT_TYPE sopt = sop->UhdmType();
          if (sopt == UHDM_OBJECT_TYPE::uhdmoperation) {
            VectorOfany *operands = ((operation *)sop)->Operands();
            for (auto op1 : *operands) {
              bool substituted = false;
              if (op1->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
                tagged_pattern *tp1 = (tagged_pattern *)op1;
                const typespec *ttp1 = nullptr;
                if (const ref_typespec *rt = tp1->Typespec()) {
                  ttp1 = rt->Actual_typespec();
                }
                UHDM_OBJECT_TYPE ttpt1 = ttp1->UhdmType();
                if (ttpt1 == UHDM_OBJECT_TYPE::uhdmstring_typespec) {
                  if (ttp1->VpiName() == "default") {
                    const any *patt = tp1->Pattern();
                    const typespec *mold = fieldTypes[index];
                    operation *subst = s.MakeOperation();
                    VectorOfany *sops = s.MakeAnyVec();
                    subst->Operands(sops);
                    subst->VpiOpType(vpiConcatOp);
                    flattened->push_back(subst);
                    UHDM_OBJECT_TYPE moldtype = mold->UhdmType();
                    if (moldtype == UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
                      struct_typespec *molds = (struct_typespec *)mold;
                      for (auto mem : *molds->Members()) {
                        if (mem) sops->push_back((any *)patt);
                      }
                    } else if (moldtype ==
                               UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
                      logic_typespec *molds = (logic_typespec *)mold;
                      VectorOfrange *ranges = molds->Ranges();
                      if (!ranges->empty()) {
                        range *r = ranges->front();
                        uint64_t from = getValue(r->Left_expr());
                        uint64_t to = getValue(r->Right_expr());
                        if (from > to) {
                          std::swap(from, to);
                        }
                        for (uint64_t i = from; i <= to; i++) {
                          sops->push_back((any *)patt);
                        }
                        // TODO: Multidimension
                      }
                    }
                    substituted = true;
                    break;
                  }
                }
              } else if (op1->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
                // recursiveFlattening(s, flattened,
                // ((operation*)op1)->Operands(), fieldTypes);
                // substituted = true;
              }
              if (!substituted) {
                flattened->push_back(sop);
                break;
              }
            }
          } else {
            flattened->push_back(sop);
          }
          break;
        }
        default:
          flattened->push_back(op);
          break;
      }
    } else {
      flattened->push_back(op);
    }
    index++;
  }
}

expr *ExprEval::flattenPatternAssignments(Serializer &s, const typespec *tps,
                                          expr *exp) {
  expr *result = exp;
  if ((!exp) || (!tps)) {
    return result;
  }
  // Reordering
  if (exp->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
    operation *op = (operation *)exp;
    if (op->VpiOpType() == vpiConditionOp) {
      VectorOfany *ops = op->Operands();
      ops->at(1) = flattenPatternAssignments(s, tps, (expr *)ops->at(1));
      ops->at(2) = flattenPatternAssignments(s, tps, (expr *)ops->at(2));
      return result;
    }
    if (op->VpiOpType() != vpiAssignmentPatternOp) {
      return result;
    }
    // A pattern of an unpacked array (of its own type, or of the one it is
    // flattened against): its `default:` is the value of every ELEMENT, not
    // of every member of the element's struct (VHDL `(others => (a => x,
    // b => y))`, OSVVM CoveragePkg NULL_BIN).
    bool arrayPattern = tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec;
    if (const ref_typespec *rt = op->Typespec()) {
      if (const typespec *ots = rt->Actual_typespec()) {
        arrayPattern = ots->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec;
      }
    }
    if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
      array_typespec *atps = (array_typespec *)tps;
      if (const ref_typespec *rt = atps->Elem_typespec()) {
        tps = rt->Actual_typespec();
      }
    }
    if (tps == nullptr) {
      return result;
    }
    if (tps->UhdmType() != UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
      if (const ref_typespec *rt = op->Typespec()) {
        tps = rt->Actual_typespec();
      }
    }
    if (tps == nullptr) {
      return result;
    }
    if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
      array_typespec *atps = (array_typespec *)tps;
      if (const ref_typespec *rt = atps->Elem_typespec()) {
        tps = rt->Actual_typespec();
      }
    }
    if (tps->UhdmType() != UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
      return result;
    }
    if (op->VpiFlattened()) {
      return result;
    }
    struct_typespec *stps = (struct_typespec *)tps;
    std::vector<std::string_view> fieldNames;
    std::vector<const typespec *> fieldTypes;
    for (typespec_member *memb : *stps->Members()) {
      if (const ref_typespec *rt = memb->Typespec()) {
        fieldNames.emplace_back(memb->VpiName());
        fieldTypes.emplace_back(rt->Actual_typespec());
      }
    }
    VectorOfany *orig = op->Operands();
    if (orig->size() == 1) {
      for (auto oper : *orig) {
        if (oper->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
          operation *opi = (operation *)oper;
          if (opi->VpiOpType() == vpiAssignmentPatternOp) {
            op = opi;
            orig = op->Operands();
            arrayPattern = false;
            break;
          }
        }
      }
    }
    VectorOfany *ordered = s.MakeAnyVec();
    std::vector<any *> tmp(fieldNames.size());
    any *defaultOp = nullptr;
    int32_t index = 0;
    bool flatten = false;
    for (auto oper : *orig) {
      if (oper->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
        tagged_pattern *tp = (tagged_pattern *)oper;
        const typespec *ttp = nullptr;
        if (const ref_typespec *rt = tp->Typespec()) {
          ttp = rt->Actual_typespec();
        }
        const std::string_view tname = ttp->VpiName();
        // An INDEX key (`'{10: ..., 20: ...}` on an associative or unpacked
        // array of this struct) names an element, not a member: no member
        // name starts with a digit.  This is not a struct pattern -- leave it
        // unflattened.  It was reported as "Undefined pattern key" against the
        // element's members (hdlconvertor std2017 p633).
        if (const std::string_view key = tp->VpiName();
            !key.empty() && std::isdigit(static_cast<unsigned char>(key[0]))) {
          return result;
        }
        bool found = false;
        if (tname == "default") {
          if (arrayPattern) {
            return result;
          }
          defaultOp = oper;
          found = true;
        }
        for (uint32_t i = 0; i < fieldNames.size(); i++) {
          if (tname == fieldNames[i]) {
            tmp[i] = oper;
            found = true;
            break;
          }
        }
        if (found == false) {
          for (uint32_t i = 0; i < fieldTypes.size(); i++) {
            if (ttp->UhdmType() == fieldTypes[i]->UhdmType()) {
              tmp[i] = oper;
              found = true;
              break;
            }
          }
        }
        if (found == false) {
          if (!m_muteError) {
            const std::string errMsg(tname);
            s.GetErrorHandler()(ErrorType::UHDM_UNDEFINED_PATTERN_KEY, errMsg,
                                exp, nullptr);
          }
          return result;
        }
      } else if (oper->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
        return result;
      } else if (oper->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
        return result;
      } else {
        if (index < (int32_t)tmp.size()) {
          tmp[index] = oper;
        } else {
          if (!m_muteError) {
            s.GetErrorHandler()(ErrorType::UHDM_UNDEFINED_PATTERN_KEY,
                                "Out of bound!", exp, nullptr);
          }
        }
      }
      index++;
    }
    index = 0;
    // Re-cloning already-elaborated operands with a FRESH elaborator (no
    // instance, no parent chain) cannot bind any name: every member path in
    // the pattern (`'{wdata: req_i.data, ...}`) would be reported as an
    // unresolved hierarchical reference (CVA6 cva6_hpdcache_if_adapter).
    // The operands were resolved when they were first cloned; mute this one.
    ElaboratorContext elaboratorContext(&s, false, /*muteErrors=*/true);
    for (auto opi : tmp) {
      if (defaultOp && (opi == nullptr)) {
        opi = clone_tree((any *)defaultOp, &elaboratorContext);
        if (opi != nullptr) {
          opi->VpiParent(const_cast<any *>(defaultOp->VpiParent()));
        }
      }
      if (opi == nullptr) {
        if (!m_muteError) {
          const std::string errMsg(fieldNames[index]);
          s.GetErrorHandler()(ErrorType::UHDM_UNMATCHED_FIELD_IN_PATTERN_ASSIGN,
                              errMsg, exp, nullptr);
        }
        return result;
      }
      if (opi->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
        tagged_pattern *tp = (tagged_pattern *)opi;
        const any *patt = tp->Pattern();
        if (patt->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
          constant *c = (constant *)patt;
          if (c->VpiSize() == -1) {
            bool invalidValue = false;
            uint64_t uval = get_uvalue(invalidValue, c);
            if (uval == 1) {
              uint64_t size = ExprEval::size(fieldTypes[index], invalidValue,
                                             nullptr, exp, true, true);
              uint64_t mask = NumUtils::getMask(size);
              uval = mask;
              c->VpiValue("UINT:" + std::to_string(uval));
              c->VpiDecompile(std::to_string(uval));
              c->VpiConstType(vpiUIntConst);
              c->VpiSize(static_cast<int32_t>(size));
            } else if (uval == 0) {
              uint64_t size = ExprEval::size(fieldTypes[index], invalidValue,
                                             nullptr, exp, true, true);
              c->VpiValue("UINT:" + std::to_string(uval));
              c->VpiDecompile(std::to_string(uval));
              c->VpiConstType(vpiUIntConst);
              c->VpiSize(static_cast<int32_t>(size));
            }
          }
        } else if (patt->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
          operation *patt_op = (operation *)patt;
          if (patt_op->VpiOpType() == vpiAssignmentPatternOp) {
            opi = flattenPatternAssignments(s, fieldTypes[index], patt_op);
          }
        }
      }
      ordered->push_back(opi);
      index++;
    }
    operation *opres = (operation *)clone_tree((any *)op, &elaboratorContext);
    opres->VpiParent(const_cast<any *>(op->VpiParent()));
    ref_typespec *rtps = s.MakeRef_typespec();
    opres->Typespec(rtps);
    rtps->Actual_typespec((typespec *)tps);
    opres->Operands(ordered);
    if (flatten) {
      opres->VpiFlattened(true);
    }
    // Flattening
    VectorOfany *flattened = s.MakeAnyVec();
    recursiveFlattening(s, flattened, ordered, fieldTypes);
    for (auto o : *flattened) o->VpiParent(opres);
    opres->Operands(flattened);
    result = opres;
  }
  return result;
}

void ExprEval::prettyPrint(Serializer &s, const any *object, uint32_t indent,
                           std::ostream &out) {
  if (object == nullptr) return;
  UHDM_OBJECT_TYPE type = object->UhdmType();
  for (uint32_t i = 0; i < indent; i++) {
    out << " ";
  }
  switch (type) {
    case UHDM_OBJECT_TYPE::uhdmconstant: {
      constant *c = (constant *)object;
      out << c->VpiDecompile();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmparameter: {
      parameter *p = (parameter *)object;
      std::string_view val = p->VpiValue();
      val = ltrim(val, ':');
      out << val;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmsys_func_call: {
      sys_func_call *sysFuncCall = (sys_func_call *)object;
      out << sysFuncCall->VpiName() << "(";
      if (sysFuncCall->Tf_call_args()) {
        for (uint32_t i = 0; i < sysFuncCall->Tf_call_args()->size(); i++) {
          prettyPrint(s, sysFuncCall->Tf_call_args()->at(i), 0, out);
          if (i < sysFuncCall->Tf_call_args()->size() - 1) {
            out << ",";
          }
        }
      }
      out << ")";
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmenum_const: {
      enum_const *c = (enum_const *)object;
      std::string_view val = c->VpiValue();
      val = ltrim(val, ':');
      out << val;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmattribute_name: {
      // VHDL `prefix'name` or `prefix'name(args)`.
      const attribute_name *an = (const attribute_name *)object;
      if (const any *prefix = an->Prefix()) {
        if (const ref_typespec *rt = any_cast<ref_typespec>(prefix)) {
          if (const typespec *ts = rt->Actual_typespec()) out << ts->VpiName();
        } else {
          prettyPrint(s, prefix, 0, out);
        }
      }
      out << "'" << an->VpiName();
      if (an->Arguments() && !an->Arguments()->empty()) {
        out << "(";
        for (uint32_t i = 0; i < an->Arguments()->size(); i++) {
          if (i) out << ", ";
          prettyPrint(s, an->Arguments()->at(i), 0, out);
        }
        out << ")";
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      operation *oper = (operation *)object;
      int32_t opType = oper->VpiOpType();
      switch (opType) {
        case vpiMinusOp:
        case vpiPlusOp:
        case vpiNotOp:
        case vpiBitNegOp:
        case vpiUnaryAndOp:
        case vpiUnaryNandOp:
        case vpiUnaryOrOp:
        case vpiUnaryNorOp:
        case vpiUnaryXorOp:
        case vpiUnaryXNorOp:
        case vpiPreIncOp:
        case vpiPreDecOp: {
          static std::unordered_map<int32_t, std::string_view> opToken = {
              {vpiMinusOp, "-"},    {vpiPlusOp, "+"},
              {vpiNotOp, "!"},      {vpiBitNegOp, "~"},
              {vpiUnaryAndOp, "&"}, {vpiUnaryNandOp, "~&"},
              {vpiUnaryOrOp, "|"},  {vpiUnaryNorOp, "~|"},
              {vpiUnaryXorOp, "^"}, {vpiUnaryXNorOp, "~^"},
              {vpiPreIncOp, "++"},  {vpiPreDecOp, "--"},
          };
          std::stringstream out_op0;
          prettyPrint(s, oper->Operands()->at(0), 0, out_op0);
          out << opToken[opType] << out_op0.str();
          break;
        }
        case vpiSubOp:
        case vpiDivOp:
        case vpiModOp:
        case vpiEqOp:
        case vpiNeqOp:
        case vpiCaseEqOp:
        case vpiCaseNeqOp:
        case vpiGtOp:
        case vpiGeOp:
        case vpiLtOp:
        case vpiLeOp:
        case vpiLShiftOp:
        case vpiRShiftOp:
        case vpiAddOp:
        case vpiMultOp:
        case vpiLogAndOp:
        case vpiLogOrOp:
        case vpiBitAndOp:
        case vpiBitOrOp:
        case vpiBitXorOp:
        case vpiBitXNorOp:
        case vpiArithLShiftOp:
        case vpiArithRShiftOp:
        case vpiPowerOp:
        case vpiImplyOp:
        case vpiNonOverlapImplyOp:
        case vpiOverlapImplyOp: {
          static std::unordered_map<int32_t, std::string_view> opToken = {
              {vpiMinusOp, "-"},
              {vpiPlusOp, "+"},
              {vpiNotOp, "!"},
              {vpiBitNegOp, "~"},
              {vpiUnaryAndOp, "&"},
              {vpiUnaryNandOp, "~&"},
              {vpiUnaryOrOp, "|"},
              {vpiUnaryNorOp, "~|"},
              {vpiUnaryXorOp, "^"},
              {vpiUnaryXNorOp, "~^"},
              {vpiSubOp, "-"},
              {vpiDivOp, "/"},
              {vpiModOp, "%"},
              {vpiEqOp, "=="},
              {vpiNeqOp, "!="},
              {vpiCaseEqOp, "==="},
              {vpiCaseNeqOp, "!=="},
              {vpiGtOp, ">"},
              {vpiGeOp, ">="},
              {vpiLtOp, "<"},
              {vpiLeOp, "<="},
              {vpiLShiftOp, "<<"},
              {vpiRShiftOp, ">>"},
              {vpiAddOp, "+"},
              {vpiMultOp, "*"},
              {vpiLogAndOp, "&&"},
              {vpiLogOrOp, "||"},
              {vpiBitAndOp, "&"},
              {vpiBitOrOp, "|"},
              {vpiBitXorOp, "^"},
              {vpiBitXNorOp, "^~"},
              {vpiArithLShiftOp, "<<<"},
              {vpiArithRShiftOp, ">>>"},
              {vpiPowerOp, "**"},
              {vpiImplyOp, "->"},
              {vpiNonOverlapImplyOp, "|=>"},
              {vpiOverlapImplyOp, "|->"},
          };
          std::stringstream out_op0;
          prettyPrint(s, oper->Operands()->at(0), 0, out_op0);
          std::stringstream out_op1;
          prettyPrint(s, oper->Operands()->at(1), 0, out_op1);
          out << out_op0.str() << " " << opToken[opType] << " "
              << out_op1.str();
          break;
        }
        // VHDL operators with no VPI operation type (docs/vhdl.md), printed
        // in VHDL syntax.
        case vpiAbsOp:
        case vpiConditionOperatorOp: {
          std::stringstream out_op0;
          prettyPrint(s, oper->Operands()->at(0), 0, out_op0);
          out << (opType == vpiAbsOp ? "abs " : "?? ") << out_op0.str();
          break;
        }
        case vpiVhdlModOp:
        case vpiRolOp:
        case vpiRorOp:
        case vpiVhdlSlaOp:
        case vpiVhdlSraOp:
        case vpiBitNandOp:
        case vpiBitNorOp:
        case vpiMatchEqOp:
        case vpiMatchNeqOp:
        case vpiMatchLtOp:
        case vpiMatchLeOp:
        case vpiMatchGtOp:
        case vpiMatchGeOp: {
          static std::unordered_map<int32_t, std::string_view> opToken = {
              {vpiVhdlModOp, "mod"},  {vpiRolOp, "rol"},
              {vpiRorOp, "ror"},      {vpiVhdlSlaOp, "sla"},
              {vpiVhdlSraOp, "sra"},  {vpiBitNandOp, "nand"},
              {vpiBitNorOp, "nor"},   {vpiMatchEqOp, "?="},
              {vpiMatchNeqOp, "?/="}, {vpiMatchLtOp, "?<"},
              {vpiMatchLeOp, "?<="},  {vpiMatchGtOp, "?>"},
              {vpiMatchGeOp, "?>="},
          };
          std::stringstream out_op0;
          prettyPrint(s, oper->Operands()->at(0), 0, out_op0);
          std::stringstream out_op1;
          prettyPrint(s, oper->Operands()->at(1), 0, out_op1);
          out << out_op0.str() << " " << opToken[opType] << " "
              << out_op1.str();
          break;
        }
        case vpiConditionOp: {
          std::stringstream out_op0;
          prettyPrint(s, oper->Operands()->at(0), 0, out_op0);
          std::stringstream out_op1;
          prettyPrint(s, oper->Operands()->at(1), 0, out_op1);
          std::stringstream out_op2;
          prettyPrint(s, oper->Operands()->at(2), 0, out_op2);
          out << out_op0.str() << " ? " << out_op1.str() << " : "
              << out_op2.str();
          break;
        }
        case vpiConcatOp:
        case vpiAssignmentPatternOp: {
          switch (opType) {
            case vpiConcatOp: {
              out << "{";
              break;
            }
            case vpiAssignmentPatternOp: {
              out << "'{";
              break;
            }
            default: {
              break;
            }
          };
          for (uint32_t i = 0; i < oper->Operands()->size(); i++) {
            prettyPrint(s, oper->Operands()->at(i), 0, out);
            if (i < oper->Operands()->size() - 1) {
              out << ",";
            }
          }
          out << "}";
          break;
        }
        case vpiMultiConcatOp: {
          std::stringstream mult;
          prettyPrint(s, oper->Operands()->at(0), 0, mult);
          std::stringstream op;
          prettyPrint(s, oper->Operands()->at(1), 0, op);
          out << "{" << mult.str() << "{" << op.str() << "}}";
          break;
        }
        case vpiEventOrOp: {
          std::stringstream op[2];
          prettyPrint(s, oper->Operands()->at(0), 0, op[0]);
          prettyPrint(s, oper->Operands()->at(1), 0, op[1]);
          out << op[0].str() << " or " << op[1].str();
          break;
        }
        case vpiInsideOp: {
          prettyPrint(s, oper->Operands()->at(0), 0, out);
          out << " inside {";
          for (uint32_t i = 1; i < oper->Operands()->size(); i++) {
            prettyPrint(s, oper->Operands()->at(i), 0, out);
            if (i < oper->Operands()->size() - 1) {
              out << ",";
            }
          }
          out << "}";
          break;
        }
        case vpiNullOp: {
          break;
        }
          /*
            { vpiListOp, "," },
            { vpiMinTypMaxOp, ":" },
          */
        case vpiPosedgeOp: {
          std::stringstream op;
          prettyPrint(s, oper->Operands()->at(0), 0, op);
          out << "posedge " << op.str();
          break;
        }
        case vpiNegedgeOp: {
          std::stringstream op;
          prettyPrint(s, oper->Operands()->at(0), 0, op);
          out << "negedge " << op.str();
          break;
        }
        case vpiPostIncOp: {
          std::stringstream op;
          prettyPrint(s, oper->Operands()->at(0), 0, op);
          out << op.str() << "++";
          break;
        }
        case vpiPostDecOp: {
          std::stringstream op;
          prettyPrint(s, oper->Operands()->at(0), 0, op);
          out << op.str() << "--";
          break;
        }

          /*
            { vpiAcceptOnOp, "accept_on" },
            { vpiRejectOnOp, "reject_on" },
            { vpiSyncAcceptOnOp, "sync_accept_on" },
            { vpiSyncRejectOnOp, "sync_reject_on" },
            { vpiOverlapFollowedByOp, "overlapped followed_by" },
            { vpiNonOverlapFollowedByOp, "nonoverlapped followed_by" },
            { vpiNexttimeOp, "nexttime" },
            { vpiAlwaysOp, "always" },
            { vpiEventuallyOp, "eventually" },
            { vpiUntilOp, "until" },
            { vpiUntilWithOp, "until_with" },
            { vpiUnaryCycleDelayOp, "##" },
            { vpiCycleDelayOp, "##" },
            { vpiIntersectOp, "intersection" },
            { vpiFirstMatchOp, "first_match" },
            { vpiThroughoutOp, "throughout" },
            { vpiWithinOp, "within" },
            { vpiRepeatOp, "[=]" },
            { vpiConsecutiveRepeatOp, "[*]" },
            { vpiGotoRepeatOp, "[->]" },
            { vpiMatchOp, "match" },
            { vpiCastOp, "type'" },
            { vpiIffOp, "iff" },
            { vpiWildEqOp, "==?" },
            { vpiWildNeqOp, "!=?" },
            { vpiStreamLROp, "{>>}" },
            { vpiStreamRLOp, "{<<}" },
            { vpiMatchedOp, ".matched" },
            { vpiTriggeredOp, ".triggered" },
            { vpiMultiAssignmentPatternOp, "{n{}}" },
            { vpiIfOp, "if" },
            { vpiIfElseOp, "if–else" },
            { vpiCompAndOp, "and" },
            { vpiCompOrOp, "or" },
            { vpiImpliesOp, "implies" },
            { vpiTypeOp, "type" },
            { vpiAssignmentOp, "=" },
          */

        default:
          break;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmpart_select: {
      part_select *ps = (part_select *)object;
      prettyPrint(s, ps->Left_range(), 0, out);
      out << ":";
      prettyPrint(s, ps->Right_range(), 0, out);
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmindexed_part_select: {
      indexed_part_select *ps = (indexed_part_select *)object;
      prettyPrint(s, ps->Base_expr(), 0, out);
      if (ps->VpiIndexedPartSelectType() == vpiPosIndexed)
        out << "+";
      else
        out << "-";
      out << ":";
      prettyPrint(s, ps->Width_expr(), 0, out);
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmref_obj: {
      out << object->VpiName();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmvar_select: {
      var_select *vs = (var_select *)object;
      out << vs->VpiName();
      for (uint32_t i = 0; i < vs->Exprs()->size(); i++) {
        out << "[";
        prettyPrint(s, vs->Exprs()->at(i), 0, out);
        out << "]";
      }
      break;
    }
    default: {
      break;
    }
  }
}

uint64_t ExprEval::size(const any *ts, bool &invalidValue, const any *inst,
                        const any *pexpr, bool full, bool muteError) {
  if (ts == nullptr) return 0;
  uint64_t bits = 0;
  VectorOfrange *ranges = nullptr;
  UHDM_OBJECT_TYPE ttps = ts->UhdmType();
  if (ttps == uhdmref_typespec) {
    ref_typespec *rtps = (ref_typespec *)ts;
    ts = rtps->Actual_typespec();
    ttps = ts->UhdmType();
  }
  switch (ttps) {
    case UHDM_OBJECT_TYPE::uhdmhier_path: {
      ts = decodeHierPath((hier_path *)ts, invalidValue, inst, nullptr,
                          ReturnType::TYPESPEC);
      if (ts)
        bits = size(ts, invalidValue, inst, pexpr, full);
      else
        invalidValue = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmarray_typespec: {
      array_typespec *lts = (array_typespec *)ts;
      ranges = lts->Ranges();
      if (!full) {
        bits = 1;
      } else if (const ref_typespec *rt = lts->Elem_typespec()) {
        bits = size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmshort_real_typespec: {
      bits = 32;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmreal_typespec: {
      // `real` is an IEEE 754 double (LRM 6.12).
      bits = 64;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmtime_typespec: {
      // `time` is a 64-bit unsigned integer (LRM 6.11).
      bits = 64;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbyte_typespec: {
      bits = 8;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmshort_int_typespec: {
      bits = 16;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmint_typespec: {
      int_typespec *its = (int_typespec *)ts;
      bits = 32;
      ranges = its->Ranges();
      if (ranges) {
        bits = 1;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmlong_int_typespec: {
      bits = 64;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdminteger_typespec: {
      integer_typespec *itps = (integer_typespec *)ts;
      std::string_view val = itps->VpiValue();
      if (val.empty()) {
        bits = 32;
      } else if (val.find("UINT:") == 0) {
        val.remove_prefix(std::string_view("UINT:").length());
        if (NumUtils::parseUint64(val, &bits) == nullptr) {
          bits = 32;
        }
      } else if (val.find("INT:") == 0) {
        val.remove_prefix(std::string_view("INT:").length());
        if (NumUtils::parseIntLenient(val, &bits) == nullptr) {
          bits = 32;
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbit_typespec: {
      bits = 1;
      bit_typespec *lts = (bit_typespec *)ts;
      ranges = lts->Ranges();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmlogic_typespec: {
      bits = 1;
      logic_typespec *lts = (logic_typespec *)ts;
      ranges = lts->Ranges();
      // A packed array whose element is a typedef — `typedef logic[31:0] word;
      // word [1:0]` — carries the element type in Elem_typespec.  The element
      // width must multiply the outer range(s) below; without this the element
      // is treated as 1 bit and e.g. a `word[1:0]` function return is sized 2
      // instead of 2*32=64 (truncating the return value).  Mirrors the
      // array_typespec / packed_array_typespec cases.
      if (full) {
        if (const ref_typespec *rt = lts->Elem_typespec()) {
          bool tmpInvalidValue = false;
          uint64_t tmpS =
              size(rt->Actual_typespec(), tmpInvalidValue, inst, pexpr, full);
          if (!tmpInvalidValue) bits = tmpS;
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmstring_typespec: {
      bits = 0;
      invalidValue = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmunsupported_typespec: {
      bits = 0;
      invalidValue = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmlogic_net: {
      bits = 1;
      logic_net *lts = (logic_net *)ts;
      if (const ref_typespec *rt = lts->Typespec()) {
        bool tmpInvalidValue = false;
        uint64_t tmpS =
            size(rt->Actual_typespec(), tmpInvalidValue, inst, pexpr, full);
        if (tmpInvalidValue == false) {
          bits = tmpS;
        }
      }
      ranges = lts->Ranges();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmlogic_var: {
      bits = 1;
      logic_var *lts = (logic_var *)ts;
      if (const ref_typespec *rt = lts->Typespec()) {
        bool tmpInvalidValue = false;
        uint64_t tmpS =
            size(rt->Actual_typespec(), tmpInvalidValue, inst, pexpr, full);
        if (tmpInvalidValue == false) {
          bits = tmpS;
        }
      }
      ranges = lts->Ranges();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbit_var: {
      bits = 1;
      bit_var *lts = (bit_var *)ts;
      if (const ref_typespec *rt = lts->Typespec()) {
        bits = size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      ranges = lts->Ranges();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbyte_var: {
      bits = 8;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmstruct_var: {
      if (const ref_typespec *rt = ((const struct_var *)ts)->Typespec()) {
        bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmarray_var: {
      const array_var *var = (array_var *)ts;
      const VectorOfvariables *vars = var->Variables();
      if (vars && !vars->empty()) {
        variables *regv = vars->at(0);
        if (const ref_typespec *rt = regv->Typespec()) {
          bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
        }
        ranges = var->Ranges();
      } else if (const ref_typespec *rt = var->Typespec()) {
        // No element variables: an array variable declared through an
        // UNPACKED-ARRAY TYPEDEF (`typedef logic [7:0] T[1:0]; T y;`) carries
        // only its array_typespec, and Variables() is null.  It was
        // dereferenced unconditionally and crashed $bits / $size of such a
        // variable (ivtest sv_typedef_scope2, sv_typedef_nested_array,
        // module_port_typedef_array1, sv_darray_function).  The typespec holds
        // the element type and the ranges, so size it from there.
        bits = size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      } else {
        invalidValue = true;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmstruct_net: {
      if (const ref_typespec *rt = ((const struct_net *)ts)->Typespec()) {
        bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmstruct_typespec: {
      struct_typespec *sts = (struct_typespec *)ts;
      if (VectorOftypespec_member *members = sts->Members()) {
        for (typespec_member *member : *members) {
          if (const ref_typespec *rt = member->Typespec()) {
            bits +=
                size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
          }
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmenum_var: {
      if (const ref_typespec *rt = ((const enum_var *)ts)->Typespec()) {
        bits = size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmenum_typespec: {
      if (const ref_typespec *rt =
              ((const enum_typespec *)ts)->Base_typespec()) {
        bits = size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      } else {
        // IEEE 1800-2017 6.19: an enum declared without a base type is an
        // `int` -- 32 bits.  `$bits(bp_fe_icache_op_e)` folded to 0 and
        // black-parrot's icache packet width came out 40 instead of 72.
        bits = 32;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmunion_typespec: {
      union_typespec *sts = (union_typespec *)ts;
      if (VectorOftypespec_member *members = sts->Members()) {
        for (typespec_member *member : *members) {
          if (const ref_typespec *rt = member->Typespec()) {
            uint64_t max =
                size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
            if (max > bits) bits = max;
          }
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmconstant: {
      constant *c = (constant *)ts;
      bits = c->VpiSize();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmenum_const: {
      enum_const *c = (enum_const *)ts;
      bits = c->VpiSize();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmref_obj: {
      ref_obj *ref = (ref_obj *)ts;
      const any *act = ref->Actual_group();
      if (act == nullptr) {
        std::string_view name = ref->VpiName();
        act = getObject(name, inst, pexpr, muteError);
      }
      if (act) {
        bits = size(act, invalidValue, inst, pexpr, full);
      } else {
        invalidValue = true;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      operation *tsop = (operation *)ts;
      if (tsop->VpiOpType() == vpiConcatOp) {
        if (auto ops = tsop->Operands()) {
          for (auto op : *ops) {
            bits += size(op, invalidValue, inst, pexpr, full);
          }
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmpacked_array_typespec: {
      packed_array_typespec *tmp = (packed_array_typespec *)ts;
      if (const ref_typespec *rt = tmp->Elem_typespec()) {
        bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      ranges = tmp->Ranges();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmtypespec_member: {
      if (const ref_typespec *rt = ((const typespec_member *)ts)->Typespec()) {
        bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmio_decl: {
      if (const ref_typespec *rt = ((const io_decl *)ts)->Typespec()) {
        bits += size(rt->Actual_typespec(), invalidValue, inst, pexpr, full);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbit_select: {
      bits = 1;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmpart_select: {
      const part_select *sel = (part_select *)ts;
      const expr *lexpr = sel->Left_range();
      const expr *rexpr = sel->Right_range();
      int64_t lv =
          getValue(reduceExpr(lexpr, invalidValue, inst, pexpr, muteError));

      int64_t rv =
          getValue(reduceExpr(rexpr, invalidValue, inst, pexpr, muteError));

      if (lv > rv)
        bits = ((lv - rv) + 1);
      else
        bits = ((rv - lv) + 1);
      break;
    }
    default:
      invalidValue = true;
      break;
  }

  if (ranges && !ranges->empty()) {
    if (!full) {
      const range *last_range = ranges->back();
      const expr *lexpr = last_range->Left_expr();
      const expr *rexpr = last_range->Right_expr();
      int64_t lv =
          getValue(reduceExpr(lexpr, invalidValue, inst, pexpr, muteError));

      int64_t rv =
          getValue(reduceExpr(rexpr, invalidValue, inst, pexpr, muteError));

      if (lv > rv)
        bits = bits * (lv - rv + 1);
      else
        bits = bits * (rv - lv + 1);
    } else {
      for (const range *ran : *ranges) {
        const expr *lexpr = ran->Left_expr();
        const expr *rexpr = ran->Right_expr();
        int64_t lv =
            getValue(reduceExpr(lexpr, invalidValue, inst, pexpr, muteError));

        int64_t rv =
            getValue(reduceExpr(rexpr, invalidValue, inst, pexpr, muteError));

        if (lv > rv)
          bits = bits * (lv - rv + 1);
        else
          bits = bits * (rv - lv + 1);
      }
    }
  }
  return bits;
}

uint64_t ExprEval::size(const vpiHandle typespec, bool &invalidValue,
                        const vpiHandle inst, const vpiHandle pexpr, bool full,
                        bool muteError) {
  const UHDM::any *vpiHandle_typespec =
      (UHDM::any *)((uhdm_handle *)typespec)->object;
  const UHDM::any *vpiHandle_inst =
      !inst ? nullptr : (UHDM::any *)((uhdm_handle *)inst)->object;
  const UHDM::any *vpiHandle_pexpr =
      !pexpr ? nullptr : (UHDM::any *)((uhdm_handle *)pexpr)->object;
  return size(vpiHandle_typespec, invalidValue, vpiHandle_inst, vpiHandle_pexpr,
              full, muteError);
}

static bool getStringVal(std::string &result, expr *val) {
  if (const constant *hs0 = any_cast<const constant *>(val)) {
    if (s_vpi_value *sval = String2VpiValue(hs0->VpiValue())) {
      if (sval->format == vpiStringVal || sval->format == vpiBinStrVal ||
          sval->format == vpiHexStrVal || sval->format == vpiOctStrVal ||
          sval->format == vpiDecStrVal) {
        result = sval->value.str;
        if (sval->value.str) delete[] sval->value.str;
        delete sval;
        return true;
      } else {
        delete sval;
      }
    }
  }
  return false;
}

void resize(expr *resizedExp, int32_t size) {
  ExprEval eval;
  constant *c = any_cast<constant *>(resizedExp);
  if (c && c->VpiDecompile() == "'1") {
    uint64_t mask = NumUtils::getMask(size);
    c->VpiValue("UINT:" + std::to_string(mask));
    c->VpiDecompile(std::to_string(mask));
    c->VpiConstType(vpiUIntConst);
  }
}

// ---------------------------------------------------------------- VHDL TIME
// A VHDL physical literal of type TIME (`1 ns`, `1000 ps`, `T` bound to
// `10 ns`) is a constant of type vpiTimeConst: its value is the number
// written, its decompile ends with the unit.  Folding such operands by their
// raw numbers ignores the unit (`1 ns = 1000 ps` folded to false, Surelog
// #4805).  TIME values are scaled to femtoseconds, the primary unit (LRM
// 16.3), before they are compared, added, subtracted or divided.  A value
// that cannot be scaled is not folded.
namespace {
struct TimeUnit {
  const char *name;
  int64_t fs;
};
constexpr TimeUnit kTimeUnits[] = {{"fs", 1LL},
                                   {"ps", 1000LL},
                                   {"ns", 1000000LL},
                                   {"us", 1000000000LL},
                                   {"ms", 1000000000000LL},
                                   {"sec", 1000000000000000LL},
                                   {"min", 60000000000000000LL},
                                   {"hr", 3600000000000000000LL}};

bool isTimeConst(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  return c != nullptr && c->VpiConstType() == vpiTimeConst;
}

// The value of a TIME constant in femtoseconds, and the femtoseconds of the
// unit it is written in.
bool timeConstFs(const any *e, int64_t &fs, int64_t &unitFs) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr || c->VpiConstType() != vpiTimeConst) return false;
  std::string unit;
  for (char ch : c->VpiDecompile()) {
    if (std::isalpha((unsigned char)ch))
      unit += (char)std::tolower((unsigned char)ch);
    else
      unit.clear();
  }
  const TimeUnit *u = nullptr;
  for (const TimeUnit &t : kTimeUnits)
    if (unit == t.name) u = &t;
  if (u == nullptr) return false;
  std::string_view v = c->VpiValue();
  const size_t colon = v.find(':');
  if (colon == std::string_view::npos) return false;
  std::string num;
  for (char ch : v.substr(colon + 1))
    if (ch != '_') num += ch;
  if (num.empty() ||
      num.find_first_not_of("0123456789.eE+") != std::string::npos)
    return false;
  char *end = nullptr;
  const long double n = std::strtold(num.c_str(), &end);
  if (end == nullptr || *end != 0 || !std::isfinite((double)n) || n < 0)
    return false;
  // Rounded to the resolution limit, the femtosecond.
  const long double f = std::nearbyint(n * (long double)u->fs);
  if (f >= 9.2e18L) return false;
  fs = (int64_t)f;
  unitFs = u->fs;
  return true;
}

// A TIME constant of `fs` femtoseconds, written in the unit of `unitFs` when
// it is a whole number of it, else in femtoseconds.  Negative: none (a TIME
// literal is not negative; the operation is kept).
constant *makeTimeConst(Serializer &s, int64_t fs, int64_t unitFs) {
  if (fs < 0) return nullptr;
  const TimeUnit *u = &kTimeUnits[0];
  for (const TimeUnit &t : kTimeUnits)
    if (t.fs == unitFs && fs % t.fs == 0) u = &t;
  const std::string n = std::to_string(fs / u->fs);
  constant *c = s.MakeConstant();
  c->VpiValue("UINT:" + n);
  c->VpiDecompile(n + u->name);
  c->VpiSize(64);
  c->VpiConstType(vpiTimeConst);
  return c;
}

// An integer operand of a TIME operation (`T * 2`, `T / 4`): an integer
// constant, not a real.
bool timeIntOperand(ExprEval &eval, const any *e, int64_t &v) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return false;
  switch (c->VpiConstType()) {
    case vpiTimeConst:
    case vpiRealConst:
    case vpiStringConst:
      return false;
    default:
      break;
  }
  if (c->VpiValue().find("REAL:") == 0) return false;
  bool invalid = false;
  v = eval.get_value(invalid, c);
  return !invalid;
}
}  // namespace

// An operation of `op`'s type on the reduced operands `r0` (and `r1`), when
// one of them is a TIME constant: `isTime` is then set, and the result is
// the folded constant, or `op` itself when it does not fold.
static expr *foldTimeOp(ExprEval &eval, operation *op, expr *r0, expr *r1,
                        bool &isTime) {
  isTime = isTimeConst(r0) || isTimeConst(r1);
  if (!isTime) return nullptr;
  Serializer &s = *op->GetSerializer();
  const int32_t optype = op->VpiOpType();
  int64_t f0 = 0, u0 = 0, f1 = 0, u1 = 0;
  const bool t0 = timeConstFs(r0, f0, u0);
  const bool t1 = r1 != nullptr && timeConstFs(r1, f1, u1);
  auto boolConst = [&](bool val) {
    constant *c = s.MakeConstant();
    c->VpiValue(std::string("BIN:") + (val ? "1" : "0"));
    c->VpiDecompile(val ? "1" : "0");
    c->VpiSize(1);
    c->VpiConstType(vpiBinaryConst);
    return c;
  };
  if (r1 == nullptr) {
    // Unary minus of a TIME value: negative, not a TIME constant.
    return op;
  }
  if (t0 && t1) {
    const int64_t unit = std::min(u0, u1);
    switch (optype) {
      case vpiEqOp:
        return boolConst(f0 == f1);
      case vpiNeqOp:
        return boolConst(f0 != f1);
      case vpiLtOp:
        return boolConst(f0 < f1);
      case vpiLeOp:
        return boolConst(f0 <= f1);
      case vpiGtOp:
        return boolConst(f0 > f1);
      case vpiGeOp:
        return boolConst(f0 >= f1);
      case vpiAddOp:
        if (f0 > std::numeric_limits<int64_t>::max() - f1) return op;
        if (constant *c = makeTimeConst(s, f0 + f1, unit)) return c;
        return op;
      case vpiSubOp:
        if (constant *c = makeTimeConst(s, f0 - f1, unit)) return c;
        return op;
      case vpiDivOp: {
        // TIME / TIME: a universal integer.
        if (f1 == 0) return op;
        const int64_t q = f0 / f1;
        constant *c = s.MakeConstant();
        c->VpiValue("INT:" + std::to_string(q));
        c->VpiDecompile(std::to_string(q));
        c->VpiSize(64);
        c->VpiConstType(vpiIntConst);
        return c;
      }
      case vpiModOp:  // rem; both operands are not negative
        if (f1 == 0) return op;
        if (constant *c = makeTimeConst(s, f0 % f1, unit)) return c;
        return op;
      default:
        return op;
    }
  }
  int64_t k = 0;
  if (t0 && !isTimeConst(r1) && timeIntOperand(eval, r1, k)) {
    switch (optype) {
      case vpiMultOp: {
        if (k < 0) return op;
        if (k != 0 && f0 > std::numeric_limits<int64_t>::max() / k) return op;
        if (constant *c = makeTimeConst(s, f0 * k, u0)) return c;
        return op;
      }
      case vpiDivOp:
        if (k <= 0) return op;
        if (constant *c = makeTimeConst(s, f0 / k, u0)) return c;
        return op;
      default:
        return op;
    }
  }
  if (t1 && !isTimeConst(r0) && timeIntOperand(eval, r0, k) &&
      optype == vpiMultOp) {
    if (k < 0) return op;
    if (k != 0 && f1 > std::numeric_limits<int64_t>::max() / k) return op;
    if (constant *c = makeTimeConst(s, f1 * k, u1)) return c;
    return op;
  }
  return op;
}

// Whether `c` is the value of a VHDL character literal: its decompiled
// text is `'x'` (CHARACTER's 'a', a literal of a character enumeration of
// the design, an element of a string folded by stringElement).
static bool isCharLiteralConst(const any *e, char &ch) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return false;
  std::string_view d = c->VpiDecompile();
  if (d.size() != 3 || d[0] != '\'' || d[2] != '\'') return false;
  ch = d[1];
  return true;
}

// The type a character literal constant is of, for an ordering compare:
// the name of its enumeration type, empty for CHARACTER (whose value is the
// character's code).
static std::string_view charLiteralType(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr || c->Typespec() == nullptr) return {};
  if (const enum_typespec *et = c->Typespec()->Actual_typespec<enum_typespec>())
    return et->VpiName();
  return {};
}

// A sized based literal without the `s` marker (`4'b1111`, `8'hff`): an
// unsigned operand (LRM 5.7.1).
static bool isUnsignedLiteral(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr || c->VpiSize() <= 0) return false;
  switch (c->VpiConstType()) {
    case vpiBinaryConst:
    case vpiHexConst:
    case vpiOctConst:
    case vpiDecConst:
      break;
    default:
      return false;
  }
  const std::string_view d = c->VpiDecompile();
  const size_t q = d.find('\'');
  if (q == std::string_view::npos || q == 0 || q + 1 >= d.size()) return false;
  if (d[q + 1] == 's' || d[q + 1] == 'S') return false;
  if (const ref_typespec *rt = c->Typespec()) {
    if (const typespec *ts = rt->Actual_typespec()) {
      if (const logic_typespec *lt = any_cast<const logic_typespec *>(ts))
        if (lt->VpiSigned()) return false;
      if (const bit_typespec *bt = any_cast<const bit_typespec *>(ts))
        if (bt->VpiSigned()) return false;
      if (any_cast<const int_typespec *>(ts) ||
          any_cast<const integer_typespec *>(ts))
        return false;
    }
  }
  return true;
}

// The width at which a signed based literal with no x/z digit is the two's
// complement of its bits (LRM 5.7.1), or 0 when `e` is not one.  A sized
// literal (`12'shFFE`, `1'sb1`) is of its size; an unsized one
// (`'shFFFFFFFF`, `'sd5`) is of 32 bits, when its digits fit in them.  A
// parameter's value keeps the literal's decompile over an INT / UINT value
// (`.P(12'sd7)` is INT:7).
static int32_t signedLiteralWidth(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return 0;
  switch (c->VpiConstType()) {
    case vpiBinaryConst:
    case vpiHexConst:
    case vpiOctConst:
    case vpiDecConst:
    case vpiIntConst:
    case vpiUIntConst:
      break;
    default:
      return 0;
  }
  const std::string_view d = c->VpiDecompile();
  const size_t q = d.find('\'');
  if (q == std::string_view::npos || q + 1 >= d.size()) return 0;
  if (d[q + 1] != 's' && d[q + 1] != 'S') return 0;
  std::string_view v = c->VpiValue();
  std::string_view kind;
  if (const size_t colon = v.find(':'); colon != std::string_view::npos) {
    kind = v.substr(0, colon);
    v.remove_prefix(colon + 1);
  }
  if (v.find_first_of("xXzZ?") != std::string_view::npos) return 0;
  if (q > 0) {
    // Sized.
    if (c->VpiSize() <= 0 || c->VpiSize() >= 64) return 0;
    return c->VpiSize();
  }
  // Unsized: 32 bits, if the digits fit in them.
  int base = 0;
  if (kind == "BIN")
    base = 2;
  else if (kind == "OCT")
    base = 8;
  else if (kind == "HEX")
    base = 16;
  else if (kind == "DEC" || kind == "UINT")
    base = 10;
  if (base == 0 || v.empty()) return 0;
  uint64_t value = 0;
  for (char ch : v) {
    if (ch == '_') continue;
    int digit;
    if (ch >= '0' && ch <= '9')
      digit = ch - '0';
    else if (ch >= 'a' && ch <= 'f')
      digit = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'F')
      digit = ch - 'A' + 10;
    else
      return 0;
    if (digit >= base) return 0;
    value = value * base + digit;
    if (value > 0xFFFFFFFFull) return 0;
  }
  return 32;
}

static bool signedLiteral(const any *e) { return signedLiteralWidth(e) > 0; }

// An unsized based literal without the `s` marker (`'hFFFFFFFF`, `'d5`)
// whose digits fit in 32 bits: an unsigned value of 32 bits (LRM 5.7.1).
// Not a fill literal (`'1`).
static bool unsignedUnsizedLiteral(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return false;
  const std::string_view d = c->VpiDecompile();
  if (d.size() < 3 || d[0] != '\'') return false;
  switch (d[1]) {
    case 'h':
    case 'H':
    case 'd':
    case 'D':
    case 'o':
    case 'O':
    case 'b':
    case 'B':
      break;
    default:
      return false;
  }
  std::string_view v = c->VpiValue();
  std::string_view kind;
  if (const size_t colon = v.find(':'); colon != std::string_view::npos) {
    kind = v.substr(0, colon);
    v.remove_prefix(colon + 1);
  }
  int base = 0;
  if (kind == "BIN")
    base = 2;
  else if (kind == "OCT")
    base = 8;
  else if (kind == "HEX")
    base = 16;
  else if (kind == "DEC" || kind == "UINT")
    base = 10;
  if (base == 0 || v.empty()) return false;
  uint64_t value = 0;
  for (char ch : v) {
    if (ch == '_') continue;
    int digit;
    if (ch >= '0' && ch <= '9')
      digit = ch - '0';
    else if (ch >= 'a' && ch <= 'f')
      digit = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'F')
      digit = ch - 'A' + 10;
    else
      return false;
    if (digit >= base) return false;
    value = value * base + digit;
    if (value > 0xFFFFFFFFull) return false;
  }
  return true;
}

// The width of an operand of a comparison, for the unsigned comparison of
// LRM 11.8.1: a sized literal's size; an unsized literal is of 32 bits,
// and so is a number (INT, or plain digits as UINT) that fits in 32 bits,
// unless its type is `longint`.  `size` is the operand's own VpiSize, read
// before an unsized fill was resized; 0 when not known.
static int32_t compareOperandWidth(const any *e, int32_t size,
                                   const any *orig) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return size;
  const std::string_view d = c->VpiDecompile();
  const size_t q = d.find('\'');
  if (q != std::string_view::npos) {
    if (q > 0) return size;
    if (unsignedUnsizedLiteral(c)) return 32;
    return signedLiteralWidth(c);
  }
  if (const ref_typespec *rt = c->Typespec())
    if (const typespec *ts = rt->Actual_typespec())
      if (any_cast<const long_int_typespec *>(ts)) return 64;
  if (size > 0 && size < 64) return size;
  // A number folded from a parameter is of the parameter's type; from a
  // literal (`5`, `-1`), of 32 bits.
  const any *o = orig;
  if (const operation *op = any_cast<const operation *>(o)) {
    const int32_t t = op->VpiOpType();
    if ((t == vpiMinusOp || t == vpiPlusOp) && op->Operands() &&
        op->Operands()->size() == 1)
      o = op->Operands()->at(0);
  }
  if (const ref_obj *r = any_cast<const ref_obj *>(o)) {
    const parameter *p = any_cast<const parameter *>(r->Actual_group());
    if (p == nullptr || p->Typespec() == nullptr) return size;
    const typespec *pts = p->Typespec()->Actual_typespec();
    if (any_cast<const integer_typespec *>(pts)) return 32;
    if (const int_typespec *its = any_cast<const int_typespec *>(pts))
      if (its->Ranges() == nullptr) return 32;
    return size;
  }
  if (any_cast<const constant *>(o) == nullptr) return size;
  if (c->VpiConstType() == vpiIntConst || c->VpiConstType() == vpiUIntConst) {
    std::string_view v = c->VpiValue();
    if (const size_t colon = v.find(':'); colon != std::string_view::npos)
      v.remove_prefix(colon + 1);
    int64_t n = 0;
    if (NumUtils::parseInt64(v, &n) == nullptr) return size;
    if (n >= INT32_MIN && n <= INT32_MAX) return 32;
  }
  return size;
}

// Whether the folded operand `e` of an arithmetic or relational operation is
// signed for LRM 11.8.1: a signed sized literal, a signed value Surelog
// folded to INT, or an unsized decimal number (`0`, a 64-bit UINT written as
// plain digits).  A sized literal without the `s` marker is unsigned.
static bool foldedOperandSigned(const any *e) {
  const constant *c = any_cast<const constant *>(e);
  if (c == nullptr) return false;
  const std::string_view d = c->VpiDecompile();
  if (d.find('\'') != std::string_view::npos) return signedLiteral(c);
  if (c->VpiConstType() == vpiIntConst) return true;
  if (c->VpiConstType() != vpiUIntConst || c->VpiSize() != 64 || d.empty())
    return false;
  for (char ch : d)
    if (!std::isdigit((unsigned char)ch)) return false;
  return true;
}

// When both operands are signed, a signed sized literal's value is
// sign-extended from its width: `12'shFFE < 0` compares -2 with 0, and
// `12'sd7 + 1'sb1` adds -1 (LRM 5.7.1, 11.8.1).  With an unsigned operand
// the expression is unsigned and the bits are read as they are.
static void signExtendSignedLiterals(const any *e0, int64_t &v0, const any *e1,
                                     int64_t &v1) {
  if (!foldedOperandSigned(e0) || !foldedOperandSigned(e1)) return;
  for (auto [e, v] : {std::pair<const any *, int64_t *>{e0, &v0},
                      std::pair<const any *, int64_t *>{e1, &v1}}) {
    if (!signedLiteral(e)) continue;
    const int32_t w = signedLiteralWidth(e);
    const uint64_t mask = (uint64_t(1) << w) - 1;
    uint64_t u = static_cast<uint64_t>(*v) & mask;
    if (u >> (w - 1)) u |= ~mask;
    *v = static_cast<int64_t>(u);
  }
}

// Whether the integral type `ts` is signed.  False with `known` false when
// `ts` does not say.  A logic / bit typespec is not authoritative when it
// says unsigned: Surelog keeps `signed` on the declared object
// (`parameter logic signed [7:0] P`), not on its typespec.
static bool typespecSigned(const typespec *ts, bool &known) {
  known = false;
  if (ts == nullptr) return false;
  switch (ts->UhdmType()) {
    case UHDM_OBJECT_TYPE::uhdmlogic_typespec:
      known = ((const logic_typespec *)ts)->VpiSigned();
      return known;
    case UHDM_OBJECT_TYPE::uhdmbit_typespec:
      known = ((const bit_typespec *)ts)->VpiSigned();
      return known;
    case UHDM_OBJECT_TYPE::uhdmint_typespec:
      known = true;
      return ((const int_typespec *)ts)->VpiSigned();
    case UHDM_OBJECT_TYPE::uhdminteger_typespec:
      known = true;
      return ((const integer_typespec *)ts)->VpiSigned();
    case UHDM_OBJECT_TYPE::uhdmbyte_typespec:
      known = true;
      return ((const byte_typespec *)ts)->VpiSigned();
    case UHDM_OBJECT_TYPE::uhdmshort_int_typespec:
      known = true;
      return ((const short_int_typespec *)ts)->VpiSigned();
    case UHDM_OBJECT_TYPE::uhdmlong_int_typespec:
      known = true;
      return ((const long_int_typespec *)ts)->VpiSigned();
    default:
      return false;
  }
}

// Whether the parameter `par` is signed: its declaration says so on the
// parameter itself, or its type is a signed type.  Unknown for an untyped
// parameter (`parameter P = -5`), whose value decides.
static bool parameterSigned(const parameter *par, bool &known) {
  known = false;
  if (par == nullptr) return false;
  if (par->VpiSigned()) {
    known = true;
    return true;
  }
  const typespec *ts =
      par->Typespec() ? par->Typespec()->Actual_typespec() : nullptr;
  if (ts == nullptr) return false;
  bool tk = false;
  const bool sg = typespecSigned(ts, tk);
  known = true;
  return tk && sg;
}

// The param_assign of the parameter `name` in the scope `inst` or in a scope
// above it.
static const param_assign *scopeParamAssign(std::string_view name,
                                            const any *inst) {
  for (int depth = 0; inst && depth < 16; depth++, inst = inst->VpiParent()) {
    const scope *sc = any_cast<const scope *>(inst);
    if (sc == nullptr || sc->Param_assigns() == nullptr) continue;
    for (const param_assign *pa : *sc->Param_assigns())
      if (pa->Lhs() && pa->Lhs()->VpiName() == name) return pa;
  }
  return nullptr;
}

// The param_assign of a parameter, by name.
using ParamResolver = std::function<const param_assign *(std::string_view)>;

// Whether the operand `e` of a size cast is signed, by the rules of LRM
// 11.8.1 over the expression as written: a literal by its form, a reference
// by its declaration, an operation by its operands.  False with `known`
// false when the expression gives no answer; the caller then falls back on
// the folded value.  The folded value alone cannot tell: `-5` folds to a
// vpiIntConst with no typespec, as does arithmetic over unsigned operands.
// `nested`: `e` is an operand of an operation of the cast's operand.
static bool exprSigned(const any *e, const ParamResolver &resolve, bool &known,
                       bool nested = false) {
  known = false;
  if (e == nullptr) return false;
  switch (e->UhdmType()) {
    case UHDM_OBJECT_TYPE::uhdmconstant: {
      const constant *c = (const constant *)e;
      if (const ref_typespec *rt = c->Typespec()) {
        // The value of a parameter carries the parameter's typespec.
        const typespec *ts = rt->Actual_typespec();
        if (ts == nullptr) return false;
        if (const parameter *par =
                any_cast<const parameter *>(ts->VpiParent())) {
          const bool sg = parameterSigned(par, known);
          if (known) return sg;
        }
        return typespecSigned(ts, known);
      }
      const std::string_view d = c->VpiDecompile();
      if (d.empty()) return false;
      const size_t q = d.find('\'');
      if (q != std::string_view::npos) {
        // A based literal (`8'd5`, `'hF`) is unsigned unless it carries
        // the `s` marker; so are '0 / '1 / 'x / 'z.
        known = true;
        return q + 1 < d.size() && (d[q + 1] == 's' || d[q + 1] == 'S');
      }
      // A negative number is signed, and so is an unsized decimal number
      // (`5`, a vpiUIntConst of 64 bits) written in an operation (`-5`,
      // `1 << 15`).  Other plain numbers do not say: Surelog hands the
      // operand of a cast over already folded when it can, and the folded
      // value of an unsigned expression looks the same (`PartEnd - 4` as
      // INT:96, `unsigned'($clog2(N))` as UINT:6 of 64 bits, a `bit`
      // parameter as UINT:1 of 1 bit).
      if (c->VpiSize() != 64) return false;
      size_t i = 0;
      if (c->VpiConstType() == vpiUIntConst && nested) {
      } else if (c->VpiConstType() == vpiIntConst && d[0] == '-') {
        i = 1;
      } else {
        return false;
      }
      if (i >= d.size()) return false;
      for (; i < d.size(); i++)
        if (!std::isdigit((unsigned char)d[i]) && d[i] != '_') return false;
      known = true;
      return true;
    }
    case UHDM_OBJECT_TYPE::uhdmpart_select:
    case UHDM_OBJECT_TYPE::uhdmindexed_part_select:
    case UHDM_OBJECT_TYPE::uhdmbit_select:
      // 11.8.1: a bit-select or part-select is unsigned.
      known = true;
      return false;
    case UHDM_OBJECT_TYPE::uhdmref_obj: {
      const ref_obj *ro = (const ref_obj *)e;
      const parameter *par = any_cast<const parameter *>(ro->Actual_group());
      if (par == nullptr && ro->Actual_group() != nullptr) return false;
      const param_assign *pa = resolve ? resolve(ro->VpiName()) : nullptr;
      if (par == nullptr && pa != nullptr)
        par = any_cast<const parameter *>(pa->Lhs());
      const bool sg = parameterSigned(par, known);
      if (known) return sg;
      // An untyped parameter has the type of its value (6.20.2).
      if (par != nullptr && pa != nullptr && pa->Rhs() != nullptr &&
          pa->Rhs() != e)
        return exprSigned(pa->Rhs(), nullptr, known);
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmsys_func_call: {
      const std::string_view name = e->VpiName();
      if (name == "$signed" || name == "$unsigned") {
        known = true;
        return name == "$signed";
      }
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      const operation *op = (const operation *)e;
      const VectorOfany *ops = op->Operands();
      const size_t n = ops ? ops->size() : 0;
      auto opSigned = [&](size_t i, bool &k) {
        k = false;
        return i < n ? exprSigned(ops->at(i), resolve, k, true) : false;
      };
      switch (op->VpiOpType()) {
        case vpiMinusOp:
        case vpiPlusOp:
        case vpiBitNegOp:
        // A shift or a power takes the type of its left operand.
        case vpiLShiftOp:
        case vpiRShiftOp:
        case vpiArithLShiftOp:
        case vpiArithRShiftOp:
        case vpiPowerOp:
          return opSigned(0, known);
        case vpiSubOp:
        case vpiDivOp:
        case vpiModOp:
        case vpiAddOp:
        case vpiMultOp:
        case vpiBitAndOp:
        case vpiBitOrOp:
        case vpiBitXorOp:
        case vpiBitXnorOp:
        case vpiConditionOp: {
          // Signed when both operands are (the two branches of ?:);
          // unsigned as soon as one is.
          const size_t first = op->VpiOpType() == vpiConditionOp ? 1 : 0;
          bool k0 = false, k1 = false;
          const bool s0 = opSigned(first, k0);
          const bool s1 = opSigned(first + 1, k1);
          if ((k0 && !s0) || (k1 && !s1)) {
            known = true;
            return false;
          }
          known = k0 && k1;
          return known;
        }
        // Concatenations, comparisons, reductions and logical operators
        // are unsigned.
        case vpiConcatOp:
        case vpiMultiConcatOp:
        case vpiNotOp:
        case vpiUnaryAndOp:
        case vpiUnaryNandOp:
        case vpiUnaryOrOp:
        case vpiUnaryNorOp:
        case vpiUnaryXorOp:
        case vpiUnaryXNorOp:
        case vpiEqOp:
        case vpiNeqOp:
        case vpiCaseEqOp:
        case vpiCaseNeqOp:
        case vpiGtOp:
        case vpiGeOp:
        case vpiLtOp:
        case vpiLeOp:
        case vpiLogAndOp:
        case vpiLogOrOp:
          known = true;
          return false;
        case vpiCastOp: {
          const typespec *ts =
              op->Typespec() ? op->Typespec()->Actual_typespec() : nullptr;
          // A size cast `N'(x)` (an integer_typespec holding the width)
          // keeps the signedness of x (6.24.1); a type cast takes its type's.
          if (const integer_typespec *its =
                  any_cast<const integer_typespec *>(ts)) {
            if (!its->VpiValue().empty() || its->Expr())
              return opSigned(0, known);
          }
          return typespecSigned(ts, known);
        }
        default:
          return false;
      }
    }
    default:
      return false;
  }
}

expr *ExprEval::reduceCompOp(operation *op, bool &invalidValue, const any *inst,
                             const any *pexpr, bool muteError) {
  expr *result = op;
  Serializer &s = *op->GetSerializer();
  VectorOfany &operands = *op->Operands();
  int32_t optype = op->VpiOpType();
  std::string s0;
  std::string s1;
  expr *reduc0 = reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
  expr *reduc1 = reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
  if (invalidValue == true) {
    return result;
  }
  if (reduc0 == nullptr || reduc1 == nullptr) {
    return result;
  }
  // VHDL TIME operands: compared in femtoseconds.
  if (bool isTime = false;
      expr *t = foldTimeOp(*this, op, reduc0, reduc1, isTime)) {
    return t;
  }
  // A packed STRUCT assignment pattern (a struct parameter / localparam, or
  // an element of an array of them) compares as its packed bit vector
  // (`if (CurAddr == SeedInfoPageSel[0])` in a generate, OpenTitan
  // flash_ctrl_info_cfg).  Left as an operation it has no value, and the
  // comparison was invalid -- which a generate-if took as false.
  std::string pbits0;
  std::string pbits1;
  auto asPatternConstant = [&](expr *&r, std::string &bits) {
    if (r->UhdmType() != UHDM_OBJECT_TYPE::uhdmoperation) return;
    if (!structPatternBits((const operation *)r, bits, inst, pexpr, muteError))
      return;
    constant *c = s.MakeConstant();
    c->VpiValue("BIN:" + bits);
    c->VpiDecompile(std::to_string(bits.size()) + "'b" + bits);
    c->VpiSize(static_cast<int32_t>(bits.size()));
    c->VpiConstType(vpiBinaryConst);
    r = c;
  };
  asPatternConstant(reduc0, pbits0);
  asPatternConstant(reduc1, pbits1);
  if ((!pbits0.empty() || !pbits1.empty()) &&
      (optype == vpiEqOp || optype == vpiNeqOp)) {
    // Compare the bit strings, so a struct wider than 64 bits folds too.
    std::string b0 =
        pbits0.empty() ? toBinary((const constant *)reduc0) : pbits0;
    std::string b1 =
        pbits1.empty() ? toBinary((const constant *)reduc1) : pbits1;
    if (reduc0->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant &&
        reduc1->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant &&
        ((const constant *)reduc0)->VpiSize() > 0 &&
        ((const constant *)reduc1)->VpiSize() > 0 && !b0.empty() &&
        !b1.empty() && b0.find_first_not_of("01") == std::string::npos &&
        b1.find_first_not_of("01") == std::string::npos) {
      const size_t w = std::max(b0.size(), b1.size());
      b0.insert(0, w - b0.size(), '0');
      b1.insert(0, w - b1.size(), '0');
      const bool eq = (b0 == b1);
      const bool val = (optype == vpiEqOp) ? eq : !eq;
      constant *c = s.MakeConstant();
      c->VpiValue(std::string("BIN:") + (val ? "1" : "0"));
      c->VpiDecompile(val ? "1" : "0");
      c->VpiSize(1);
      c->VpiConstType(vpiBinaryConst);
      return c;
    }
  }
  // Two VHDL character literals (an element of a string folded by
  // stringElement, the literal 'a'): equal when they are the same
  // character, whatever their values -- the code of a CHARACTER, the
  // position in a character enumeration -- which compare only within one
  // type.  An ordering folds only when both are of the same type.
  if (char ch0 = 0, ch1 = 0;
      isCharLiteralConst(reduc0, ch0) && isCharLiteralConst(reduc1, ch1)) {
    if (optype == vpiEqOp || optype == vpiNeqOp) {
      const bool val = (optype == vpiEqOp) == (ch0 == ch1);
      constant *c = s.MakeConstant();
      c->VpiValue(std::string("BIN:") + (val ? "1" : "0"));
      c->VpiDecompile(val ? "1" : "0");
      c->VpiSize(1);
      c->VpiConstType(vpiBinaryConst);
      return c;
    }
    if (charLiteralType(reduc0) != charLiteralType(reduc1)) return result;
  }
  int32_t size0 = reduc0->VpiSize();
  int32_t size1 = reduc1->VpiSize();
  if ((reduc0->VpiSize() == -1) && (reduc1->VpiSize() > 1)) {
    resize(reduc0, size1);
  } else if ((reduc1->VpiSize() == -1) && (reduc0->VpiSize() > 1)) {
    resize(reduc1, size0);
  }
  bool arg0isString = getStringVal(s0, reduc0);
  bool arg1isString = getStringVal(s1, reduc1);
  bool invalidValueI = false;
  bool invalidValueD = false;
  bool invalidValueS = true;
  uint64_t val = 0;

  int64_t v0 = get_uvalue(invalidValueI, reduc0);
  bool invalidValueI1 = invalidValueI;  // each operand's own validity
  int64_t v1 = get_uvalue(invalidValueI1, reduc1);
  invalidValueI = invalidValueI || invalidValueI1;
  // An unsigned operand makes the comparison unsigned, at the width of the
  // wider operand (LRM 11.8.1): a negative value of a signed operand is its
  // bit pattern there (`-4'sd1 == 4'b1111`, `'hFFFFFFFF == -1`).  An
  // unsized literal and a number are of 32 bits (5.7.1), though Surelog
  // stores a number at 64.
  const int32_t cw0 = compareOperandWidth(reduc0, size0, operands[0]);
  const int32_t cw1 = compareOperandWidth(reduc1, size1, operands[1]);
  if (const int32_t w = std::max(cw0, cw1);
      (invalidValue == false) && cw0 > 0 && cw1 > 0 && w < 64 &&
      (isUnsignedLiteral(reduc0) || isUnsignedLiteral(reduc1) ||
       unsignedUnsizedLiteral(reduc0) || unsignedUnsizedLiteral(reduc1))) {
    bool iv0 = false;
    bool iv1 = false;
    const int64_t sv0 = get_value(iv0, reduc0);
    const int64_t sv1 = get_value(iv1, reduc1);
    if (!iv0 && !iv1) {
      // A value of an integer type (a `shortint` parameter) is its own bits,
      // zero-extended to `w` (11.8.2): -1 is 16'hFFFF, not 32'hFFFFFFFF.
      // A folded expression (`-4'sd1`, whose operand was extended before
      // the negation) is read at `w`.
      auto ownWidth = [&](const expr *e, int32_t cw) {
        const ref_typespec *rt = e->Typespec();
        const typespec *ts = rt ? rt->Actual_typespec() : nullptr;
        const bool atom = ts && (any_cast<const short_int_typespec *>(ts) ||
                                 any_cast<const byte_typespec *>(ts) ||
                                 any_cast<const int_typespec *>(ts) ||
                                 any_cast<const integer_typespec *>(ts) ||
                                 any_cast<const long_int_typespec *>(ts));
        return atom ? cw : w;
      };
      const int32_t ow0 = ownWidth(reduc0, cw0);
      const int32_t ow1 = ownWidth(reduc1, cw1);
      v0 = static_cast<int64_t>(static_cast<uint64_t>(sv0) &
                                ((uint64_t(1) << ow0) - 1));
      v1 = static_cast<int64_t>(static_cast<uint64_t>(sv1) &
                                ((uint64_t(1) << ow1) - 1));
      invalidValueI = false;
    }
  }
  // Both operands signed, one a signed sized literal: a signed comparison of
  // their values (`12'shFFE < 0`, `12'shFFE == -2`).  get_uvalue does not
  // read a negative INT, which left `-2` to the floating-point path.
  if ((invalidValue == false) &&
      (signedLiteral(reduc0) || signedLiteral(reduc1)) &&
      foldedOperandSigned(reduc0) && foldedOperandSigned(reduc1)) {
    bool iv0 = false;
    bool iv1 = false;
    int64_t sv0 = get_value(iv0, reduc0);
    int64_t sv1 = get_value(iv1, reduc1);
    if (!iv0 && !iv1) {
      signExtendSignedLiterals(reduc0, sv0, reduc1, sv1);
      v0 = sv0;
      v1 = sv1;
      invalidValueI = false;
    }
  }
  if ((invalidValue == false) && (invalidValueI == false)) {
    switch (optype) {
      case vpiEqOp:
        val = (v0 == v1);
        break;
      case vpiNeqOp:
        val = (v0 != v1);
        break;
      case vpiGtOp:
        val = (v0 > v1);
        break;
      case vpiGeOp:
        val = (v0 >= v1);
        break;
      case vpiLtOp:
        val = (v0 < v1);
        break;
      case vpiLeOp:
        val = (v0 <= v1);
        break;
      default:
        break;
    }
  } else {
    invalidValueD = false;
    long double ld0 = get_double(invalidValueD, reduc0);
    bool invalidValueD1 = invalidValueD;  // each operand's own validity
    long double ld1 = get_double(invalidValueD1, reduc1);
    invalidValueD = invalidValueD || invalidValueD1;
    if ((invalidValue == false) && (invalidValueD == false)) {
      switch (optype) {
        case vpiEqOp:
          val = (ld0 == ld1);
          break;
        case vpiNeqOp:
          val = (ld0 != ld1);
          break;
        case vpiGtOp:
          val = (ld0 > ld1);
          break;
        case vpiGeOp:
          val = (ld0 >= ld1);
          break;
        case vpiLtOp:
          val = (ld0 < ld1);
          break;
        case vpiLeOp:
          val = (ld0 <= ld1);
          break;
        default:
          break;
      }
    } else {
      if (arg0isString && arg1isString) {
        invalidValueS = false;
        switch (optype) {
          case vpiEqOp:
            val = (s0 == s1);
            break;
          case vpiNeqOp:
            val = (s0 != s1);
            break;
          default:
            break;
        }
      }
    }
  }

  if (invalidValueI && invalidValueD && invalidValueS) {
    invalidValue = true;
  } else {
    constant *c = s.MakeConstant();
    c->VpiValue("BIN:" + std::to_string(val));
    c->VpiDecompile(std::to_string(val));
    c->VpiSize(1);
    c->VpiConstType(vpiBinaryConst);
    result = c;
  }
  return result;
}

uint64_t ExprEval::getWordSize(const expr *exp, const any *inst,
                               const any *pexpr) {
  uint64_t wordSize = 1;
  bool invalidValue = false;
  bool muteError = true;
  if (exp == nullptr) {
    return wordSize;
  }
  if (const ref_typespec *ctsrt = exp->Typespec()) {
    if (const typespec *cts = ctsrt->Actual_typespec()) {
      if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmpacked_array_typespec) {
        packed_array_typespec *patps = (packed_array_typespec *)cts;
        if (const ref_typespec *etsro = patps->Elem_typespec()) {
          cts = etsro->Actual_typespec();
        }
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
        array_typespec *atps = (array_typespec *)cts;
        if (const ref_typespec *etsro = atps->Elem_typespec()) {
          cts = etsro->Actual_typespec();
        }
      }
      if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmlong_int_typespec) {
        wordSize = 64;
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmshort_int_typespec) {
        wordSize = 16;
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmbyte_typespec) {
        wordSize = 8;
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmint_typespec) {
        int_typespec *icts = (int_typespec *)cts;
        std::string_view value = icts->VpiValue();
        if (exp->VpiSize() > 32)
          wordSize = 32;
        else
          wordSize = 1;
        if (value.find("UINT:") == 0) {
          value.remove_prefix(std::string_view("UINT:").length());
          if (NumUtils::parseUint64(value, &wordSize) == nullptr) {
            wordSize = 32;
          }
        } else if (value.find("INT:") == 0) {
          value.remove_prefix(std::string_view("INT:").length());
          if (NumUtils::parseIntLenient(value, &wordSize) == nullptr) {
            wordSize = 32;
          }
        }
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdminteger_typespec) {
        integer_typespec *icts = (integer_typespec *)cts;
        std::string_view value = icts->VpiValue();
        if (exp->VpiSize() > 32)
          wordSize = 32;
        else
          wordSize = 1;
        if (value.find("UINT:") == 0) {
          value.remove_prefix(std::string_view("UINT:").length());
          if (NumUtils::parseUint64(value, &wordSize) == nullptr) {
            wordSize = 32;
          }
        } else if (value.find("INT:") == 0) {
          value.remove_prefix(std::string_view("INT:").length());
          if (NumUtils::parseIntLenient(value, &wordSize) == nullptr) {
            wordSize = 32;
          }
        }
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
        logic_typespec *icts = (logic_typespec *)cts;
        if (const ref_typespec *rt = icts->Elem_typespec()) {
          wordSize = size(rt->Actual_typespec(), invalidValue, inst, pexpr,
                          false, muteError);
        }
      } else if (cts->UhdmType() == UHDM_OBJECT_TYPE::uhdmbit_typespec) {
        bit_typespec *icts = (bit_typespec *)cts;
        wordSize = 1;
        if (VectorOfrange *ranges = icts->Ranges()) {
          if (icts->Ranges()->size() > 1) {
            range *r = ranges->at(ranges->size() - 1);
            bool invalid = false;
            uint16_t lr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Left_expr(), invalidValue,
                                              inst, pexpr, muteError)));
            uint16_t rr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Right_expr(), invalidValue,
                                              inst, pexpr, muteError)));
            wordSize = (lr > rr) ? (lr - rr + 1) : (rr - lr + 1);
          }
        }
      }
    }
  }
  if (wordSize == 0) {
    wordSize = 1;
  }
  return wordSize;
}

constant *ExprEval::reduceStructPatternBitSelect(const operation *op,
                                                 uint64_t index,
                                                 const any *inst,
                                                 const any *pexpr,
                                                 bool muteError) {
  if (op == nullptr || op->VpiOpType() != vpiAssignmentPatternOp)
    return nullptr;
  const ref_typespec *rt = op->Typespec();
  if (rt == nullptr) return nullptr;
  const struct_typespec *st = rt->Actual_typespec<struct_typespec>();
  if (st == nullptr) return nullptr;
  const VectorOftypespec_member *members = st->Members();
  const VectorOfany *ops = op->Operands();
  if (members == nullptr || ops == nullptr || members->empty() ||
      members->size() != ops->size())
    return nullptr;
  Serializer &s = *op->GetSerializer();
  uint64_t offset = 0;
  // Members are declared MSB first: walk them from the LSB end.
  for (size_t m = members->size(); m-- > 0;) {
    const typespec_member *mem = members->at(m);
    const ref_typespec *mrt = mem->Typespec();
    const typespec *mts = mrt ? mrt->Actual_typespec() : nullptr;
    if (mts == nullptr) return nullptr;
    bool invalid = false;
    uint64_t width = size(mts, invalid, inst, pexpr, true, muteError);
    if (invalid || width == 0) return nullptr;
    if (index >= offset + width) {
      offset += width;
      continue;
    }
    const uint64_t k = index - offset;
    // reorderAssignmentPattern REVERSES the operands (VpiReordered) when the
    // pattern is bound to a descending-range vector parameter, so operand i
    // is then the i-th member from the LSB end.
    const any *operand =
        ops->at(op->VpiReordered() ? members->size() - 1 - m : m);
    if (operand->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern)
      return nullptr;
    if (operand->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
      // A nested struct member written as its own pattern.
      return reduceStructPatternBitSelect((const operation *)operand, k, inst,
                                          pexpr, muteError);
    }
    expr *red = reduceExpr(operand, invalid, inst, pexpr, muteError);
    if (invalid || red == nullptr ||
        red->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
      return nullptr;
    const constant *c = (const constant *)red;
    char bit = '0';
    const int32_t ctype = c->VpiConstType();
    if (ctype == vpiIntConst || ctype == vpiDecConst || ctype == vpiUIntConst) {
      int64_t v = get_value(invalid, c);
      if (invalid) return nullptr;
      bit = (k < 64) ? (((v >> k) & 1) ? '1' : '0') : (v < 0 ? '1' : '0');
    } else {
      std::string bin = toBinary(c);
      if (bin.empty()) return nullptr;
      if (c->VpiSize() == -1) {
        // Unbased unsized fill ('0 / '1 / 'x / 'z) covers the whole member.
        bit = bin[0];
      } else if (k < bin.size()) {
        bit = bin[bin.size() - 1 - k];
      }
    }
    constant *res = s.MakeConstant();
    res->VpiValue(std::string("BIN:") + bit);
    res->VpiDecompile(std::string("1'b") + bit);
    res->VpiSize(1);
    res->VpiConstType(vpiBinaryConst);
    return res;
  }
  return nullptr;
}

bool ExprEval::structPatternBits(const operation *op, std::string &bits,
                                 const any *inst, const any *pexpr,
                                 bool muteError) {
  if (op == nullptr || op->VpiOpType() != vpiAssignmentPatternOp) return false;
  const ref_typespec *rt = op->Typespec();
  if (rt == nullptr) return false;
  const struct_typespec *st = rt->Actual_typespec<struct_typespec>();
  if (st == nullptr || !st->VpiPacked()) return false;
  const VectorOftypespec_member *members = st->Members();
  const VectorOfany *ops = op->Operands();
  if (members == nullptr || ops == nullptr || members->empty() || ops->empty())
    return false;
  // Either every operand is positional or every one is a tagged_pattern.
  const bool named =
      ops->at(0)->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern;
  for (const any *o : *ops)
    if ((o->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) != named)
      return false;
  if (!named && members->size() != ops->size()) return false;
  std::string out;
  // Members are declared MSB first.
  for (size_t m = 0; m < members->size(); m++) {
    const typespec_member *mem = members->at(m);
    const ref_typespec *mrt = mem->Typespec();
    const typespec *mts = mrt ? mrt->Actual_typespec() : nullptr;
    if (mts == nullptr) return false;
    bool invalid = false;
    uint64_t width = size(mts, invalid, inst, pexpr, true, muteError);
    if (invalid || width == 0) return false;
    const any *operand = nullptr;
    bool fromDefault = false;
    if (named) {
      // `'{sel: a, addr: b}` / `'{default: v}`: match the member by name.
      const any *dflt = nullptr;
      for (const any *o : *ops) {
        const tagged_pattern *tp = (const tagged_pattern *)o;
        const ref_typespec *trt = tp->Typespec();
        const typespec *tts = trt ? trt->Actual_typespec() : nullptr;
        if (tts == nullptr) return false;
        if (tts->VpiName() == mem->VpiName()) {
          operand = tp->Pattern();
          break;
        }
        if (tts->VpiName() == "default") dflt = tp->Pattern();
      }
      if (operand == nullptr) {
        operand = dflt;
        fromDefault = true;
      }
    } else {
      operand = ops->at(op->VpiReordered() ? members->size() - 1 - m : m);
    }
    if (operand == nullptr) return false;
    std::string mbits;
    const operation *cop =
        operand->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation
            ? (const operation *)operand
            : nullptr;
    if (cop && cop->VpiOpType() == vpiConcatOp && cop->Operands() &&
        !cop->Operands()->empty() && cop->VpiSize() > 0) {
      // `{Bank, PageW'(CurPage)}`: a substituted parameter can arrive as a
      // 64-bit UINT, so trust the concatenation's own width and let only
      // the LEADING operand be oversized -- it then takes the remaining
      // bits, provided its value fits in them.
      const VectorOfany *cops = cop->Operands();
      std::vector<std::string> parts;
      for (const any *co : *cops) {
        expr *cr = reduceExpr(co, invalid, inst, pexpr, muteError);
        if (invalid || cr == nullptr ||
            cr->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant ||
            ((const constant *)cr)->VpiSize() <= 0)
          return false;
        std::string pb = toBinary((const constant *)cr);
        if (pb.size() != (size_t)((const constant *)cr)->VpiSize())
          return false;
        parts.push_back(pb);
      }
      size_t rest = 0;
      for (size_t i = 1; i < parts.size(); i++) rest += parts[i].size();
      const size_t total = (size_t)cop->VpiSize();
      if (rest >= total) return false;
      std::string &lead = parts[0];
      const size_t lw = total - rest;
      if (lead.size() > lw) {
        if (lead.find('1') < lead.size() - lw) return false;
        lead = lead.substr(lead.size() - lw);
      } else if (lead.size() < lw) {
        return false;
      }
      std::string cb;
      for (const std::string &pb : parts) cb += pb;
      if (cb.size() >= width)
        mbits = cb.substr(cb.size() - width);
      else
        mbits = std::string(width - cb.size(), '0') + cb;
    } else if (cop && cop->VpiOpType() == vpiAssignmentPatternOp) {
      // A nested struct member written as its own pattern.
      if (!structPatternBits((const operation *)operand, mbits, inst, pexpr,
                             muteError))
        return false;
    } else {
      expr *red = reduceExpr(operand, invalid, inst, pexpr, muteError);
      if (invalid || red == nullptr ||
          red->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
        return false;
      const constant *c = (const constant *)red;
      // `default:` applies per LEAF (LRM 10.9.2): into a nested struct only an
      // unsized fill has the same bits as filling the whole member.
      if (fromDefault && c->VpiSize() != -1 &&
          mts->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec)
        return false;
      const int32_t ctype = c->VpiConstType();
      if (ctype == vpiIntConst || ctype == vpiDecConst ||
          ctype == vpiUIntConst) {
        int64_t v = get_value(invalid, c);
        if (invalid) return false;
        for (uint64_t k = width; k-- > 0;)
          mbits +=
              (k < 64) ? (((v >> k) & 1) ? '1' : '0') : (v < 0 ? '1' : '0');
      } else {
        std::string bin = toBinary(c);
        if (bin.empty()) return false;
        if (c->VpiSize() == -1) {
          // Unbased unsized fill ('0 / '1 / 'x / 'z) covers the whole member.
          mbits.assign(width, bin[0]);
        } else if (bin.size() >= width) {
          mbits = bin.substr(bin.size() - width);
        } else {
          mbits = std::string(width - bin.size(), '0') + bin;
        }
      }
    }
    if (mbits.size() != width) return false;
    out += mbits;
  }
  if (out.find_first_not_of("01") != std::string::npos) return false;
  bits = out;
  return true;
}

expr *ExprEval::reduceBitSelect(expr *op, uint32_t index_val,
                                bool &invalidValue, const any *inst,
                                const any *pexpr, bool muteError) {
  Serializer &s = *op->GetSerializer();
  expr *result = nullptr;
  expr *exp = reduceExpr(op, invalidValue, inst, pexpr, muteError);
  if (exp && (exp->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)) {
    constant *cexp = (constant *)exp;
    std::string binary = toBinary(cexp);
    uint64_t wordSize = getWordSize(cexp, inst, pexpr);
    constant *c = s.MakeConstant();
    uint16_t lr = 0;
    uint16_t rr = 0;
    if (const ref_typespec *rt = exp->Typespec()) {
      if (const typespec *tps = rt->Actual_typespec()) {
        if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
          logic_typespec *lts = (logic_typespec *)tps;
          if (VectorOfrange *ranges = lts->Ranges()) {
            range *r = ranges->at(ranges->size() - 1);
            bool invalid = false;
            lr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Left_expr(), invalidValue,
                                              inst, pexpr, muteError)));
            rr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Right_expr(), invalidValue,
                                              inst, pexpr, muteError)));
          }
        } else if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmint_typespec) {
          int_typespec *lts = (int_typespec *)tps;
          if (VectorOfrange *ranges = lts->Ranges()) {
            range *r = ranges->at(ranges->size() - 1);
            bool invalid = false;
            lr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Left_expr(), invalidValue,
                                              inst, pexpr, muteError)));
            rr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Right_expr(), invalidValue,
                                              inst, pexpr, muteError)));
          }
        } else if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmbit_typespec) {
          bit_typespec *lts = (bit_typespec *)tps;
          if (VectorOfrange *ranges = lts->Ranges()) {
            range *r = ranges->at(ranges->size() - 1);
            bool invalid = false;
            lr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Left_expr(), invalidValue,
                                              inst, pexpr, muteError)));
            rr = static_cast<uint16_t>(
                get_value(invalid, reduceExpr(r->Right_expr(), invalidValue,
                                              inst, pexpr, muteError)));
          }
        }
      }
    }
    c->VpiSize(static_cast<int32_t>(wordSize));
    if (index_val < binary.size()) {
      // TODO: If range does not start at 0
      if (lr >= rr) {
        index_val =
            static_cast<uint32_t>(binary.size() - ((index_val + 1) * wordSize));
      }
      std::string v;
      for (uint32_t i = 0; i < wordSize; i++) {
        if ((index_val + i) < binary.size()) {
          char bitv = binary[index_val + i];
          v += std::to_string(bitv - '0');
        }
      }
      if (v.size() > UHDM_MAX_BIT_WIDTH) {
        std::string fullPath;
        if (const gen_scope_array *in =
                any_cast<const gen_scope_array *>(inst)) {
          fullPath = in->VpiFullName();
        } else if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
          fullPath = inst->VpiName();
        } else if (const scope *spe = any_cast<const scope *>(inst)) {
          fullPath = spe->VpiFullName();
        }
        if (muteError == false && m_muteError == false) {
          s.GetErrorHandler()(ErrorType::UHDM_INTERNAL_ERROR_OUT_OF_BOUND,
                              fullPath, op, nullptr);
        }
        v = "0";
      }
      c->VpiValue("BIN:" + v);
      c->VpiDecompile(std::to_string(wordSize) + "'b" + v);
      c->VpiConstType(vpiBinaryConst);
    } else {
      c->VpiValue("BIN:0");
      c->VpiDecompile("1'b0");
      c->VpiConstType(vpiBinaryConst);
    }
    c->VpiFile(op->VpiFile());
    c->VpiLineNo(op->VpiLineNo());
    c->VpiColumnNo(op->VpiColumnNo());
    c->VpiEndLineNo(op->VpiEndLineNo());
    c->VpiEndColumnNo(op->VpiColumnNo() + 1);
    result = c;
  }
  return result;
}

int64_t ExprEval::get_value(bool &invalidValue, const expr *expr, bool strict) {
  int64_t result = 0;
  int32_t type = 0;
  std::string_view sv;
  if (const constant *c = any_cast<const constant *>(expr)) {
    type = c->VpiConstType();
    sv = c->VpiValue();
  } else if (const variables *v = any_cast<const variables *>(expr)) {
    if (v->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
      type = vpiUIntConst;
      sv = v->VpiValue();
    }
  } else if (const parameter *p = any_cast<const parameter *>(expr)) {
    // default type
    sv = p->VpiValue();
  } else {
    invalidValue = true;
  }
  if (!invalidValue) {
    switch (type) {
      case vpiBinaryConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'b');
          sv.remove_prefix(std::string_view("BIN:").length());
          bool invalid = NumUtils::parseBinary(sv, &result) == nullptr;
          if (strict) invalidValue = invalid;
        }
        break;
      }
      case vpiDecConst: {
        sv.remove_prefix(std::string_view("DEC:").length());
        invalidValue = NumUtils::parseInt64(sv, &result) == nullptr;
        break;
      }
      case vpiHexConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'h');
          sv.remove_prefix(std::string_view("HEX:").length());
          invalidValue = NumUtils::parseHex(sv, &result) == nullptr;
        }
        break;
      }
      case vpiOctConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'o');
          sv.remove_prefix(std::string_view("OCT:").length());
          invalidValue = NumUtils::parseOctal(sv, &result) == nullptr;
        }
        break;
      }
      case vpiIntConst: {
        sv.remove_prefix(std::string_view("INT:").length());
        invalidValue = NumUtils::parseInt64(sv, &result) == nullptr;
        break;
      }
      case vpiUIntConst: {
        sv.remove_prefix(std::string_view("UINT:").length());
        invalidValue = NumUtils::parseIntLenient(sv, &result) == nullptr;
        break;
      }
      case vpiScalar: {
        sv.remove_prefix(std::string_view("SCAL:").length());
        invalidValue = NumUtils::parseBinary(sv, &result) == nullptr;
        break;
      }
      case vpiStringConst: {
        sv.remove_prefix(std::string_view("STRING:").length());
        result = 0;
        if (sv.size() > 32) {
          invalidValue = true;
          break;
        }
        for (uint32_t i = 0; i < sv.size(); i++) {
          result += (sv[i] << ((sv.size() - (i + 1)) * 8));
        }
        break;
      }
      case vpiRealConst: {
        // Don't do the double precision math, leave it to client tools
        invalidValue = true;
        break;
      }
      default: {
        if (sv.find("UINT:") == 0) {
          sv.remove_prefix(std::string_view("UINT:").length());
          invalidValue = NumUtils::parseIntLenient(sv, &result) == nullptr;
        } else if (sv.find("INT:") == 0) {
          sv.remove_prefix(std::string_view("INT:").length());
          invalidValue = NumUtils::parseInt64(sv, &result) == nullptr;
        } else {
          invalidValue = true;
        }
        break;
      }
    }
  }
  return result;
}

uint64_t ExprEval::get_uvalue(bool &invalidValue, const expr *expr,
                              bool strict) {
  uint64_t result = 0;
  int32_t type = 0;
  std::string_view sv;
  if (const constant *c = any_cast<const constant *>(expr)) {
    type = c->VpiConstType();
    sv = c->VpiValue();
  } else if (const variables *v = any_cast<const variables *>(expr)) {
    if (v->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var) {
      type = vpiUIntConst;
      sv = v->VpiValue();
    }
  } else {
    invalidValue = true;
  }
  if (!invalidValue) {
    switch (type) {
      case vpiBinaryConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'b');
          sv.remove_prefix(std::string_view("BIN:").length());
          bool invalid = NumUtils::parseBinary(sv, &result) == nullptr;
          if (strict) invalidValue = invalid;
        }
        break;
      }
      case vpiDecConst: {
        sv.remove_prefix(std::string_view("DEC:").length());
        invalidValue = NumUtils::parseUint64(sv, &result) == nullptr;
        break;
      }
      case vpiHexConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'h');
          sv.remove_prefix(std::string_view("HEX:").length());
          invalidValue = NumUtils::parseHex(sv, &result) == nullptr;
        }
        break;
      }
      case vpiOctConst: {
        if (expr->VpiSize() > 64) {
          invalidValue = true;
        } else {
          sv = ltrim(sv, '\'');
          sv = ltrim(sv, 's');
          sv = ltrim(sv, 'o');
          sv.remove_prefix(std::string_view("OCT:").length());
          invalidValue = NumUtils::parseOctal(sv, &result) == nullptr;
        }
        break;
      }
      case vpiIntConst: {
        sv.remove_prefix(std::string_view("INT:").length());
        invalidValue = NumUtils::parseUint64(sv, &result) == nullptr;
        break;
      }
      case vpiUIntConst: {
        sv.remove_prefix(std::string_view("UINT:").length());
        invalidValue = NumUtils::parseUint64(sv, &result) == nullptr;
        break;
      }
      case vpiScalar: {
        sv.remove_prefix(std::string_view("SCAL:").length());
        invalidValue = NumUtils::parseBinary(sv, &result) == nullptr;
        break;
      }
      case vpiStringConst: {
        sv.remove_prefix(std::string_view("STRING:").length());
        result = 0;
        if (sv.size() > 64) {
          invalidValue = true;
          break;
        }
        for (uint32_t i = 0; i < sv.size(); i++) {
          result += (sv[i] << ((sv.size() - (i + 1)) * 8));
        }
        break;
      }
      case vpiRealConst: {
        // Don't do the double precision math, leave it to client tools
        invalidValue = true;
        break;
      }
      default: {
        if (sv.find("UINT:") == 0) {
          sv.remove_prefix(std::string_view("UINT:").length());
          invalidValue = NumUtils::parseUint64(sv, &result) == nullptr;
        } else if (sv.find("INT:") == 0) {
          sv.remove_prefix(std::string_view("INT:").length());
          invalidValue = NumUtils::parseIntLenient(sv, &result) == nullptr;
        } else {
          invalidValue = true;
        }
        break;
      }
    }
  }
  return result;
}

task_func *ExprEval::getTaskFunc(std::string_view name, const any *inst) {
  if (getTaskFuncFunctor) {
    if (task_func *result = getTaskFuncFunctor(name, inst)) {
      return result;
    }
  }
  if (inst == nullptr) {
    return nullptr;
  }
  const any *root = inst;
  const any *tmp = inst;
  while (tmp) {
    root = tmp;
    tmp = tmp->VpiParent();
  }
  const design *des = any_cast<const design *>(root);
  if (des) m_design = des;
  std::string_view the_name = name;
  const any *the_instance = inst;
  if (m_design && (name.find("::") != std::string::npos)) {
    std::vector<std::string_view> res = tokenizeMulti(name, "::");
    if (res.size() > 1) {
      const std::string_view packName = res[0];
      const std::string_view varName = res[1];
      the_name = varName;
      package *pack = nullptr;
      if (m_design->TopPackages()) {
        for (auto p : *m_design->TopPackages()) {
          if (p->VpiName() == packName) {
            pack = p;
            break;
          }
        }
      }
      the_instance = pack;
    }
  }
  while (the_instance) {
    VectorOftask_func *task_funcs = nullptr;
    if (the_instance->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
    } else if (the_instance->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
      task_funcs = ((design *)the_instance)->Task_funcs();
    } else if (const instance *inst =
                   any_cast<const instance *>(the_instance)) {
      task_funcs = inst->Task_funcs();
    }

    if (task_funcs) {
      for (task_func *tf : *task_funcs) {
        if (tf->VpiName() == the_name) {
          return tf;
        }
      }
    }

    the_instance = the_instance->VpiParent();
  }

  return nullptr;
}

// Fold an assignment-pattern (or concat) VALUE against its declared
// typespec into a flat binary string, member/element-wise.  Handles nested
// patterns, `'{default: v}` replication, tagged and positional operands,
// packed arrays, structs, and enum leaves.  This is what makes a >64-bit
// struct parameter's pattern value (unreachable by the legacy 64-bit Value
// engine) selectable: fpnew's `Implementation.UnitTypes[opgrp]` ends on a
// `'{default: PARALLEL}` operation that must reduce to a constant for the
// generate-if conditions downstream to evaluate.
static bool foldPatternBits(const any *val, const typespec *ts, ExprEval *ev,
                            Serializer &s, const any *inst, const any *pexpr,
                            bool muteError, std::string &bits, int depth = 0) {
  if (!val || !ts || depth > 16) return false;
  if (val->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern)
    return foldPatternBits(((const tagged_pattern *)val)->Pattern(), ts, ev, s,
                           inst, pexpr, muteError, bits, depth + 1);
  bool inv = false;
  uint64_t w = ev->size(ts, inv, inst, pexpr, true, muteError);
  if (inv || w == 0) {
    if (ts->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
      const enum_typespec *ets = (const enum_typespec *)ts;
      inv = false;
      w = 0;
      if (ets->Base_typespec() && ets->Base_typespec()->Actual_typespec())
        w = ev->size(ets->Base_typespec()->Actual_typespec(), inv, inst, pexpr,
                     true, muteError);
      if (inv || w == 0) w = 32;
    } else {
      return false;
    }
  }
  if (val->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
    const operation *op = (const operation *)val;
    int32_t ot = op->VpiOpType();
    if (ot == vpiAssignmentPatternOp || ot == vpiConcatOp) {
      VectorOfany *ops = op->Operands();
      if (!ops || ops->empty()) return false;
      auto rangeCount = [&](VectorOfrange *rs) -> uint64_t {
        if (!rs || rs->empty()) return 0;
        bool iv = false;
        int64_t l =
            ev->get_value(iv, ev->reduceExpr((any *)rs->at(0)->Left_expr(), iv,
                                             inst, pexpr, muteError));
        int64_t r =
            ev->get_value(iv, ev->reduceExpr((any *)rs->at(0)->Right_expr(), iv,
                                             inst, pexpr, muteError));
        if (iv) return 0;
        return (uint64_t)(l > r ? l - r + 1 : r - l + 1);
      };
      const typespec *elemTs = nullptr;
      uint64_t n = 0;
      UHDM_OBJECT_TYPE tt = ts->UhdmType();
      if (tt == UHDM_OBJECT_TYPE::uhdmpacked_array_typespec) {
        auto *t = (const packed_array_typespec *)ts;
        n = rangeCount(t->Ranges());
        if (t->Elem_typespec()) elemTs = t->Elem_typespec()->Actual_typespec();
      } else if (tt == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
        auto *t = (const array_typespec *)ts;
        n = rangeCount(t->Ranges());
        if (t->Elem_typespec()) elemTs = t->Elem_typespec()->Actual_typespec();
      } else if (tt == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
        auto *t = (const logic_typespec *)ts;
        if (t->Elem_typespec()) {
          n = rangeCount(t->Ranges());
          elemTs = t->Elem_typespec()->Actual_typespec();
          // Typedef-alias duplication: the Elem chain repeats the outer
          // range — descend one more level and correct the total width.
          if (elemTs) {
            if (const logic_typespec *elt2 =
                    any_cast<const logic_typespec *>(elemTs)) {
              if (elt2->Elem_typespec() &&
                  elt2->Elem_typespec()->Actual_typespec() && elt2->Ranges() &&
                  !elt2->Ranges()->empty()) {
                elemTs = elt2->Elem_typespec()->Actual_typespec();
                bool wiv2 = false;
                uint64_t ew3 =
                    ev->size(elemTs, wiv2, inst, pexpr, true, muteError);
                if (!wiv2 && ew3 > 0 && n > 0) w = n * ew3;
              }
            }
          }
        } else if (t->Ranges() && !t->Ranges()->empty()) {
          // Multi-range packed logic (`logic [0:4][31:0]`): elements are
          // the inner dimensions; single-range: 1-bit elements.
          n = rangeCount(t->Ranges());
          logic_typespec *sub = s.MakeLogic_typespec();
          if (t->Ranges()->size() >= 2) {
            VectorOfrange *tr = s.MakeRangeVec();
            for (uint32_t ri = 1; ri < t->Ranges()->size(); ri++)
              tr->push_back(t->Ranges()->at(ri));
            sub->Ranges(tr);
          }
          elemTs = sub;
        }
      } else if (tt == UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
        const struct_typespec *st = (const struct_typespec *)ts;
        if (!st->Members()) return false;
        // index operands: tagged by member name, positional otherwise
        const any *defVal = nullptr;
        std::map<std::string_view, const any *> tagged;
        std::vector<const any *> positional;
        for (auto o : *ops) {
          if (o->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
            const tagged_pattern *tp = (const tagged_pattern *)o;
            const typespec *tts =
                tp->Typespec() ? tp->Typespec()->Actual_typespec() : nullptr;
            if (tts && tts->VpiName() == "default")
              defVal = tp->Pattern();
            else if (tts)
              tagged[tts->VpiName()] = tp->Pattern();
            else
              return false;
          } else {
            positional.push_back(o);
          }
        }
        size_t pi = 0;
        for (typespec_member *m : *st->Members()) {
          const typespec *mts =
              m->Typespec() ? m->Typespec()->Actual_typespec() : nullptr;
          const any *mv = nullptr;
          auto it = tagged.find(m->VpiName());
          if (it != tagged.end())
            mv = it->second;
          else if (tagged.empty() && pi < positional.size())
            mv = positional[pi++];
          else if (defVal)
            mv = defVal;
          if (!mv || !mts) return false;
          std::string mb;
          if (!foldPatternBits(mv, mts, ev, s, inst, pexpr, muteError, mb,
                               depth + 1))
            return false;
          bool miv = false;
          uint64_t mw = ev->size(mts, miv, inst, pexpr, true, muteError);
          if (miv || mw == 0) mw = mb.size();
          if (mb.size() > mw)
            mb = mb.substr(mb.size() - mw);
          else
            while (mb.size() < mw) mb.insert(mb.begin(), '0');
          bits += mb;
        }
        return true;
      }
      if (elemTs && n > 0 && (w % n) == 0) {
        uint64_t ew = w / n;
        auto foldElem = [&](const any *ev0, std::string &out) -> bool {
          std::string eb;
          if (!foldPatternBits(ev0, elemTs, ev, s, inst, pexpr, muteError, eb,
                               depth + 1))
            return false;
          if (eb.size() > ew)
            eb = eb.substr(eb.size() - ew);
          else
            while (eb.size() < ew) eb.insert(eb.begin(), '0');
          out += eb;
          return true;
        };
        // `'{default: v}` — replicate the default into every element
        if (ops->size() == 1 &&
            ops->at(0)->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
          const tagged_pattern *tp = (const tagged_pattern *)ops->at(0);
          const typespec *tts =
              tp->Typespec() ? tp->Typespec()->Actual_typespec() : nullptr;
          if (tts && tts->VpiName() == "default") {
            std::string eb;
            if (!foldElem(tp->Pattern(), eb)) return false;
            for (uint64_t i = 0; i < n; i++) bits += eb;
            return true;
          }
        }
        if (ops->size() == n) {
          for (auto o : *ops)
            if (!foldElem(o, bits)) return false;
          return true;
        }
      }
      // Last chance: derive geometry from the VALUE — nops positional
      // elements of w/nops bits each (guards against a mistrusted or
      // missing element typespec).
      if (!ops->empty() && (w % ops->size()) == 0) {
        uint64_t ew2 = w / ops->size();
        logic_typespec *sub2 = s.MakeLogic_typespec();
        VectorOfrange *sr2 = s.MakeRangeVec();
        range *rg2 = s.MakeRange();
        constant *cl2 = s.MakeConstant();
        cl2->VpiValue("INT:" + std::to_string((int64_t)ew2 - 1));
        cl2->VpiSize(64);
        cl2->VpiConstType(vpiIntConst);
        constant *cr2 = s.MakeConstant();
        cr2->VpiValue("INT:0");
        cr2->VpiSize(64);
        cr2->VpiConstType(vpiIntConst);
        rg2->Left_expr(cl2);
        rg2->Right_expr(cr2);
        sr2->push_back(rg2);
        sub2->Ranges(sr2);
        bool allTagged = false;
        for (auto o : *ops)
          if (o->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern)
            allTagged = true;
        if (!allTagged) {
          std::string acc;
          bool ok2 = true;
          for (auto o : *ops) {
            std::string eb;
            if (!foldPatternBits(o, sub2, ev, s, inst, pexpr, muteError, eb,
                                 depth + 1)) {
              ok2 = false;
              break;
            }
            if (eb.size() > ew2)
              eb = eb.substr(eb.size() - ew2);
            else
              while (eb.size() < ew2) eb.insert(eb.begin(), '0');
            acc += eb;
          }
          if (ok2) {
            bits += acc;
            return true;
          }
        }
      }
      return false;
    }
  }
  // Leaf: reduce to a constant and use its bits.
  bool liv = false;
  expr *re = ev->reduceExpr((any *)val, liv, inst, pexpr, muteError);
  // A reference whose VALUE is itself a pattern -- a struct-typed formal
  // bound to a pattern-valued package parameter (`obi_default_cfg(...,
  // ObiMinimalOptionalConfig)` with `OptionalCfg: OptionalCfg` in the
  // body): fold that pattern against this member's type instead of
  // refusing the non-constant.
  if (!liv && re && re != val &&
      re->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
    int32_t rot = ((const operation *)re)->VpiOpType();
    if (rot == vpiAssignmentPatternOp || rot == vpiConcatOp)
      return foldPatternBits(re, ts, ev, s, inst, pexpr, muteError, bits,
                             depth + 1);
  }
  if (liv || !re || re->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
    return false;
  constant *rc = (constant *)re;
  std::string b;
  if (rc->VpiSize() == -1) {
    // fill literal '0 / '1
    bool fiv = false;
    uint64_t fv = ev->get_uvalue(fiv, rc);
    if (fiv) return false;
    b = std::string(w, fv ? '1' : '0');
  } else {
    b = ev->toBinary(rc);
  }
  if (b.size() > w)
    b = b.substr(b.size() - w);
  else
    while (b.size() < w) b.insert(b.begin(), '0');
  for (char bc : b)
    if (bc != '0' && bc != '1') return false;
  bits += b;
  return true;
}

// Wrap foldPatternBits into a BIN constant carrying the typespec.
static constant *foldPatternToConstant(const any *val, const typespec *ts,
                                       ExprEval *ev, Serializer &s,
                                       const any *inst, const any *pexpr,
                                       bool muteError) {
  std::string bits;
  if (!foldPatternBits(val, ts, ev, s, inst, pexpr, muteError, bits) ||
      bits.empty())
    return nullptr;
  constant *c = s.MakeConstant();
  c->VpiValue("BIN:" + bits);
  c->VpiDecompile(bits);
  c->VpiSize(static_cast<int32_t>(bits.size()));
  c->VpiConstType(vpiBinaryConst);
  ref_typespec *rt = s.MakeRef_typespec();
  rt->Actual_typespec((typespec *)ts);
  rt->VpiParent(c);
  c->Typespec(rt);
  return c;
}

// A typedef's elaborated copy (`typedef ut_e [0:2] row_t` used in
// `row_t [0:1]`) can carry the typedef's ranges AND, as its element, the
// typedef's unnamed body with the same ranges: those ranges would count
// twice (an 18-bit row of 6 bits, a select of 6-bit rows of it).  The body
// is the type.
static const typespec *unaliasPacked(const typespec *ts, ExprEval *ev,
                                     const any *inst, const any *pexpr,
                                     bool muteError) {
  const logic_typespec *alt = any_cast<const logic_typespec *>(ts);
  const logic_typespec *inner =
      alt && alt->Elem_typespec() ? any_cast<const logic_typespec *>(
                                        alt->Elem_typespec()->Actual_typespec())
                                  : nullptr;
  // Only a named copy over the typedef's unnamed body: `row_t [0:2]` of a
  // `typedef ut_e [0:2] row_t` (unnamed, element row_t) is a real 2-D type.
  if (!inner || alt->VpiName().empty() || !inner->VpiName().empty() ||
      !alt->Ranges() || !inner->Ranges() ||
      alt->Ranges()->size() != inner->Ranges()->size())
    return ts;
  bool iv = false;
  auto val = [&](const expr *e) {
    return ev->get_value(iv, ev->reduceExpr(e, iv, inst, pexpr, muteError));
  };
  for (size_t i = 0; i < alt->Ranges()->size(); i++) {
    const range *ra = alt->Ranges()->at(i), *rb = inner->Ranges()->at(i);
    if (val(ra->Left_expr()) != val(rb->Left_expr()) ||
        val(ra->Right_expr()) != val(rb->Right_expr()) || iv)
      return ts;
  }
  return inner;
}

// Element select `[N]` on a PACKED-ARRAY-typed constant: slice the whole
// element, not bit N.  The constant's VpiSize can be misrecorded (a pattern
// reduce can size operands by a wrong context), so the geometry trusts the
// raw BIN value string; ascending ranges put element `low` at the MSBs.
// Returns nullptr when the shape does not apply (caller falls back to a
// plain bit select).
static constant *reducePackedElemSelect(
    constant *c, int64_t selectIndex, ExprEval *ev, Serializer &s,
    bool &invalidValue, const any *inst, const any *pexpr, bool muteError,
    const typespec *cts_fallback = nullptr) {
  const typespec *cts =
      c->Typespec() ? c->Typespec()->Actual_typespec() : nullptr;
  if (!cts) cts = cts_fallback;
  const typespec *ets = nullptr;
  VectorOfrange *rgs = nullptr;
  // The constant's OWN typespec may be the literal's (`64'h...` carries a
  // plain 64-bit logic type), which has no element structure; the DECLARED
  // typespec passed as cts_fallback is the one with the dimensions.  Try the
  // constant's first, then the declared one.
  for (int attempt = 0; attempt < 2 && !ets; attempt++) {
    if (attempt == 1) {
      if (!cts_fallback || cts_fallback == cts) break;
      cts = cts_fallback;
      rgs = nullptr;
    }
    if (cts) {
      cts = unaliasPacked(cts, ev, inst, pexpr, muteError);
      if (const packed_array_typespec *pt =
              any_cast<const packed_array_typespec *>(cts)) {
        if (pt->Elem_typespec()) ets = pt->Elem_typespec()->Actual_typespec();
        rgs = pt->Ranges();
      } else if (const logic_typespec *lt =
                     any_cast<const logic_typespec *>(cts)) {
        if (lt->Elem_typespec()) {
          ets = lt->Elem_typespec()->Actual_typespec();
          rgs = lt->Ranges();
        } else if (lt->Ranges() && lt->Ranges()->size() >= 2) {
          // MULTI-RANGE packed array (`logic [0:4][31:0]` — fpnew_pkg's
          // fmt_unsigned_t): no Elem_typespec exists; the element type is the
          // same logic type minus the outermost range.  Without this branch the
          // select fell through to reduceBitSelect and `FmtPipeRegs[fmt]`
          // returned BIT fmt of the 160-bit value — fpnew slices got
          // NumPipeRegs 1,0,0,0,0 from a '{default:1} array, lost their
          // pipeline registers at elaboration, and CVA6's fpu_wrap/ex_stage
          // early_valid never asserted.
          rgs = lt->Ranges();
          ElaboratorContext elemCtx(&s, false, muteError);
          logic_typespec *elt = (logic_typespec *)clone_tree(lt, &elemCtx);
          if (elt->Ranges() && !elt->Ranges()->empty())
            elt->Ranges()->erase(elt->Ranges()->begin());
          ets = elt;
        }
      } else if (const bit_typespec *bt = any_cast<const bit_typespec *>(cts)) {
        // The same shapes of a 2-state vector: `bit signed [1:-1][0:3] P`
        // selected as `P[1]` is a row, not bit 1 of the value (Surelog#4725).
        if (bt->Bit_typespec()) {
          ets = bt->Bit_typespec()->Actual_typespec();
          rgs = bt->Ranges();
        } else if (bt->Ranges() && bt->Ranges()->size() >= 2) {
          rgs = bt->Ranges();
          // Made once per array type: a select in a loop or a function made
          // one copy per evaluation (131k, +165 MB, for rggen).  The copy is
          // checked to still be the one of `bt` (same serializer, same
          // place), not of a type made since at the same address.
          static thread_local std::map<const bit_typespec *, bit_typespec *>
              elemOf;
          bit_typespec *&elt = elemOf[bt];
          if (elt &&
              (elt->GetSerializer() != &s || elt->VpiFile() != bt->VpiFile() ||
               elt->VpiLineNo() != bt->VpiLineNo() ||
               elt->VpiColumnNo() != bt->VpiColumnNo() ||
               elt->Ranges() == nullptr ||
               elt->Ranges()->size() + 1 != bt->Ranges()->size()))
            elt = nullptr;
          if (elt == nullptr) {
            ElaboratorContext elemCtx(&s, false, muteError);
            elt = (bit_typespec *)clone_tree(bt, &elemCtx);
            if (elt->Ranges() && !elt->Ranges()->empty())
              elt->Ranges()->erase(elt->Ranges()->begin());
            // An element of a signed packed array is unsigned (IEEE 1800-2023
            // 7.4.1).
            elt->VpiSigned(false);
          }
          ets = elt;
        }
      }
    }
  }
  if (!ets || !rgs || rgs->empty()) return nullptr;
  // The table's folded value is spelled however Surelog folded it -- a
  // concat of hex literals becomes HEX:, a decimal UINT: -- so take the bit
  // string through toBinary (sized to vpiSize) rather than accepting BIN:
  // alone; a `localparam logic [15:0][3:0] T = 64'h...` element-select was
  // falling through to a BIT select for want of this.
  std::string_view v = c->VpiValue();
  std::string bits;
  if (v.rfind("BIN:", 0) == 0) {
    bits = std::string(v.substr(4));
  } else if (v.rfind("HEX:", 0) == 0 || v.rfind("UINT:", 0) == 0 ||
             v.rfind("INT:", 0) == 0 || v.rfind("OCT:", 0) == 0 ||
             v.rfind("DEC:", 0) == 0) {
    bits = ev->toBinary(c);
    if (bits.empty()) return nullptr;
  } else {
    return nullptr;
  }
  bool iv2 = false;
  int64_t l = ev->get_value(iv2, ev->reduceExpr(rgs->at(0)->Left_expr(), iv2,
                                                inst, pexpr, muteError));
  int64_t r = ev->get_value(iv2, ev->reduceExpr(rgs->at(0)->Right_expr(), iv2,
                                                inst, pexpr, muteError));
  if (iv2) return nullptr;
  int64_t lo = std::min(l, r);
  uint64_t n = (uint64_t)(std::abs(l - r) + 1);
  // The value sized to the declared type, when the element's width is known:
  // a value wider than the type is truncated to its low bits, a narrower
  // one zero-extended.  Without it, a 64-bit integer value of a
  // `logic [1:0][3:0]` was cut into two 32-bit elements.
  uint64_t knownEw = 0;
  {
    bool iv3 = false;
    const uint64_t declEw =
        ev->size(unaliasPacked(ets, ev, inst, pexpr, muteError), iv3, inst,
                 pexpr, true, true);
    if (!iv3 && declEw > 0) {
      knownEw = declEw;
      const uint64_t total = declEw * n;
      if (bits.size() > total) {
        bits = bits.substr(bits.size() - total);
      } else if (bits.size() < total) {
        // A signed value is sign-extended: not known here, left alone.
        if (c->VpiConstType() == vpiIntConst || v.rfind("INT:", 0) == 0)
          return nullptr;
        bits.insert(0, total - bits.size(), '0');
      }
    }
  }
  if (n < 1 || bits.size() % n != 0) return nullptr;
  uint64_t ew = bits.size() / n;
  // A one-bit element is an element too when the declared element type says
  // so: `ResetValues[k]` of `logic [1:0][Width-1:0] ResetValues` with Width
  // 1 (OpenTitan / Caliptra prim_count).  The caller leaves a select of a
  // multi-dimensional packed type unfolded when no element is made here, and
  // the unfolded `ResetValues[1]`, substituted into the child's parameter,
  // read as an expression loop (uhdm2rtlil#2590).  A value whose element
  // width is not known keeps the plain bit select.
  if (ew < 2 && !(ew == 1 && knownEw == 1)) return nullptr;
  if (selectIndex < lo || (uint64_t)(selectIndex - lo) >= n) return nullptr;
  uint64_t pos = (l < r) ? (uint64_t)(selectIndex - lo)
                         : (n - 1 - (uint64_t)(selectIndex - lo));
  std::string ebits = bits.substr(pos * ew, ew);
  for (char bch : ebits)
    if (bch != '0' && bch != '1') return nullptr;
  constant *ec = s.MakeConstant();
  ec->VpiValue("BIN:" + ebits);
  ec->VpiDecompile(ebits);
  ec->VpiSize(static_cast<int32_t>(ebits.size()));
  ec->VpiConstType(vpiBinaryConst);
  ref_typespec *ert = s.MakeRef_typespec();
  ert->Actual_typespec(const_cast<typespec *>(ets));
  ert->VpiParent(ec);
  ec->Typespec(ert);
  return ec;
}

any *ExprEval::decodeHierPath(hier_path *path, bool &invalidValue,
                              const any *inst, const any *pexpr,
                              ReturnType returnType, bool muteError) {
  Serializer &s = *path->GetSerializer();
  std::string baseObject;
  if (!path->Path_elems()->empty()) {
    any *firstElem = path->Path_elems()->at(0);
    baseObject = firstElem->VpiName();
  }
  any *object = getObject(baseObject, inst, pexpr, muteError);
  // A function LOCAL's var declaration shadows its staged frame value the
  // same way it does for bit selects (see the uhdmbit_select read branch):
  // `res.exp_bits` inside fpnew_pkg::super_format resolved the SHARED
  // struct_var node and read the typespec-member Actual_value annotation
  // left by a PREVIOUS instance's evaluation — {11,52} from an all-formats
  // config leaked into every later config's SUPER_FORMAT.  For VALUE reads,
  // prefer the frame's stored whole-value constant (kept in sync member-by-
  // member via spliceMemberIntoWhole); the member slice then reads through
  // its attached struct typespec.
  if (returnType == ReturnType::VALUE && object &&
      any_cast<variables *>(object) != nullptr) {
    if (any *valobj = getValue(baseObject, inst, pexpr, muteError)) {
      if (valobj->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) object = valobj;
    }
  }
  if (object) {
    if (param_assign *passign = any_cast<param_assign *>(object)) {
      const any *passign_lhs = passign->Lhs();
      object = passign->Rhs();
      // Propagate the parameter's typespec to a bare pattern operation: the
      // member walk needs the struct type to attach member typespecs, and
      // without them a trailing `[N]` bit-selects instead of
      // element-selecting (fpnew's Implementation.UnitTypes[opgrp] when the
      // struct is >64 bits and resolves via the complex-value pattern).
      if (object && passign_lhs) {
        if (operation *op0 = any_cast<operation *>(object)) {
          if (op0->Typespec() == nullptr) {
            const parameter *lp = any_cast<const parameter *>(passign_lhs);
            if (lp && lp->Typespec() && lp->Typespec()->Actual_typespec()) {
              ref_typespec *rt0 = s.MakeRef_typespec();
              rt0->Actual_typespec(
                  (typespec *)lp->Typespec()->Actual_typespec());
              rt0->VpiParent(op0);
              op0->Typespec(rt0);
            }
          }
        }
      }
    }
  }
  if (object == nullptr) {
    object = getValue(baseObject, inst, pexpr, muteError);
  }
  if (object) {
    // Substitution
    if (param_assign *pass = any_cast<param_assign *>(object)) {
      const any *rhs = pass->Rhs();
      object = reduceExpr(rhs, invalidValue, inst, pexpr, muteError);
    } else if (bit_select *bts = any_cast<bit_select *>(object)) {
      object = reduceExpr(bts, invalidValue, inst, pexpr, muteError);
    } else if (ref_obj *ref = any_cast<ref_obj *>(object)) {
      object = reduceExpr(ref, invalidValue, inst, pexpr, muteError);
    } else if (constant *cons = any_cast<constant *>(object)) {
      ElaboratorContext elaboratorContext(&s);
      object = clone_tree(cons, &elaboratorContext);
      cons = any_cast<constant *>(object);
      if (cons->Typespec() == nullptr && path->Typespec() != nullptr) {
        ref_typespec *rt =
            (ref_typespec *)clone_tree(path->Typespec(), &elaboratorContext);
        if (rt != nullptr) {
          rt->VpiParent(cons);
          cons->Typespec(rt);
        }
      }
    } else if (operation *oper = any_cast<operation *>(object)) {
      if (returnType == ReturnType::TYPESPEC) {
        if (ref_typespec *rt = oper->Typespec()) {
          object = rt->Actual_typespec();
        }
      }
    }

    std::vector<std::string> the_path;
    for (auto elem : *path->Path_elems()) {
      std::string_view elemName = elem->VpiName();
      elemName = rtrim(elemName, '[');
      the_path.emplace_back(elemName);
      if (elem->UhdmType() == UHDM_OBJECT_TYPE::uhdmbit_select) {
        bit_select *select = (bit_select *)elem;
        uint64_t baseIndex = get_value(
            invalidValue, reduceExpr((any *)select->VpiIndex(), invalidValue,
                                     inst, pexpr, muteError));
        the_path.push_back("[" + std::to_string(baseIndex) + "]");
      }
    }
    // A trailing PART-SELECT on a struct member (`P.SIZE[3:0]`) carries the
    // member NAME, so the walk above selects the member -- but `the_path` only
    // speaks names and single indices, so the RANGE was dropped and the whole
    // member came back.  `P.SIZE[3:0]` of `P.SIZE == 32'd16` then evaluated to
    // 16 instead of 0, and a generate condition written over it
    // (`if (|P.RAS_SIZE[Depth-1:0])`, openhwgroup/cvw RASPredictor) elaborated
    // the wrong arm.  Apply the range to the member's value here, the same way
    // the member select itself slices the struct constant below.
    const part_select *trailing_ps = nullptr;
    if (returnType == ReturnType::VALUE && path->Path_elems()->size() > 1) {
      any *lastElem = path->Path_elems()->back();
      if (lastElem->UhdmType() == UHDM_OBJECT_TYPE::uhdmpart_select)
        trailing_ps = (part_select *)lastElem;
    }

    expr *result = (expr *)hierarchicalSelector(
        the_path, 0, object, invalidValue, inst, pexpr, returnType, muteError);
    if (result == nullptr) {
      invalidValue = true;
      result = (expr *)hierarchicalSelector(the_path, 0, object, invalidValue,
                                            inst, pexpr, returnType, muteError);
    } else if (result->UhdmType() == uhdmhier_path) {
      invalidValue = true;
    }
    if (trailing_ps && result && !invalidValue &&
        result->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
      constant *cres = (constant *)result;
      // A hand-built UHDM (the unit tests construct objects programmatically)
      // can have a part_select with no ranges at all, so both bounds are
      // checked before they are touched.
      bool iv = (trailing_ps->Left_range() == nullptr ||
                 trailing_ps->Right_range() == nullptr);
      int64_t msb = 0, lsb = 0;
      if (!iv) {
        msb = get_value(iv, reduceExpr((any *)trailing_ps->Left_range(), iv,
                                       inst, pexpr, muteError));
        if (!iv)
          lsb = get_value(iv, reduceExpr((any *)trailing_ps->Right_range(), iv,
                                         inst, pexpr, muteError));
      }
      if (!iv) {
        if (msb < lsb) std::swap(msb, lsb);
        std::string bin = toBinary(cres);  // MSB first
        const int64_t w = (int64_t)bin.size();
        // Every index is validated before it reaches substr(): an unevaluated
        // or negative bound must leave the member value alone, never throw.
        if (lsb >= 0 && msb >= lsb && msb < w) {
          std::string sel =
              bin.substr((size_t)(w - 1 - msb), (size_t)(msb - lsb + 1));
          constant *c = s.MakeConstant();
          c->VpiValue("BIN:" + sel);
          c->VpiDecompile(sel);
          c->VpiSize(static_cast<int32_t>(sel.size()));
          c->VpiConstType(vpiBinaryConst);
          c->VpiParent(path->VpiParent());
          c->VpiFile(path->VpiFile());
          c->VpiLineNo(path->VpiLineNo());
          c->VpiColumnNo(path->VpiColumnNo());
          c->VpiEndLineNo(path->VpiEndLineNo());
          c->VpiEndColumnNo(path->VpiEndColumnNo());
          result = c;
        }
      }
    }
    return result;
  }
  invalidValue = true;
  return nullptr;
}

any *ExprEval::hierarchicalSelector(std::vector<std::string> &select_path,
                                    uint32_t level, any *object,
                                    bool &invalidValue, const any *inst,
                                    const any *pexpr, ReturnType returnType,
                                    bool muteError) {
  if (object == nullptr) return nullptr;
  Serializer &s = (object) ? *object->GetSerializer() : *inst->GetSerializer();
  if (level >= select_path.size()) {
    if (returnType == ReturnType::TYPESPEC) {
      if (typespec *tp = any_cast<typespec>(object)) {
        return tp;
      } else if (expr *ep = any_cast<expr>(object)) {
        if (ref_typespec *rt = ep->Typespec()) {
          return rt->Actual_typespec();
        }
      } else if (io_decl *id = any_cast<io_decl>(object)) {
        if (ref_typespec *rt = id->Typespec()) {
          return rt->Actual_typespec();
        }
      }
      return nullptr;
    }
    // A fully-selected element that is still an assignment-pattern operation
    // (e.g. `'{default: PARALLEL}` picked by `Implementation.UnitTypes[k]`)
    // must reduce to a constant for VALUE consumers; fold it against its
    // typespec when known.
    if (returnType == ReturnType::VALUE) {
      if (operation *fop = any_cast<operation *>(object)) {
        if (fop->VpiOpType() == vpiAssignmentPatternOp && fop->Typespec() &&
            fop->Typespec()->Actual_typespec()) {
          if (constant *fc =
                  foldPatternToConstant(fop, fop->Typespec()->Actual_typespec(),
                                        this, s, inst, pexpr, muteError))
            return fc;
        }
      }
    }
    return (expr *)object;
  }
  std::string elemName = select_path[level];
  bool lastElem = (level == select_path.size() - 1);
  if (constant *cobj = any_cast<constant *>(object)) {
    // Member-name selection into a PACKED struct constant (a config value
    // assembled from a struct-returning function reduces to a constant that
    // carries the struct typespec): slice the member's bits — first declared
    // member occupies the MSBs.  Without this, a walk that lands on such a
    // constant returned null and the width evaluation of
    // `[HPDcacheCfg.u.memAddrWidth-1:0]` collapsed to 1.
    const struct_typespec *stps = nullptr;
    if (const ref_typespec *rt = cobj->Typespec())
      stps = rt->Actual_typespec<struct_typespec>();
    if (stps && stps->Members() && !elemName.empty() && elemName[0] != '[') {
      uint64_t total = 0, off = 0, mw = 0;
      const typespec *mts_found = nullptr;
      bool found = false, bad = false;
      for (typespec_member *member : *stps->Members()) {
        const typespec *mts = member->Typespec()
                                  ? member->Typespec()->Actual_typespec()
                                  : nullptr;
        bool iv = false;
        uint64_t w = size(mts, iv, inst, pexpr, true, true);
        if (iv || w == 0) {
          bad = true;
          break;
        }
        if (!found && member->VpiName() == elemName) {
          found = true;
          mw = w;
          mts_found = mts;
        } else if (!found) {
          off += w;
        }
        total += w;
      }
      if (found && !bad) {
        std::string bin = toBinary(cobj);
        if (bin.size() < total)
          bin.insert(bin.begin(), total - bin.size(), '0');
        else if (bin.size() > total)
          bin = bin.substr(bin.size() - total);
        std::string mbits = bin.substr(off, mw);
        // Only a FULLY-DEFINED slice is a usable value.  A parameter stamped
        // with a partially-evaluated struct (x-laden merge from a failed
        // member write) must NOT satisfy the member select — returning the
        // garbage made `CFG.u.sidWidth` fold to a 96-bit x-mix and every
        // dependent port width collapsed (param_nested_struct_field_width).
        for (char bch : mbits)
          if (bch != '0' && bch != '1') {
            found = false;
            break;
          }
        if (mbits.empty()) found = false;
      }
      if (found && !bad) {
        std::string bin = toBinary(cobj);
        if (bin.size() < total)
          bin.insert(bin.begin(), total - bin.size(), '0');
        else if (bin.size() > total)
          bin = bin.substr(bin.size() - total);
        std::string mbits = bin.substr(off, mw);
        constant *c = s.MakeConstant();
        c->VpiValue("BIN:" + mbits);
        c->VpiDecompile(mbits);
        c->VpiSize(static_cast<int32_t>(mbits.size()));
        c->VpiConstType(vpiBinaryConst);
        if (mts_found) {
          ref_typespec *rtc = s.MakeRef_typespec();
          rtc->Actual_typespec(const_cast<typespec *>(mts_found));
          rtc->VpiParent(c);
          c->Typespec(rtc);
        }
        if (lastElem) return c;
        return hierarchicalSelector(select_path, level + 1, c, invalidValue,
                                    inst, pexpr, returnType, muteError);
      }
    }
  }
  if (variables *var = any_cast<variables *>(object)) {
    UHDM_OBJECT_TYPE ttps = var->UhdmType();
    if (ttps == UHDM_OBJECT_TYPE::uhdmstruct_var) {
      if (const ref_typespec *svrt = var->Typespec()) {
        if (const struct_typespec *stpt =
                svrt->Actual_typespec<struct_typespec>()) {
          for (typespec_member *member : *stpt->Members()) {
            if (member->VpiName() == elemName) {
              if (returnType == ReturnType::TYPESPEC) {
                if (ref_typespec *mrt = member->Typespec()) {
                  any *res = mrt->Actual_typespec();
                  if (lastElem) {
                    return res;
                  } else {
                    return hierarchicalSelector(select_path, level + 1, res,
                                                invalidValue, inst, pexpr,
                                                returnType, muteError);
                  }
                }
              } else if (returnType == ReturnType::MEMBER) {
                return member;
              } else {
                any *res = member->Actual_value() ? member->Actual_value()
                                                  : member->Default_value();
                // A member that is itself a struct must keep walking the
                // remaining path elements (`CFG.u.sidWidth`): returning the
                // intermediate member's value here drops the trailing
                // selectors, and the caller then substitutes a whole-struct
                // value where a scalar field was expected.  The
                // struct_typespec branch below already does this.
                if (lastElem || res == nullptr) return res;
                return hierarchicalSelector(select_path, level + 1, res,
                                            invalidValue, inst, pexpr,
                                            returnType, muteError);
              }
            }
          }
        }
      }
    } else if (ttps == UHDM_OBJECT_TYPE::uhdmclass_var) {
      if (ref_typespec *rt = var->Typespec()) {
        if (class_typespec *ctps = rt->Actual_typespec<class_typespec>()) {
          const class_defn *defn = ctps->Class_defn();
          while (defn) {
            if (defn->Variables()) {
              for (variables *member : *defn->Variables()) {
                if (member->VpiName() == elemName) {
                  if (returnType == ReturnType::TYPESPEC) {
                    if (ref_typespec *mrt = member->Typespec()) {
                      return mrt->Actual_typespec();
                    }
                  } else {
                    return member;
                  }
                }
              }
            }
            const class_defn *base_defn = nullptr;
            if (const extends *ext = defn->Extends()) {
              if (const ref_typespec *rt = ext->Class_typespec()) {
                if (const class_typespec *tp =
                        rt->Actual_typespec<class_typespec>()) {
                  base_defn = tp->Class_defn();
                }
              }
            }
            defn = base_defn;
          }
        }
      }
    } else if (ttps == UHDM_OBJECT_TYPE::uhdmarray_var) {
      if (returnType == ReturnType::TYPESPEC) {
        if (ref_typespec *rt = var->Typespec()) {
          any *res = rt->Actual_typespec();
          if (lastElem) {
            return res;
          } else {
            return hierarchicalSelector(select_path, level + 1, res,
                                        invalidValue, inst, pexpr, returnType,
                                        muteError);
          }
        }
      }
    }
  } else if (struct_typespec *stpt = any_cast<struct_typespec>(object)) {
    for (typespec_member *member : *stpt->Members()) {
      if (member->VpiName() == elemName) {
        any *res = nullptr;
        if (returnType == ReturnType::TYPESPEC) {
          if (ref_typespec *mrt = member->Typespec()) {
            any *res = mrt->Actual_typespec();
            if (lastElem) {
              return res;
            } else {
              return hierarchicalSelector(select_path, level + 1, res,
                                          invalidValue, inst, pexpr, returnType,
                                          muteError);
            }
          }
        } else {
          res = member->Actual_value() ? member->Actual_value()
                                       : member->Default_value();
        }
        if (lastElem) {
          return res;
        } else {
          return hierarchicalSelector(select_path, level + 1, res, invalidValue,
                                      inst, pexpr, returnType, muteError);
        }
      }
    }
  } else if (io_decl *decl = any_cast<io_decl *>(object)) {
    if (const any *exp = decl->Expr()) {
      UHDM_OBJECT_TYPE ttps = exp->UhdmType();
      if (ttps == UHDM_OBJECT_TYPE::uhdmstruct_var) {
        if (const ref_typespec *rt = ((struct_var *)exp)->Typespec()) {
          if (const struct_typespec *stpt =
                  rt->Actual_typespec<struct_typespec>()) {
            for (typespec_member *member : *stpt->Members()) {
              if (member->VpiName() == elemName) {
                if (returnType == ReturnType::TYPESPEC) {
                  if (ref_typespec *mrt = member->Typespec()) {
                    any *res = mrt->Actual_typespec();
                    if (lastElem) {
                      return res;
                    } else {
                      return hierarchicalSelector(select_path, level + 1, res,
                                                  invalidValue, inst, pexpr,
                                                  returnType, muteError);
                    }
                  }
                } else {
                  any *res = member->Actual_value() ? member->Actual_value()
                                                    : member->Default_value();
                  // Same nested-member walk as the struct_var branch above.
                  if (lastElem || res == nullptr) return res;
                  return hierarchicalSelector(select_path, level + 1, res,
                                              invalidValue, inst, pexpr,
                                              returnType, muteError);
                }
              }
            }
          }
        }
      }
    }
    if (returnType == ReturnType::TYPESPEC) {
      if (const ref_typespec *rt = decl->Typespec()) {
        if (const typespec *tps = rt->Actual_typespec()) {
          UHDM_OBJECT_TYPE ttps = tps->UhdmType();
          if (ttps == UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
            struct_typespec *stpt = (struct_typespec *)tps;
            for (typespec_member *member : *stpt->Members()) {
              if (member->VpiName() == elemName) {
                if (ref_typespec *mrt = member->Typespec()) {
                  any *res = mrt->Actual_typespec();
                  if (lastElem) {
                    return res;
                  } else {
                    return hierarchicalSelector(select_path, level + 1, res,
                                                invalidValue, inst, pexpr,
                                                returnType, muteError);
                  }
                }
              }
            }
          } else if (ttps == UHDM_OBJECT_TYPE::uhdmclass_typespec) {
            class_typespec *stpt = (class_typespec *)tps;
            const class_defn *defn = stpt->Class_defn();
            while (defn) {
              if (defn->Variables()) {
                for (variables *member : *defn->Variables()) {
                  if (member->VpiName() == elemName) {
                    if (ref_typespec *mrt = member->Typespec()) {
                      return mrt->Actual_typespec();
                    }
                  }
                }
              }
              const class_defn *base_defn = nullptr;
              if (const extends *ext = defn->Extends()) {
                if (const ref_typespec *rt = ext->Class_typespec()) {
                  if (const class_typespec *tp =
                          rt->Actual_typespec<class_typespec>()) {
                    base_defn = tp->Class_defn();
                  }
                }
              }
              defn = base_defn;
            }
          }
        }
      }
    }
    if (returnType == ReturnType::VALUE) {
      VectorOfparam_assign *param_assigns = nullptr;
      if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
      } else if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
        param_assigns = ((design *)inst)->Param_assigns();
      } else if (const scope *spe = any_cast<const scope *>(inst)) {
        param_assigns = spe->Param_assigns();
      }
      if (param_assigns) {
        for (param_assign *param : *param_assigns) {
          if (param && param->Lhs()) {
            const std::string_view param_name = param->Lhs()->VpiName();
            if (param_name == elemName) {
              const std::string_view param_value_name = param->Rhs()->VpiName();
              any *objectrhs =
                  getObject(param_value_name, inst, pexpr, muteError);
              if (objectrhs == nullptr) {
                objectrhs = getValue(param_value_name, inst, pexpr, muteError);
              }
              return hierarchicalSelector(
                  select_path, level + 1, objectrhs ? objectrhs : param->Rhs(),
                  invalidValue, inst, pexpr, returnType, muteError);
            }
          }
        }
      }
    }
  } else if (nets *nt = any_cast<nets *>(object)) {
    UHDM_OBJECT_TYPE ttps = nt->UhdmType();
    if (ttps == UHDM_OBJECT_TYPE::uhdmstruct_net) {
      if (const ref_typespec *rt = ((struct_net *)nt)->Typespec()) {
        VectorOftypespec_member *members = nullptr;
        if (const struct_typespec *sts =
                rt->Actual_typespec<struct_typespec>()) {
          members = sts->Members();
        } else if (const union_typespec *uts =
                       rt->Actual_typespec<union_typespec>()) {
          members = uts->Members();
        }
        if (members) {
          for (typespec_member *member : *members) {
            if (member->VpiName() == elemName) {
              if (returnType == ReturnType::TYPESPEC) {
                if (ref_typespec *mrt = member->Typespec()) {
                  any *res = mrt->Actual_typespec();
                  if (lastElem) {
                    return res;
                  } else {
                    return hierarchicalSelector(select_path, level + 1, res,
                                                invalidValue, inst, pexpr,
                                                returnType, muteError);
                  }
                }
              } else {
                any *res = member->Actual_value() ? member->Actual_value()
                                                  : member->Default_value();
                // Same nested-member walk as the struct_var branch above.
                if (lastElem || res == nullptr) return res;
                return hierarchicalSelector(select_path, level + 1, res,
                                            invalidValue, inst, pexpr,
                                            returnType, muteError);
              }
            }
          }
        }
      }
    }
  } else if (port *tport = any_cast<port *>(object)) {
    any *low_conn = tport->Low_conn();
    if (low_conn) {
      if (low_conn->UhdmType() == uhdmref_obj) {
        ref_obj *ref = (ref_obj *)low_conn;
        any *actual = ref->Actual_group();
        if (actual) {
          if (actual->UhdmType() == uhdmmodport) {
            modport *mport = (modport *)actual;
            if (mport->Io_decls()) {
              for (io_decl *decl : *mport->Io_decls()) {
                if (elemName == decl->VpiName()) {
                  if (returnType == ReturnType::MEMBER) {
                    return decl;
                  } else if (returnType == ReturnType::TYPESPEC) {
                    if (decl->Typespec())
                      return decl->Typespec()->Actual_typespec();
                  } else {
                    return decl->Expr();
                  }
                }
              }
            }
          }
        }
      }
    }
  } else if (constant *cons = any_cast<constant *>(object)) {
    if (ref_typespec *rt = cons->Typespec()) {
      if (const typespec *ts = rt->Actual_typespec()) {
        UHDM_OBJECT_TYPE ttps = ts->UhdmType();
        if (ttps == UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
          struct_typespec *stpt = (struct_typespec *)ts;
          uint64_t from = 0;
          uint64_t width = 0;
          for (typespec_member *member : *stpt->Members()) {
            if (member->VpiName() == elemName) {
              width = size(member, invalidValue, inst, pexpr, true);
              if (cons->VpiSize() <= 64) {
                uint64_t iv = get_value(invalidValue, cons);
                uint64_t mask = 0;

                for (uint64_t i = from; i < uint64_t(from + width); i++) {
                  mask |= ((uint64_t)1 << i);
                }
                uint64_t res = iv & mask;
                res = res >> (from);
                cons->VpiValue("UINT:" + std::to_string(res));
                cons->VpiSize(static_cast<int32_t>(width));
                cons->VpiConstType(vpiUIntConst);
                return cons;
              } else {
                std::string_view val = cons->VpiValue();
                int32_t ctype = cons->VpiConstType();
                if (ctype == vpiHexConst) {
                  std::string_view vval =
                      val.substr(strlen("HEX:"), std::string::npos);
                  std::string bin = NumUtils::hexToBin(vval);
                  std::string res = bin.substr(from, width);
                  cons->VpiValue("BIN:" + res);
                  cons->VpiSize(static_cast<int32_t>(width));
                  cons->VpiConstType(vpiBinaryConst);
                  return cons;
                } else if (ctype == vpiBinaryConst) {
                  std::string_view bin =
                      val.substr(strlen("BIN:"), std::string::npos);
                  std::string_view res;
                  if (bin == "0")
                    res = bin;
                  else
                    res = bin.substr(from, width);
                  cons->VpiValue("BIN:" + std::string(res));
                  cons->VpiSize(static_cast<int32_t>(width));
                  cons->VpiConstType(vpiBinaryConst);
                  return cons;
                }
              }
            } else {
              from += size(member, invalidValue, inst, pexpr, true);
            }
          }
        }
      }
    }
  }

  int32_t selectIndex = -1;
  if (elemName.find('[') != std::string::npos) {
    std::string_view indexName = ltrim(elemName, '[');
    indexName = rtrim(indexName, ']');
    if (NumUtils::parseInt32(indexName, &selectIndex) == nullptr) {
      selectIndex = -1;
    }
    elemName.clear();
    if (const operation *oper = any_cast<const operation *>(object)) {
      int32_t opType = oper->VpiOpType();
      if (opType == vpiAssignmentPatternOp) {
        VectorOfany *operands = oper->Operands();
        // Element typespec from the pattern's own (array) typespec — needed
        // so the picked element can itself fold/select downstream.
        const typespec *elemTs = nullptr;
        if (oper->Typespec()) {
          if (const typespec *ots = oper->Typespec()->Actual_typespec()) {
            if (const packed_array_typespec *pt =
                    any_cast<const packed_array_typespec *>(ots)) {
              if (pt->Elem_typespec())
                elemTs = pt->Elem_typespec()->Actual_typespec();
            } else if (const array_typespec *at =
                           any_cast<const array_typespec *>(ots)) {
              if (at->Elem_typespec())
                elemTs = at->Elem_typespec()->Actual_typespec();
            } else if (const logic_typespec *lt =
                           any_cast<const logic_typespec *>(ots)) {
              if (lt->Elem_typespec())
                elemTs = lt->Elem_typespec()->Actual_typespec();
            }
          }
        }
        // Typedef-alias duplication (`typedef fmt_unsigned_t [0:3] t;`):
        // the Elem_typespec chain repeats the OUTER range, so the element
        // type is the chain's OWN Elem_typespec, one level deeper.
        bool dup_stripped = false;
        if (elemTs) {
          if (const logic_typespec *elt =
                  any_cast<const logic_typespec *>(elemTs)) {
            if (elt->Elem_typespec() &&
                elt->Elem_typespec()->Actual_typespec() && elt->Ranges() &&
                !elt->Ranges()->empty()) {
              elemTs = elt->Elem_typespec()->Actual_typespec();
              dup_stripped = true;
            }
          }
        }
        // Guard against Surelog's typedef-alias duplication: the
        // Elem_typespec can point at a typespec that repeats the OUTER
        // geometry.  Validate size(elem) * n == size(whole); if not,
        // synthesize a plain logic typespec of the true element width.
        if (!dup_stripped && elemTs && oper->Typespec() &&
            oper->Typespec()->Actual_typespec()) {
          const typespec *ots0 = oper->Typespec()->Actual_typespec();
          VectorOfrange *org = nullptr;
          if (const packed_array_typespec *pt0 =
                  any_cast<const packed_array_typespec *>(ots0))
            org = pt0->Ranges();
          else if (const array_typespec *at0 =
                       any_cast<const array_typespec *>(ots0))
            org = at0->Ranges();
          else if (const logic_typespec *lt0 =
                       any_cast<const logic_typespec *>(ots0))
            org = lt0->Ranges();
          if (org && !org->empty()) {
            bool giv = false;
            int64_t gl =
                get_value(giv, reduceExpr((any *)org->at(0)->Left_expr(), giv,
                                          inst, pexpr, muteError));
            int64_t gr =
                get_value(giv, reduceExpr((any *)org->at(0)->Right_expr(), giv,
                                          inst, pexpr, muteError));
            uint64_t gn =
                giv ? 0 : (uint64_t)(gl > gr ? gl - gr + 1 : gr - gl + 1);
            bool wiv = false;
            uint64_t ww = size(ots0, wiv, inst, pexpr, true, muteError);
            bool eiv2 = false;
            uint64_t ew0 = size(elemTs, eiv2, inst, pexpr, true, muteError);
            if (!wiv && gn > 0 && (ww % gn) == 0) {
              uint64_t exp_ew = ww / gn;
              if (eiv2 || ew0 != exp_ew) {
                logic_typespec *sub0 = s.MakeLogic_typespec();
                VectorOfrange *sr = s.MakeRangeVec();
                range *rg = s.MakeRange();
                constant *cl = s.MakeConstant();
                cl->VpiValue("INT:" + std::to_string((int64_t)exp_ew - 1));
                cl->VpiSize(64);
                cl->VpiConstType(vpiIntConst);
                constant *cr = s.MakeConstant();
                cr->VpiValue("INT:0");
                cr->VpiSize(64);
                cr->VpiConstType(vpiIntConst);
                rg->Left_expr(cl);
                rg->Right_expr(cr);
                sr->push_back(rg);
                sub0->Ranges(sr);
                elemTs = sub0;
              }
            }
          }
        }
        auto tagElem = [&](any *picked) -> any * {
          if (!picked || !elemTs) return picked;
          // Tag a CLONE, never the shared node: the picked element belongs
          // to a persisted pattern shared by every consumer, and mutating
          // its typespec re-types unrelated reads
          // (compressed_instr_decoder's CoproInstr constants).  Only an
          // untyped OPERATION needs the tag — it feeds the final
          // pattern-fold (fpnew's `'{default: PARALLEL}` element).
          if (picked->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation &&
              ((operation *)picked)->Typespec() == nullptr) {
            ElaboratorContext elabCtx(&s, false, true);
            if (any *cl = clone_tree(picked, &elabCtx)) {
              operation *pop = (operation *)cl;
              ref_typespec *rt = s.MakeRef_typespec();
              rt->Actual_typespec((typespec *)elemTs);
              rt->VpiParent(pop);
              pop->Typespec(rt);
              return cl;
            }
          }
          return picked;
        };
        // `'{default: v}` — every element is the default value.
        if (operands && operands->size() == 1 &&
            operands->at(0)->UhdmType() ==
                UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
          tagged_pattern *tp0 = (tagged_pattern *)operands->at(0);
          const typespec *tts =
              tp0->Typespec() ? tp0->Typespec()->Actual_typespec() : nullptr;
          if (tts && tts->VpiName() == "default" && selectIndex >= 0) {
            return hierarchicalSelector(
                select_path, level + 1, tagElem((any *)tp0->Pattern()),
                invalidValue, inst, pexpr, returnType, muteError);
          }
        }
        int32_t sInd = 0;
        for (auto operand : *operands) {
          if ((selectIndex >= 0) && (sInd == selectIndex)) {
            return hierarchicalSelector(select_path, level + 1,
                                        tagElem(operand), invalidValue, inst,
                                        pexpr, returnType, muteError);
          }
          sInd++;
        }
      }
    } else if (const logic_typespec *ltps =
                   any_cast<const logic_typespec *>(object)) {
      VectorOfrange *ranges = ltps->Ranges();
      if (ranges && (ranges->size() >= 2)) {
        logic_typespec *tmp = s.MakeLogic_typespec();
        VectorOfrange *tmpR = s.MakeRangeVec();
        for (uint32_t i = 1; i < ranges->size(); i++) {
          tmpR->push_back(ranges->at(i));
        }
        tmp->Ranges(tmpR);
        return tmp;
      }
    } else if (const array_typespec *ltps =
                   any_cast<const array_typespec *>(object)) {
      if (const ref_typespec *rt = ltps->Elem_typespec()) {
        return (typespec *)rt->Actual_typespec();
      }
    } else if (const packed_array_typespec *ltps =
                   any_cast<const packed_array_typespec *>(object)) {
      if (const ref_typespec *rt = ltps->Elem_typespec()) {
        return (typespec *)rt->Actual_typespec();
      }
    } else if (constant *c = any_cast<constant *>(object)) {
      // ELEMENT select on a packed-array-typed constant: `[N]` must slice
      // the whole element, not bit N (fpnew_top's
      // `Implementation.UnitTypes[opgrp]` was stamped with single bits
      // tracking the genvar, poisoning paramod uniquification, constant
      // folding and generate elaboration downstream).  A pattern-member
      // constant often carries NO typespec (a >64-bit struct resolves
      // through the complex-value pattern, whose members are bare) — derive
      // the expected type by walking the select path from the base
      // parameter's typespec.
      const typespec *walk_ts = nullptr;
      if ((c->Typespec() == nullptr ||
           c->Typespec()->Actual_typespec() == nullptr) &&
          level >= 1) {
        const typespec *tps = nullptr;
        // At COMPILE time there is no instance to walk, but the host knows
        // the component's parameter typespecs (getTypespecFunctor ->
        // getParamTypespec): a module-local `localparam logic [15:0][3:0] T
        // = 64'h...; T[10]` was folding to BIT 10 for want of it.
        if (!inst && getTypespecFunctor) {
          if (any *tsobj = getTypespecFunctor(select_path[0], inst, pexpr))
            tps = any_cast<const typespec *>(tsobj);
        }
        // The base may be a PACKAGE parameter — resolve through the same
        // functor chain decodeHierPath uses.
        if (any *bobj = getObject(select_path[0], inst, pexpr, muteError)) {
          if (param_assign *bpa = any_cast<param_assign *>(bobj))
            bobj = (any *)bpa->Lhs();
          if (const parameter *bp = any_cast<const parameter *>(bobj))
            if (bp->Typespec()) tps = bp->Typespec()->Actual_typespec();
        }
        std::string_view baseName = select_path[0];
        size_t cpos = baseName.rfind("::");
        if (cpos != std::string_view::npos) baseName.remove_prefix(cpos + 2);
        const any *tmpi = inst;
        while (!tps && tmpi) {
          VectorOfparam_assign *pas = nullptr;
          if (tmpi->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
          } else if (tmpi->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
            pas = ((design *)tmpi)->Param_assigns();
          } else if (const scope *spe = any_cast<const scope *>(tmpi)) {
            pas = spe->Param_assigns();
          }
          if (pas) {
            for (param_assign *pa : *pas) {
              if (!pa->Lhs()) continue;
              std::string_view ln = pa->Lhs()->VpiName();
              size_t lpos = ln.rfind("::");
              if (lpos != std::string_view::npos) ln.remove_prefix(lpos + 2);
              if (ln == baseName || pa->Lhs()->VpiName() == select_path[0]) {
                if (const parameter *p = any_cast<const parameter *>(pa->Lhs()))
                  if (p->Typespec()) tps = p->Typespec()->Actual_typespec();
                break;
              }
            }
          }
          tmpi = tmpi->VpiParent();
        }
        const typespec *cur = tps;
        auto unwrapA = [](const typespec *t) -> const typespec * {
          if (t->UhdmType() == UHDM_OBJECT_TYPE::uhdmpacked_array_typespec) {
            if (const ref_typespec *rt =
                    ((packed_array_typespec *)t)->Elem_typespec())
              return rt->Actual_typespec();
            return nullptr;
          } else if (t->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
            if (const ref_typespec *rt = ((array_typespec *)t)->Elem_typespec())
              return rt->Actual_typespec();
            return nullptr;
          }
          return t;
        };
        for (uint32_t wl = 1; wl < level && cur; wl++) {
          const std::string &tok = select_path[wl];
          if (!tok.empty() && tok[0] == '[') {
            const typespec *nxt = unwrapA(cur);
            cur = (nxt == cur) ? nullptr : nxt;
          } else {
            const struct_typespec *st =
                (cur->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec)
                    ? (const struct_typespec *)cur
                    : nullptr;
            const typespec *next = nullptr;
            if (st && st->Members()) {
              for (typespec_member *member : *st->Members()) {
                if (member->VpiName() == tok) {
                  if (const ref_typespec *mrt = member->Typespec())
                    next = mrt->Actual_typespec();
                  break;
                }
              }
            }
            cur = next;
          }
        }
        walk_ts = cur;
      }
      if (constant *ec =
              reducePackedElemSelect(c, selectIndex, this, s, invalidValue,
                                     inst, pexpr, muteError, walk_ts)) {
        if (lastElem) {
          if (returnType == ReturnType::TYPESPEC) {
            if (ref_typespec *rt = ec->Typespec()) return rt->Actual_typespec();
            return nullptr;
          }
          return ec;
        }
        return hierarchicalSelector(select_path, level + 1, ec, invalidValue,
                                    inst, pexpr, returnType, muteError);
      }
      if (expr *tmp = reduceBitSelect(c, selectIndex, invalidValue, inst, pexpr,
                                      muteError)) {
        if (returnType == ReturnType::TYPESPEC) {
          if (ref_typespec *rt = tmp->Typespec()) {
            return rt->Actual_typespec();
          }
          return nullptr;
        }
        return tmp;
      }
      return object;
    }
  } else if (level == 0) {
    return hierarchicalSelector(select_path, level + 1, object, invalidValue,
                                inst, pexpr, returnType, muteError);
  }

  if (const operation *oper = any_cast<const operation *>(object)) {
    int32_t opType = oper->VpiOpType();

    if (opType == vpiAssignmentPatternOp) {
      VectorOfany *operands = oper->Operands();
      any *defaultPattern = nullptr;
      int32_t sInd = 0;

      int32_t bIndex = -1;
      const typespec *bMemberTs = nullptr;
      if (inst) {
        /*
        any *baseP = nullptr;
        VectorOfany *parameters = nullptr;
        if (inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
        } else if (inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
          parameters = ((design *)inst)->Parameters();
        } else if (any_cast<scope *>(inst)) {
          parameters = ((scope *)inst)->Parameters();
        }
        if (parameters) {
          for (auto p : *parameters) {
            if (p->VpiName() == select_path[0]) {
              baseP = p;
              break;
            }
          }
        }
        */
        {
          any *baseP = getObject(select_path[0], inst, pexpr, muteError);
          const typespec *tps = nullptr;
          if (parameter *p = any_cast<parameter *>(baseP)) {
            if (const ref_typespec *rt = p->Typespec()) {
              tps = rt->Actual_typespec();
            }
          } else if (operation *op = any_cast<operation *>(baseP)) {
            if (const ref_typespec *rt = op->Typespec()) {
              tps = rt->Actual_typespec();
            }
          } else if (io_decl *decl = any_cast<io_decl *>(baseP)) {
            if (const ref_typespec *rt = decl->Typespec()) {
              tps = rt->Actual_typespec();
            }
          }
          // A struct parameter's VALUE is a bare assignment-pattern operation
          // that carries no typespec (only NAMED operands are tagged with their
          // member type).  The declared struct type is on the PARAMETER
          // declaration in the REAL design component — unreachable from the
          // placeholder `inst` used during expression reduction.  Ask the host
          // (Surelog) to resolve the name to its declared typespec through a
          // dedicated functor; this side-channel does NOT feed value
          // resolution, so instance-specific parameter values are unaffected.
          if (tps == nullptr && getTypespecFunctor) {
            if (any *tsobj = getTypespecFunctor(select_path[0], inst, pexpr)) {
              if (const typespec *t = any_cast<const typespec *>(tsobj)) {
                tps = t;
              }
            }
          }
          if (tps) {
            // `tps` is the DECLARED type of the ROOT base (select_path[0]).
            // Walk the already-consumed path elements (select_path[1..level-1])
            // down to the type that directly contains `elemName`, honoring both
            // struct-member descents (e.g. `CFG.HSK.DLY` where `HSK` is a
            // nested struct) and array-index tokens `[N]` (e.g.
            // `FP_ENCODINGS[fmt] .exp_bits`, where the element type must be
            // unwrapped).  Computing the containing struct lets a POSITIONAL
            // pattern operand be indexed by member order below.
            const typespec *cur = tps;
            auto unwrapArray = [](const typespec *t) -> const typespec * {
              if (t->UhdmType() ==
                  UHDM_OBJECT_TYPE::uhdmpacked_array_typespec) {
                if (const ref_typespec *rt =
                        ((packed_array_typespec *)t)->Elem_typespec())
                  return rt->Actual_typespec();
                return nullptr;
              } else if (t->UhdmType() ==
                         UHDM_OBJECT_TYPE::uhdmarray_typespec) {
                if (const ref_typespec *rt =
                        ((array_typespec *)t)->Elem_typespec())
                  return rt->Actual_typespec();
                return nullptr;
              }
              return t;
            };
            for (uint32_t lvl = 1; lvl < level && cur; lvl++) {
              const std::string &tok = select_path[lvl];
              if (!tok.empty() && tok[0] == '[') {
                cur = unwrapArray(cur);
              } else {
                const struct_typespec *st =
                    (cur->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec)
                        ? (const struct_typespec *)cur
                        : nullptr;
                const typespec *next = nullptr;
                if (st && st->Members()) {
                  for (typespec_member *member : *st->Members()) {
                    if (member->VpiName() == tok) {
                      if (const ref_typespec *mrt = member->Typespec())
                        next = mrt->Actual_typespec();
                      break;
                    }
                  }
                }
                cur = next;
              }
            }
            // Peel any array dimensions still in front of the member access.
            while (cur &&
                   (cur->UhdmType() ==
                        UHDM_OBJECT_TYPE::uhdmpacked_array_typespec ||
                    cur->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec)) {
              const typespec *nxt = unwrapArray(cur);
              if (nxt == cur) break;
              cur = nxt;
            }
            if (cur &&
                cur->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec) {
              struct_typespec *sts = (struct_typespec *)cur;
              if (sts->Members()) {
                uint32_t i = 0;
                for (typespec_member *member : *sts->Members()) {
                  if (member->VpiName() == elemName) {
                    bIndex = i;
                    if (const ref_typespec *mrt = member->Typespec())
                      bMemberTs = mrt->Actual_typespec();
                    break;
                  }
                  i++;
                }
              }
            }
          }
        }
      }
      if (inst) {
        const any *tmpInstance = inst;
        while ((bIndex == -1) && tmpInstance) {
          VectorOfparam_assign *param_assigns = nullptr;
          if (tmpInstance->UhdmType() ==
              UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
          } else if (tmpInstance->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
            param_assigns = ((design *)tmpInstance)->Param_assigns();
          } else if (const scope *spe = any_cast<const scope *>(tmpInstance)) {
            param_assigns = spe->Param_assigns();
          }
          if (param_assigns) {
            for (param_assign *param : *param_assigns) {
              if (param && param->Lhs()) {
                const std::string_view param_name = param->Lhs()->VpiName();
                if (param_name == select_path[0]) {
                  if (const parameter *p =
                          any_cast<const parameter *>(param->Lhs())) {
                    if (const ref_typespec *rt = p->Typespec()) {
                      if (const typespec *tps = rt->Actual_typespec()) {
                        if (tps->UhdmType() ==
                            UHDM_OBJECT_TYPE::uhdmpacked_array_typespec) {
                          if (const ref_typespec *ert =
                                  ((packed_array_typespec *)tps)
                                      ->Elem_typespec()) {
                            tps = ert->Actual_typespec();
                          }
                        } else if (tps->UhdmType() ==
                                   UHDM_OBJECT_TYPE::uhdmarray_typespec) {
                          if (const ref_typespec *ert =
                                  ((array_typespec *)tps)->Elem_typespec()) {
                            tps = ert->Actual_typespec();
                          }
                        }
                        if (tps && (tps->UhdmType() ==
                                    UHDM_OBJECT_TYPE::uhdmstruct_typespec)) {
                          struct_typespec *sts = (struct_typespec *)tps;
                          if (VectorOftypespec_member *members =
                                  sts->Members()) {
                            uint32_t i = 0;
                            for (typespec_member *member : *members) {
                              if (member->VpiName() == elemName) {
                                bIndex = i;
                                break;
                              }
                              i++;
                            }
                          }
                        }
                      }
                    }
                  }
                }
              }
            }
          }
          tmpInstance = tmpInstance->VpiParent();
        }
      }
      for (auto operand : *operands) {
        UHDM_OBJECT_TYPE operandType = operand->UhdmType();
        if (operandType == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
          tagged_pattern *tpatt = (tagged_pattern *)operand;
          const typespec *tps = nullptr;
          if (const ref_typespec *rt = tpatt->Typespec()) {
            tps = rt->Actual_typespec();
          }
          if (tps && tps->VpiName() == "default") {
            defaultPattern = (any *)tpatt->Pattern();
          }
          if (tps && !elemName.empty() && (tps->VpiName() == elemName)) {
            const any *patt = tpatt->Pattern();
            UHDM_OBJECT_TYPE pattType = patt->UhdmType();
            if (pattType == UHDM_OBJECT_TYPE::uhdmconstant) {
              any *ex = reduceExpr((expr *)patt, invalidValue, inst, pexpr,
                                   muteError);
              // Attach the member's TRUE typespec to the pattern's folded
              // constant: it usually carries none (and can carry a
              // mis-recorded size), so a following `[N]` bit-selected
              // instead of element-selecting (fpnew's
              // `Implementation.UnitTypes[opgrp]`).
              if (constant *exc = any_cast<constant *>(ex)) {
                if (exc->Typespec() == nullptr) {
                  const struct_typespec *stps2 = nullptr;
                  if (const expr *oe = any_cast<const expr *>(object))
                    if (oe->Typespec())
                      stps2 = any_cast<const struct_typespec *>(
                          oe->Typespec()->Actual_typespec());
                  if (stps2 && stps2->Members()) {
                    for (typespec_member *m2 : *stps2->Members()) {
                      if (m2->VpiName() == elemName && m2->Typespec()) {
                        ref_typespec *rt2 = s.MakeRef_typespec();
                        rt2->Actual_typespec(
                            (typespec *)m2->Typespec()->Actual_typespec());
                        rt2->VpiParent(exc);
                        exc->Typespec(rt2);
                        break;
                      }
                    }
                  }
                }
              }
              if (level < select_path.size()) {
                ex =
                    hierarchicalSelector(select_path, level + 1, ex,
                                         invalidValue, inst, pexpr, returnType);
              }
              if (returnType == ReturnType::TYPESPEC) {
                if (typespec *tp = any_cast<typespec>(ex)) {
                  return tp;
                } else if (expr *ep = any_cast<expr>(ex)) {
                  if (ref_typespec *rt = ep->Typespec()) {
                    return rt->Actual_typespec();
                  }
                } else if (io_decl *id = any_cast<io_decl>(ex)) {
                  if (ref_typespec *rt = id->Typespec()) {
                    return rt->Actual_typespec();
                  }
                } else if (typespec *tp = any_cast<typespec>(object)) {
                  return tp;
                } else if (expr *ep = any_cast<expr>(object)) {
                  if (ref_typespec *rt = ep->Typespec()) {
                    return rt->Actual_typespec();
                  }
                } else if (io_decl *id = any_cast<io_decl>(object)) {
                  if (ref_typespec *rt = id->Typespec()) {
                    return rt->Actual_typespec();
                  }
                }
                return nullptr;
              }
              return ex;
            } else if (pattType == UHDM_OBJECT_TYPE::uhdmoperation) {
              // Tag the member's pattern with the member typespec (the
              // tagged_pattern's typespec IS the member type) so nested
              // `[N]` selects and final folding know the geometry.
              operation *patt_op = (operation *)patt;
              if (patt_op->Typespec() == nullptr && tps) {
                ref_typespec *rt3 = s.MakeRef_typespec();
                rt3->Actual_typespec((typespec *)tps);
                rt3->VpiParent(patt_op);
                patt_op->Typespec(rt3);
              }
              return hierarchicalSelector(select_path, level + 1, (expr *)patt,
                                          invalidValue, inst, pexpr,
                                          returnType);
            }
          }
        } else if (operandType == UHDM_OBJECT_TYPE::uhdmconstant) {
          if ((bIndex >= 0) && (bIndex == sInd)) {
            // Attach the member's TRUE typespec to the positional constant:
            // pre-folded pattern operands carry none (and can carry a
            // mis-recorded size), so a following `[N]` bit-selected instead
            // of element-selecting.
            if (bMemberTs) {
              constant *oc = (constant *)operand;
              if (oc->Typespec() == nullptr) {
                ref_typespec *ort = s.MakeRef_typespec();
                ort->Actual_typespec((typespec *)bMemberTs);
                ort->VpiParent(oc);
                oc->Typespec(ort);
              }
            }
            return hierarchicalSelector(select_path, level + 1, (expr *)operand,
                                        invalidValue, inst, pexpr, returnType);
          }
        } else if (operandType == UHDM_OBJECT_TYPE::uhdmoperation) {
          // A positional operand that is itself an assignment-pattern (a nested
          // struct value, e.g. `HSK` in `cfg_t`).  This happens when a struct
          // parameter's value comes from a package localparam whose clone lost
          // the tagged-pattern member names, leaving a purely positional tree.
          if ((bIndex >= 0) && (bIndex == sInd)) {
            // Tag the member's value with its declared typespec so nested
            // `[N]` selects and final pattern folding know the geometry
            // (fpnew's Implementation.UnitTypes[opgrp]).
            if (bMemberTs) {
              operation *oop = (operation *)operand;
              if (oop->Typespec() == nullptr) {
                ref_typespec *ort = s.MakeRef_typespec();
                ort->Actual_typespec((typespec *)bMemberTs);
                ort->VpiParent(oop);
                oop->Typespec(ort);
              }
            }
            return hierarchicalSelector(select_path, level + 1, operand,
                                        invalidValue, inst, pexpr, returnType);
          }
        }
        sInd++;
      }
      if (defaultPattern) {
        if (expr *ex = any_cast<expr *>(defaultPattern)) {
          ex = reduceExpr(ex, invalidValue, inst, pexpr, muteError);
          if (returnType == ReturnType::TYPESPEC) {
            if (typespec *tp = any_cast<typespec>(ex)) {
              return tp;
            } else if (expr *ep = any_cast<expr>(ex)) {
              if (ref_typespec *rt = ep->Typespec()) {
                return rt->Actual_typespec();
              }
            } else if (io_decl *id = any_cast<io_decl>(ex)) {
              if (ref_typespec *rt = id->Typespec()) {
                return rt->Actual_typespec();
              }
            } else if (typespec *tp = any_cast<typespec>(object)) {
              return tp;
            } else if (expr *ep = any_cast<expr>(object)) {
              if (ref_typespec *rt = ep->Typespec()) {
                return rt->Actual_typespec();
              }
            } else if (io_decl *id = any_cast<io_decl>(object)) {
              if (ref_typespec *rt = id->Typespec()) {
                return rt->Actual_typespec();
              }
            }
            return nullptr;
          }
          return ex;
        }
      }
    }
  }
  return nullptr;
}

// Does `e` reference `name` (a ref_obj / select base / nested operand or call
// argument)?  Used by evalFunc to refuse binding a formal to an argument
// expression that still mentions a formal of the SAME name — the classic
// `outer(inner(x))` with both formals called `g`: inner's non-constant result
// `{g[0], g[1]}` bound to outer's `g` makes getValue("g") reduce to itself.
static bool exprRefsName(const any *e, std::string_view name, int depth = 0) {
  if (!e || depth > 64) return false;
  switch (e->UhdmType()) {
    case UHDM_OBJECT_TYPE::uhdmref_obj:
      return ((const ref_obj *)e)->VpiName() == name;
    case UHDM_OBJECT_TYPE::uhdmbit_select: {
      const bit_select *b = (const bit_select *)e;
      return b->VpiName() == name ||
             exprRefsName(b->VpiIndex(), name, depth + 1);
    }
    case UHDM_OBJECT_TYPE::uhdmpart_select: {
      const part_select *ps = (const part_select *)e;
      return ps->VpiName() == name ||
             exprRefsName(ps->Left_range(), name, depth + 1) ||
             exprRefsName(ps->Right_range(), name, depth + 1);
    }
    case UHDM_OBJECT_TYPE::uhdmindexed_part_select: {
      const indexed_part_select *ps = (const indexed_part_select *)e;
      return ps->VpiName() == name ||
             exprRefsName(ps->Base_expr(), name, depth + 1) ||
             exprRefsName(ps->Width_expr(), name, depth + 1);
    }
    case UHDM_OBJECT_TYPE::uhdmvar_select: {
      const var_select *vs = (const var_select *)e;
      if (vs->VpiName() == name) return true;
      if (vs->Exprs())
        for (auto x : *vs->Exprs())
          if (exprRefsName(x, name, depth + 1)) return true;
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      const operation *op = (const operation *)e;
      if (op->Operands())
        for (auto x : *op->Operands())
          if (exprRefsName(x, name, depth + 1)) return true;
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmfunc_call:
    case UHDM_OBJECT_TYPE::uhdmsys_func_call: {
      const tf_call *c = (const tf_call *)e;
      if (c->Tf_call_args())
        for (auto x : *c->Tf_call_args())
          if (exprRefsName(x, name, depth + 1)) return true;
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmhier_path: {
      // op.imm: the path's root names the object; a later element can be
      // an indexed select of one (a[i].f).
      const hier_path *hp = (const hier_path *)e;
      if (const VectorOfany *elems = hp->Path_elems()) {
        if (!elems->empty() && exprRefsName(elems->front(), name, depth + 1))
          return true;
        for (size_t i = 1; i < elems->size(); i++)
          if (const bit_select *b = any_cast<const bit_select *>(elems->at(i)))
            if (exprRefsName(b->VpiIndex(), name, depth + 1)) return true;
      }
      return false;
    }
    default:
      return false;
  }
}

// Element `index` of dimension `dim` of a packed table held as a CONCAT:
// the operands are listed MSB-first as written (`{row4, row3, ..., row0}`
// for a `[4:0]` dimension), or LSB-first when Surelog has already
// reordered them (VpiReordered).  Taking `ops->at(index)` is right only in
// the latter case; for the former, element k of a descending `[L:R]`
// dimension sits at position L - k.  black-parrot's bsg_wormhole_router
// read `routing_matrix_p[1][i]` (`bit [1:0][dirs][dirs]`, overridden with
// the package constant StrictYX) from the [0] half with its rows reversed,
// and every output channel was sized for the wrong set of inputs.
static int64_t concatElementPosition(const var_select *sel, uint32_t dim,
                                     const operation *op, uint64_t index,
                                     ExprEval *ev, const any *inst,
                                     const any *pexpr, bool muteError) {
  VectorOfany *ops = op->Operands();
  if (ops == nullptr) return -1;
  const int64_t n = (int64_t)ops->size();
  int64_t left = -1, right = -1;
  bool have = false;
  const typespec *ts = nullptr;
  if (const parameter *par = any_cast<const parameter *>(sel->Actual_group()))
    if (par->Typespec()) ts = par->Typespec()->Actual_typespec();
  if (ts == nullptr)
    if (const ref_typespec *rt = op->Typespec()) ts = rt->Actual_typespec();
  VectorOfrange *ranges = nullptr;
  if (ts) {
    switch (ts->UhdmType()) {
      case UHDM_OBJECT_TYPE::uhdmlogic_typespec:
        ranges = ((const logic_typespec *)ts)->Ranges();
        break;
      case UHDM_OBJECT_TYPE::uhdmbit_typespec:
        ranges = ((const bit_typespec *)ts)->Ranges();
        break;
      case UHDM_OBJECT_TYPE::uhdmint_typespec:
        ranges = ((const int_typespec *)ts)->Ranges();
        break;
      case UHDM_OBJECT_TYPE::uhdmpacked_array_typespec:
        ranges = ((const packed_array_typespec *)ts)->Ranges();
        break;
      case UHDM_OBJECT_TYPE::uhdmarray_typespec:
        ranges = ((const array_typespec *)ts)->Ranges();
        break;
      default:
        break;
    }
  }
  if (ranges && dim < ranges->size()) {
    range *r = ranges->at(dim);
    bool iv = false;
    int64_t l = (int64_t)ev->get_value(
        iv, ev->reduceExpr(r->Left_expr(), iv, inst, pexpr, muteError));
    bool iv1 = iv;  // each operand's own validity
    int64_t rr = (int64_t)ev->get_value(
        iv1, ev->reduceExpr(r->Right_expr(), iv1, inst, pexpr, muteError));
    iv = iv || iv1;
    if (!iv) {
      left = l;
      right = rr;
      have = true;
    }
  }
  int64_t pos;
  if (have && (std::abs(left - right) + 1) == n) {
    // position in the MSB-first (as-written) order
    pos = (left >= right) ? (left - (int64_t)index) : ((int64_t)index - left);
  } else {
    pos = n - 1 - (int64_t)index;  // assume a descending [N-1:0] dimension
  }
  if (op->VpiReordered()) pos = n - 1 - pos;
  if (pos < 0 || pos >= n) return -1;
  return pos;
}

// A constant written with x / z / ? digits (`20'h0_8???`, an address MATCH
// pattern) has no numeric value: folding it through get_value() turns the
// wildcard digits into 0 (or drops them).  Return its binary image at its
// declared size -- extended with the leftmost digit when that digit is
// x / z / ? (IEEE 1800-2017 5.7.1), otherwise with 0 -- or false when the
// constant has no such digit.
static bool wildcardBinaryImage(const constant *c, std::string &out) {
  if (c == nullptr) return false;
  std::string_view sv = c->VpiValue();
  std::string bits;
  if (sv.find("BIN:") == 0) {
    bits = std::string(sv.substr(4));
  } else if (sv.find("HEX:") == 0) {
    bits = NumUtils::hexToBin(sv.substr(4));
  } else {
    return false;
  }
  if (bits.find_first_of("xXzZ?") == std::string::npos) return false;
  for (char &ch : bits) {
    if (ch == 'X')
      ch = 'x';
    else if (ch == 'Z')
      ch = 'z';
  }
  int32_t size = c->VpiSize();
  if (size > 0) {
    if ((int32_t)bits.size() < size) {
      char pad = '0';
      char msb = bits.empty() ? '0' : bits[0];
      if (msb == 'x' || msb == 'z' || msb == '?') pad = msb;
      bits.insert(0, size - bits.size(), pad);
    } else if ((int32_t)bits.size() > size) {
      bits.erase(0, bits.size() - size);
    }
  }
  out = bits;
  return true;
}

// The stack a reduction may take, from its outermost reduceExpr: 4 MB, or
// half the thread's stack when that is smaller.  The depth bound below
// counts levels, but a level's frames are many times larger in an
// unoptimised build: a VHDL recursion that never ends (`deep(n + 1)`) took
// 1-2 MB to reach the bound in a release build and overflowed the 8 MB
// stack of a clang debug one (Surelog #4495).  A fixed budget gives the
// same results on every platform of a release build.
static size_t reduceStackBudget() {
  size_t budget = size_t{4} << 20;
#if !defined(_WIN32)
  struct rlimit rl{};
  if (getrlimit(RLIMIT_STACK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
    budget = std::min(budget, static_cast<size_t>(rl.rlim_cur) / 2);
#endif
  return budget;
}

static uintptr_t stackHere() {
  char probe = 0;
  return reinterpret_cast<uintptr_t>(&probe);
}

// Both operands are SIZED unsigned literals (`2'b11`, `4'hF`; not an unsized
// integer, a real or a string) narrower than 64 bits: the LRM width of their
// sum / difference / product is the wider operand's, but the value depends
// on the CONTEXT the expression sits in (11.6) -- `2'b11 + 2'b01` is 4 inside
// `case (s)` of a 4-bit `s` and 0 as a condition.  A folded constant carries
// one value and one size, so when the exact result does not fit that size
// (or is negative) no constant is right in every context: leave the operation
// for the consumer, which knows the context (YosysHQ/yosys#6596).
static bool sizedUnsignedFoldOverflows(const expr *e0, const expr *e1,
                                       long double exact) {
  int32_t w = 0;
  for (const expr *e : {e0, e1}) {
    if (e == nullptr || e->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
      return false;
    const constant *c = (const constant *)e;
    switch (c->VpiConstType()) {
      case vpiBinaryConst:
      case vpiHexConst:
      case vpiOctConst:
      case vpiUIntConst:
        break;
      default:
        return false;
    }
    if (c->VpiSize() <= 0 || c->VpiSize() >= 64) return false;
    // A value of a SIGNED type is no unsigned literal, whatever Surelog's
    // UINT tag says: an integer parameter's value substituted in a
    // generate scope (`parameter A = 5`, typed int) arrives as UINT:5 of 32
    // bits, and `A - B` with B = 7 is -2 (LRM 6.20.2, 5.7.1).  Left as the
    // operation, it was read as 32'hFFFFFFFE, so `x << (A - B + 2)` shifted
    // by 2^32.
    if (const ref_typespec *rt = c->Typespec()) {
      bool known = false;
      if (typespecSigned(rt->Actual_typespec(), known) && known) return false;
    }
    if (std::string_view(c->VpiValue()).find_first_of("xXzZ") !=
        std::string_view::npos)
      return false;
    w = std::max(w, c->VpiSize());
  }
  if (exact < 0) return true;
  return exact >= (long double)(UINT64_C(1) << w);
}

// The type of the parameter a select (or a reference) is bound to, else
// null.
static const typespec *boundParameterTypespec(const any *ref) {
  const ref_obj *ro = any_cast<const ref_obj *>(ref);
  const parameter *par =
      ro ? any_cast<const parameter *>(ro->Actual_group()) : nullptr;
  return (par && par->Typespec()) ? par->Typespec()->Actual_typespec()
                                  : nullptr;
}

// Whether `ts` is a packed array of more than one dimension, or of
// elements of a declared type: a select of it is an element, not a bit.
static bool packedMultiDim(const typespec *ts) {
  if (ts == nullptr) return false;
  if (any_cast<const packed_array_typespec *>(ts)) return true;
  if (const logic_typespec *lt = any_cast<const logic_typespec *>(ts))
    return lt->Elem_typespec() || (lt->Ranges() && lt->Ranges()->size() >= 2);
  if (const bit_typespec *bt = any_cast<const bit_typespec *>(ts))
    return bt->Bit_typespec() || (bt->Ranges() && bt->Ranges()->size() >= 2);
  return false;
}

// The declared bounds of the first dimension of `ts`, an array type
// (`g : t_vec(1 to 3)`, `int n [2:4]`).  False for any other type.
static bool arrayBounds(ExprEval &eval, const typespec *ts, const any *inst,
                        const any *pexpr, bool muteError, int64_t &left,
                        int64_t &right) {
  const array_typespec *at = any_cast<const array_typespec *>(ts);
  if (at == nullptr || at->Ranges() == nullptr || at->Ranges()->empty())
    return false;
  const range *r = at->Ranges()->at(0);
  bool inv = false;
  left = (int64_t)eval.get_value(
      inv, eval.reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError));
  right = (int64_t)eval.get_value(
      inv, eval.reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError));
  return !inv;
}

// The type a select of `ts` yields, one dimension of it selected: the
// remaining dimensions of an array type of several (`int R [0:1][2:1]`),
// else its element type (VHDL `int_vec2(1 to 3)(1 to 2)`, an array of
// integer_vector).  `rng` counts the dimensions of `ts` already selected; it
// is advanced, or reset when the element type is returned.  Null when that
// type is not known.
static const typespec *selectedTypespec(const typespec *ts, uint32_t &rng) {
  const array_typespec *at = any_cast<const array_typespec *>(ts);
  if (at == nullptr) return nullptr;
  if (at->Ranges() && rng + 1 < at->Ranges()->size()) {
    ++rng;
    return ts;
  }
  rng = 0;
  const ref_typespec *ert = at->Elem_typespec();
  return ert ? ert->Actual_typespec() : nullptr;
}

// The bounds of the range `r`, folded.
static bool rangeBounds(ExprEval &eval, const range *r, const any *inst,
                        const any *pexpr, bool muteError, int64_t &left,
                        int64_t &right) {
  bool inv = false;
  left = (int64_t)eval.get_value(
      inv, eval.reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError));
  right = (int64_t)eval.get_value(
      inv, eval.reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError));
  return !inv;
}

// The declared bounds of dimension `rng` of `ts`, an array type.
static bool arrayDimBounds(ExprEval &eval, const typespec *ts, uint32_t rng,
                           const any *inst, const any *pexpr, bool muteError,
                           int64_t &left, int64_t &right) {
  const array_typespec *at = any_cast<const array_typespec *>(ts);
  if (at == nullptr || at->Ranges() == nullptr || rng >= at->Ranges()->size())
    return false;
  return rangeBounds(eval, at->Ranges()->at(rng), inst, pexpr, muteError, left,
                     right);
}

// The value of a VHDL character literal `name` ('a') that names the
// enumeration literal `ec`: its position, typed by its enumeration.
static constant *charLiteralValue(Serializer &s, const enum_const *ec,
                                  std::string_view name) {
  std::string_view v = ec->VpiValue();
  if (v.find("UINT:") != 0 && v.find("INT:") != 0) return nullptr;
  constant *c = s.MakeConstant();
  c->VpiValue(v);
  c->VpiDecompile(name);
  c->VpiSize(ec->VpiSize() > 0 ? ec->VpiSize() : 32);
  c->VpiConstType(v.find("UINT:") == 0 ? vpiUIntConst : vpiIntConst);
  if (enum_typespec *et = any_cast<enum_typespec *>((any *)ec->VpiParent())) {
    ref_typespec *rt = s.MakeRef_typespec();
    rt->Actual_typespec(et);
    rt->VpiParent(c);
    c->Typespec(rt);
  }
  return c;
}

// Whether `ts` is an array type a VHDL string value can be of: an array
// type, or a constrained STRING (an SV string has no range).
static bool charArrayTypespec(const typespec *ts) {
  if (any_cast<const array_typespec *>(ts)) return true;
  const string_typespec *st = any_cast<const string_typespec *>(ts);
  return st && st->Ranges() && !st->Ranges()->empty();
}

// Element `index` of a VHDL string value (`STRING:abc`) of the
// one-dimensional array type `ts`, whose elements are characters: the
// character at its position from the left of the declared range.  Its
// value is the character's code for CHARACTER (as the literal 'a' is
// read), the position of the enumeration literal for a character
// enumeration of the design (`type t_abc is ('a', 'b', 'c')`: 'a' is 0).
// A bit of the string's ASCII image is neither (Surelog#4822: `f(1) = 'a'`
// folded to false).  Null when the element cannot be told.
static constant *stringElement(ExprEval &eval, Serializer &s,
                               const constant *str, const typespec *ts,
                               int64_t index, const any *inst, const any *pexpr,
                               bool muteError) {
  if (str == nullptr || str->VpiConstType() != vpiStringConst) return nullptr;
  std::string_view v = str->VpiValue();
  if (v.find("STRING:") != 0) return nullptr;
  v.remove_prefix(std::string_view("STRING:").size());
  // A constrained VHDL STRING (`string(1 to 3)`): of CHARACTERs.
  const string_typespec *st = any_cast<const string_typespec *>(ts);
  const array_typespec *at = any_cast<const array_typespec *>(ts);
  const VectorOfrange *rgs = st ? st->Ranges() : (at ? at->Ranges() : nullptr);
  if (rgs == nullptr || rgs->size() != 1) return nullptr;
  int64_t left = 0, right = 0;
  if (!rangeBounds(eval, rgs->at(0), inst, pexpr, muteError, left, right))
    return nullptr;
  const int64_t width = std::abs(left - right) + 1;
  if (width != (int64_t)v.size()) return nullptr;
  const int64_t pos = left <= right ? index - left : left - index;
  if (pos < 0 || pos >= width) return nullptr;
  const char ch = v[pos];
  const std::string lit = std::string("'") + ch + "'";
  const typespec *ets = (at && at->Elem_typespec())
                            ? at->Elem_typespec()->Actual_typespec()
                            : nullptr;
  if (st == nullptr && ets == nullptr) return nullptr;
  if (st || ets->UhdmType() == UHDM_OBJECT_TYPE::uhdmbyte_typespec) {
    constant *c = s.MakeConstant();
    c->VpiValue("UINT:" + std::to_string((uint8_t)ch));
    c->VpiDecompile(lit);
    c->VpiSize(8);
    c->VpiConstType(vpiUIntConst);
    return c;
  }
  if (const enum_typespec *et = any_cast<const enum_typespec *>(ets)) {
    if (et->Enum_consts() == nullptr) return nullptr;
    for (const enum_const *ec : *et->Enum_consts())
      if (ec->VpiName() == lit) return charLiteralValue(s, ec, lit);
  }
  return nullptr;
}

expr *ExprEval::reduceExpr(const any *result, bool &invalidValue,
                           const any *inst, const any *pexpr, bool muteError) {
  if (!result) return nullptr;
  // Recursion guard: a self-referential binding (getValue -> reduceExpr ->
  // getValue on the same name) used to recurse until the stack was exhausted
  // (SIGSEGV on OpenTitan aes_sbox_dom).  Legitimate reductions never nest
  // this deep; give up with invalidValue instead of crashing.
  static thread_local int32_t reduceDepth = 0;
  struct DepthGuard {
    int32_t &d;
    explicit DepthGuard(int32_t &dd) : d(dd) { ++d; }
    ~DepthGuard() { --d; }
  } depthGuard(reduceDepth);
  static const size_t stackBudget = reduceStackBudget();
  static thread_local uintptr_t stackBase = 0;
  if (reduceDepth == 1) stackBase = stackHere();
  // The DECLARED range of a selected vector parameter (`localparam [5:15] p`,
  // `[15:5] q`): the part-select folds below index the folded value's bits
  // from the LSB, which is right only for `[N-1:0]`.  `lsbOf(i)` maps a
  // declared index to that LSB-based bit position.  Only a single-range
  // vector type is mapped; anything else keeps the `[N-1:0]` reading.
  struct DeclRange {
    int64_t right = 0;
    bool ascending = false;
    int64_t width = -1;  // -1: unknown (no declared range)
    int64_t lsbOf(int64_t i) const { return ascending ? right - i : i - right; }
  };
  auto declaredRange = [&](std::string_view name,
                           const any *from) -> DeclRange {
    DeclRange dr;
    if (name.empty()) return dr;
    // A FUNCTION LOCAL (or formal) is declared on the enclosing task_func,
    // which the typespec functor (module / package scope) does not see:
    // OpenTitan i3c_timing_pkg's tm_cycles_init keeps an 'n.1' fixed-point
    // count in `logic [TmCycW-1:-1] cnt` and returns `cnt[TmCycW-1:0]`, the
    // integer part -- folded here as the raw low bits (1 instead of 0).
    // Walk the select's parents to the task_func first (`pexpr` is null
    // while a function body is being evaluated; the select node itself
    // still hangs off its statement).
    any *tsobj = nullptr;
    for (const any *p = from ? from : pexpr; p && !tsobj; p = p->VpiParent()) {
      const task_func *tf = any_cast<const task_func *>(p);
      if (!tf) continue;
      if (tf->Variables()) {
        for (variables *v : *tf->Variables()) {
          if (v->VpiName() != name) continue;
          if (const ref_typespec *rt = v->Typespec())
            tsobj = (any *)rt->Actual_typespec();
          break;
        }
      }
      if (!tsobj && tf->Io_decls()) {
        for (io_decl *io : *tf->Io_decls()) {
          if (io->VpiName() != name) continue;
          if (const ref_typespec *rt = io->Typespec())
            tsobj = (any *)rt->Actual_typespec();
          break;
        }
      }
      break;
    }
    if (!tsobj && getTypespecFunctor)
      tsobj = getTypespecFunctor(name, inst, pexpr);
    // The parameter the select is bound to: the functor knows no VHDL
    // constant (`u : std_logic_vector(4 to 7)`).
    if (!tsobj) tsobj = (any *)boundParameterTypespec(from);
    if (!tsobj) return dr;
    VectorOfrange *rs = nullptr;
    if (const logic_typespec *lt = any_cast<const logic_typespec *>(tsobj)) {
      if (lt->Elem_typespec() == nullptr) rs = lt->Ranges();
    } else if (const bit_typespec *bt = any_cast<const bit_typespec *>(tsobj)) {
      rs = bt->Ranges();
    } else if (const int_typespec *it = any_cast<const int_typespec *>(tsobj)) {
      rs = it->Ranges();
    } else if (const array_typespec *at =
                   any_cast<const array_typespec *>(tsobj)) {
      // A one-dimensional array of single bits (VHDL `type t is array
      // (integer range <>) of bit`, constrained `t(-2 to 1)`): its value is
      // a vector, one bit per element.
      const typespec *ets = at->Elem_typespec()
                                ? at->Elem_typespec()->Actual_typespec()
                                : nullptr;
      const bool scalarBit =
          ets && ((any_cast<const bit_typespec *>(ets) &&
                   (((const bit_typespec *)ets)->Ranges() == nullptr ||
                    ((const bit_typespec *)ets)->Ranges()->empty())) ||
                  (any_cast<const logic_typespec *>(ets) &&
                   (((const logic_typespec *)ets)->Ranges() == nullptr ||
                    ((const logic_typespec *)ets)->Ranges()->empty())));
      if (scalarBit) rs = at->Ranges();
    }
    if (!rs || rs->size() != 1) return dr;
    bool iv = false;
    int64_t l = get_value(
        iv, reduceExpr((any *)rs->at(0)->Left_expr(), iv, inst, pexpr, true));
    bool iv1 = iv;  // each operand's own validity
    int64_t r = get_value(iv1, reduceExpr((any *)rs->at(0)->Right_expr(), iv1,
                                          inst, pexpr, true));
    iv = iv || iv1;
    if (iv) return dr;
    dr.right = r;
    dr.ascending = l < r;
    dr.width = (l > r ? l - r : r - l) + 1;
    return dr;
  };
  const uintptr_t here = stackHere();
  const uintptr_t stackUsed =
      stackBase > here ? stackBase - here : here - stackBase;
  if (reduceDepth > 1024 || stackUsed > stackBudget) {
    invalidValue = true;
    return nullptr;
  }
  Serializer &s = *result->GetSerializer();
  UHDM_OBJECT_TYPE objtype = result->UhdmType();
  if (objtype == UHDM_OBJECT_TYPE::uhdmoperation) {
    operation *op = (operation *)result;
    for (auto t : m_skipOperationTypes) {
      if (op->VpiOpType() == t) {
        return (expr *)result;
      }
    }
    bool constantOperands = true;
    if (VectorOfany *oprns = op->Operands()) {
      VectorOfany &operands = *oprns;
      for (auto oper : operands) {
        UHDM_OBJECT_TYPE optype = oper->UhdmType();
        if (optype == UHDM_OBJECT_TYPE::uhdmref_obj) {
          ref_obj *ref = (ref_obj *)oper;
          const std::string_view name = ref->VpiName();
          if (name == "default" && ref->VpiStructMember()) continue;
          if (getValue(name, inst, pexpr, muteError, result) == nullptr) {
            constantOperands = false;
            break;
          }
        } else if (optype == UHDM_OBJECT_TYPE::uhdmoperation) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmsys_func_call) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmfunc_call) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmbit_select) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmhier_path) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmvar_select) {
        } else if (optype == UHDM_OBJECT_TYPE::uhdmenum_var) {
        } else if (optype != UHDM_OBJECT_TYPE::uhdmconstant) {
          constantOperands = false;
          break;
        }
      }
      if (constantOperands) {
        int32_t optype = op->VpiOpType();
        switch (optype) {
          case vpiArithRShiftOp:
          case vpiRShiftOp: {
            if (operands.size() == 2) {
              expr *arg0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              if (arg0 && arg0->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                constant *c = (constant *)arg0;
                if (c->VpiSize() == -1) invalidValue = true;
              }
              // VHDL `srl` / `sll`: the width of the left operand, whatever
              // the value; folded only for a bit string of 0s and 1s.
              if (inVhdlUnit(op, inst)) {
                if (invalidValue) break;
                bool amtInvalid = false;
                expr *amt =
                    reduceExpr(operands[1], amtInvalid, inst, pexpr, muteError);
                const int64_t n = get_value(amtInvalid, amt);
                if (amtInvalid) break;
                result = vhdlLogicalShift(s, *this, op->VpiOpType(), arg0, n);
                break;
              }
              // Operand 0 wider than 64 bits: shift its bit string instead of
              // giving up (the shift amount itself is always small).
              if (!invalidValue) {
                bool amtInvalid = false;
                expr *arg1w =
                    reduceExpr(operands[1], amtInvalid, inst, pexpr, muteError);
                const uint64_t amt = get_uvalue(amtInvalid, arg1w);
                if (!amtInvalid) {
                  if (constant *wc =
                          wideShift(s, *this, vpiRShiftOp, arg0, amt)) {
                    result = wc;
                    break;
                  }
                }
              }
              int64_t val0 = get_value(invalidValue, arg0);
              int64_t val1 =
                  get_value(invalidValue, reduceExpr(operands[1], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) >> ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiLeOp:
          case vpiLtOp:
          case vpiGeOp:
          case vpiGtOp:
          case vpiNeqOp:
          case vpiEqOp: {
            if (operands.size() == 2) {
              result = reduceCompOp(op, invalidValue, inst, pexpr);
            }
            break;
          }
          case vpiPostIncOp:
          case vpiPostDecOp:
          case vpiPreDecOp:
          case vpiPreIncOp: {
            if (operands.size() == 1) {
              expr *reduc0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t val = get_value(invalidValueI, reduc0);
              if ((invalidValue == false) && (invalidValueI == false)) {
                if (op->VpiOpType() == vpiPostIncOp ||
                    op->VpiOpType() == vpiPreIncOp) {
                  val++;
                } else {
                  val--;
                }
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
                std::map<std::string, const typespec *> local_vars;
                setValueInInstance(operands[0]->VpiName(), operands[0], c,
                                   invalidValue, s, inst, op, local_vars, 0,
                                   muteError);
              } else {
                invalidValueD = false;
                long double val = get_double(invalidValueD, reduc0);
                if ((invalidValue == false) && (invalidValueD == false)) {
                  if (op->VpiOpType() == vpiPostIncOp ||
                      op->VpiOpType() == vpiPreIncOp) {
                    val++;
                  } else {
                    val--;
                  }
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                  std::map<std::string, const typespec *> local_vars;
                  setValueInInstance(operands[0]->VpiName(), operands[0], c,
                                     invalidValue, s, inst, op, local_vars, 0,
                                     muteError);
                }
              }
            }
            break;
          }
          case vpiArithLShiftOp:
          case vpiLShiftOp: {
            if (operands.size() == 2) {
              expr *arg0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              if (arg0 && arg0->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                constant *c = (constant *)arg0;
                if (c->VpiSize() == -1) invalidValue = true;
              }
              // VHDL `srl` / `sll`: the width of the left operand, whatever
              // the value; folded only for a bit string of 0s and 1s.
              if (op->VpiOpType() == vpiLShiftOp && inVhdlUnit(op, inst)) {
                if (invalidValue) break;
                bool amtInvalid = false;
                expr *amt =
                    reduceExpr(operands[1], amtInvalid, inst, pexpr, muteError);
                const int64_t n = get_value(amtInvalid, amt);
                if (amtInvalid) break;
                result = vhdlLogicalShift(s, *this, op->VpiOpType(), arg0, n);
                break;
              }
              int64_t val0 = get_value(invalidValue, arg0);
              int64_t val1 =
                  get_value(invalidValue, reduceExpr(operands[1], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) << ((uint64_t)val1);
              // A SIZED left operand (`1'b1 << W`) keeps its bits: the
              // result is sized to the operand plus the shift, which loses
              // nothing and truncates to the LRM value in any narrower
              // context (a left shift commutes with truncation).  64 bits
              // made `x | (p ? 1'b1 << 8 : 1'b0)` a 64-bit port actual.
              int32_t size = 64;
              if (arg0 && arg0->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                int32_t w0 = ((constant *)arg0)->VpiSize();
                if (w0 > 0 && w0 < 64 && val0 >= 0 && (val0 >> w0) == 0 &&
                    val1 >= 0 && val1 < 64 - w0)
                  size = w0 + (int32_t)val1;
              }
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(size);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiAddOp:
          case vpiPlusOp: {
            if (operands.size() == 2) {
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *expr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, expr0, expr1, isTime)) {
                result = t;
                break;
              }
              bool unsignedOperation = true;
              for (auto exp : {expr0, expr1}) {
                if (exp) {
                  if (exp->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                    constant *c = (constant *)exp;
                    if (c->VpiConstType() == vpiIntConst ||
                        c->VpiConstType() == vpiStringConst ||
                        c->VpiConstType() == vpiRealConst ||
                        c->VpiConstType() == vpiDecConst) {
                      unsignedOperation = false;
                    }
                  }
                }
              }
              // `12'shFFE + 1'sb1`: all operands signed, one a signed sized
              // literal, a signed sum.
              if ((signedLiteral(expr0) || signedLiteral(expr1)) &&
                  foldedOperandSigned(expr0) && foldedOperandSigned(expr1))
                unsignedOperation = false;
              bool invalidValueI = false;
              bool invalidValueD = false;
              if (unsignedOperation) {
                uint64_t val0 = get_uvalue(invalidValueI, expr0);
                bool invalidValueI1 =
                    invalidValueI;  // each operand's own validity
                uint64_t val1 = get_uvalue(invalidValueI1, expr1);
                invalidValueI = invalidValueI || invalidValueI1;
                if ((invalidValue == false) && (invalidValueI == false) &&
                    sizedUnsignedFoldOverflows(
                        expr0, expr1, (long double)val0 + (long double)val1)) {
                  // context-dependent: keep the operation (see the helper)
                } else if ((invalidValue == false) &&
                           (invalidValueI == false)) {
                  uint64_t val = val0 + val1;
                  constant *c = s.MakeConstant();
                  c->VpiValue("UINT:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize((expr0->VpiSize() > expr1->VpiSize())
                                 ? expr0->VpiSize()
                                 : expr1->VpiSize());
                  c->VpiConstType(vpiUIntConst);
                  result = c;
                }
              } else {
                int64_t val0 = get_value(invalidValueI, expr0);
                bool invalidValueI1 =
                    invalidValueI;  // each operand's own validity
                int64_t val1 = get_value(invalidValueI1, expr1);
                invalidValueI = invalidValueI || invalidValueI1;
                if ((invalidValue == false) && (invalidValueI == false)) {
                  signExtendSignedLiterals(expr0, val0, expr1, val1);
                  int64_t val = val0 + val1;
                  constant *c = s.MakeConstant();
                  c->VpiValue("INT:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize((expr0->VpiSize() > expr1->VpiSize())
                                 ? expr0->VpiSize()
                                 : expr1->VpiSize());
                  c->VpiConstType(vpiIntConst);
                  result = c;
                } else {
                  invalidValueD = false;
                  long double val0 = get_double(invalidValueD, expr0);
                  bool invalidValueD1 =
                      invalidValueD;  // each operand's own validity
                  long double val1 = get_double(invalidValueD1, expr1);
                  invalidValueD = invalidValueD || invalidValueD1;
                  if ((invalidValue == false) && (invalidValueD == false)) {
                    long double val = val0 + val1;
                    constant *c = s.MakeConstant();
                    c->VpiValue("REAL:" + std::to_string(val));
                    c->VpiDecompile(std::to_string(val));
                    c->VpiSize((expr0->VpiSize() > expr1->VpiSize())
                                   ? expr0->VpiSize()
                                   : expr1->VpiSize());
                    c->VpiConstType(vpiRealConst);
                    result = c;
                  }
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiBitOrOp: {
            if (operands.size() == 2) {
              // Operands WIDER than 64 bits first: get_value() refuses those
              // outright, so `320'h0007ffff_00000000 & {32{1'b1}}` (Caliptra's
              // CALIPTRA_SLAVE_ADDR_WIDTH macro) came back invalid, the
              // parameter fell back to the module DEFAULT, and every width and
              // generate condition derived from it was wrong.
              expr *wr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *wr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (invalidValue) break;
              if (constant *wc = wideBitop(s, *this, vpiBitOrOp, wr0, wr1)) {
                result = wc;
                break;
              }
              int64_t val0 = get_value(invalidValue, wr0);
              int64_t val1 = get_value(invalidValue, wr1);
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) | ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiBitAndOp: {
            if (operands.size() == 2) {
              // Operands WIDER than 64 bits first: get_value() refuses those
              // outright, so `320'h0007ffff_00000000 & {32{1'b1}}` (Caliptra's
              // CALIPTRA_SLAVE_ADDR_WIDTH macro) came back invalid, the
              // parameter fell back to the module DEFAULT, and every width and
              // generate condition derived from it was wrong.
              expr *wr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *wr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (invalidValue) break;
              if (constant *wc = wideBitop(s, *this, vpiBitAndOp, wr0, wr1)) {
                result = wc;
                break;
              }
              int64_t val0 = get_value(invalidValue, wr0);
              int64_t val1 = get_value(invalidValue, wr1);
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) & ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiBitXorOp: {
            if (operands.size() == 2) {
              // Bitwise XOR had NO case here at all, so Caliptra's
              // `CALIPTRA_SLAVE_ADDR_MASK = BASE ^ MASK` never folded and
              // every slave's address width fell back to a default.
              // Operands WIDER than 64 bits first: get_value() refuses those
              // outright, so `320'h0007ffff_00000000 & {32{1'b1}}` (Caliptra's
              // CALIPTRA_SLAVE_ADDR_WIDTH macro) came back invalid, the
              // parameter fell back to the module DEFAULT, and every width and
              // generate condition derived from it was wrong.
              expr *wr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *wr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (invalidValue) break;
              if (constant *wc = wideBitop(s, *this, vpiBitXorOp, wr0, wr1)) {
                result = wc;
                break;
              }
              int64_t val0 = get_value(invalidValue, wr0);
              int64_t val1 = get_value(invalidValue, wr1);
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) ^ ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiLogOrOp: {
            if (operands.size() == 2) {
              int64_t val0 =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              int64_t val1 =
                  get_value(invalidValue, reduceExpr(operands[1], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) || ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiLogAndOp: {
            if (operands.size() == 2) {
              int64_t val0 =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              int64_t val1 =
                  get_value(invalidValue, reduceExpr(operands[1], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t val = ((uint64_t)val0) && ((uint64_t)val1);
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiMinusOp: {
            if (operands.size() == 1) {
              bool invalidValueI = false;
              bool invalidValueD = false;
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, expr0, nullptr, isTime)) {
                result = t;
                break;
              }
              int64_t val0 = get_value(invalidValueI, expr0);
              // The fill '1 is all ones at the width of its context, which
              // get_value() reads as 1: negated, it is 1 at any width
              // (`y = -'1` is 8'h01 for an 8-bit y, not 8'hff).
              if (const constant *c0 = any_cast<const constant *>(expr0);
                  c0 && c0->VpiSize() == -1 && c0->VpiDecompile() == "'1")
                val0 = -1;
              if ((invalidValue == false) && (invalidValueI == false)) {
                int64_t val = -val0;
                uint64_t size = 64;
                if (expr0->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                  size = expr0->VpiSize();
                }
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(static_cast<int32_t>(size));
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double val0 = get_double(invalidValueD, expr0);
                if ((invalidValue == false) && (invalidValueD == false)) {
                  long double val = -val0;
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiSubOp: {
            if (operands.size() == 2) {
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *expr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, expr0, expr1, isTime)) {
                result = t;
                break;
              }
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t val0 = get_value(invalidValueI, expr0);
              bool invalidValueI1 =
                  invalidValueI;  // each operand's own validity
              int64_t val1 = get_value(invalidValueI1, expr1);
              invalidValueI = invalidValueI || invalidValueI1;
              if ((invalidValue == false) && (invalidValueI == false))
                signExtendSignedLiterals(expr0, val0, expr1, val1);
              if ((invalidValue == false) && (invalidValueI == false) &&
                  sizedUnsignedFoldOverflows(
                      expr0, expr1, (long double)val0 - (long double)val1)) {
                // context-dependent: keep the operation (see the helper)
              } else if ((invalidValue == false) && (invalidValueI == false)) {
                int64_t val = val0 - val1;
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double val0 = get_double(invalidValueD, expr0);
                bool invalidValueD1 =
                    invalidValueD;  // each operand's own validity
                long double val1 = get_double(invalidValueD1, expr1);
                invalidValueD = invalidValueD || invalidValueD1;
                if ((invalidValue == false) && (invalidValueD == false)) {
                  long double val = val0 - val1;
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiMultOp: {
            if (operands.size() == 2) {
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *expr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, expr0, expr1, isTime)) {
                result = t;
                break;
              }
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t val0 = get_value(invalidValueI, expr0);
              bool invalidValueI1 =
                  invalidValueI;  // each operand's own validity
              int64_t val1 = get_value(invalidValueI1, expr1);
              invalidValueI = invalidValueI || invalidValueI1;
              if ((invalidValue == false) && (invalidValueI == false))
                signExtendSignedLiterals(expr0, val0, expr1, val1);
              if ((invalidValue == false) && (invalidValueI == false) &&
                  sizedUnsignedFoldOverflows(
                      expr0, expr1, (long double)val0 * (long double)val1)) {
                // context-dependent: keep the operation (see the helper)
              } else if ((invalidValue == false) && (invalidValueI == false)) {
                int64_t val = val0 * val1;
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double val0 = get_double(invalidValueD, expr0);
                bool invalidValueD1 =
                    invalidValueD;  // each operand's own validity
                long double val1 = get_double(invalidValueD1, expr1);
                invalidValueD = invalidValueD || invalidValueD1;
                if ((invalidValue == false) && (invalidValueD == false)) {
                  long double val = val0 * val1;
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiBitNegOp: {
            if (operands.size() == 1) {
              expr *operand =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              if (operand) {
                uint64_t val = (uint64_t)get_value(invalidValue, operand);
                if (invalidValue) break;
                uint64_t size = 64;
                if (operand->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
                  constant *c = (constant *)operand;
                  size = c->VpiSize();
                  if (const ref_typespec *rt = c->Typespec()) {
                    if (const typespec *tps = rt->Actual_typespec()) {
                      size = ExprEval::size(tps, invalidValue, inst, pexpr,
                                            true, muteError);
                    }
                  }
                  if (size == 1) {
                    val = !val;
                  } else {
                    uint64_t mask = NumUtils::getMask(size);
                    val = ~val;
                    val = val & mask;
                  }
                } else {
                  val = ~val;
                }

                constant *c = s.MakeConstant();
                c->VpiValue("UINT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(static_cast<int32_t>(size));
                c->VpiConstType(vpiUIntConst);
                result = c;
              }
            }
            break;
          }
          case vpiNotOp: {
            if (operands.size() == 1) {
              uint64_t val = !((uint64_t)get_value(
                  invalidValue, reduceExpr(operands[0], invalidValue, inst,
                                           pexpr, muteError)));
              if (invalidValue) break;
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val));
              c->VpiDecompile(std::to_string(val));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiInsideOp: {
            if (operands.size() > 1) {
              int64_t val =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              for (uint32_t i = 1; i < operands.size(); i++) {
                int64_t oval = get_value(
                    invalidValue, reduceExpr(operands[i], invalidValue, inst,
                                             pexpr, muteError));
                if (invalidValue) break;
                if (oval == val) {
                  constant *c = s.MakeConstant();
                  c->VpiValue("UINT:1");
                  c->VpiDecompile(std::to_string(1));
                  c->VpiSize(1);
                  c->VpiConstType(vpiUIntConst);
                  result = c;
                  break;
                }
              }
            }
            break;
          }
          case vpiUnaryAndOp: {
            if (operands.size() == 1) {
              constant *cst = (constant *)(reduceExpr(operands[0], invalidValue,
                                                      inst, pexpr, muteError));
              uint64_t val = get_value(invalidValue, cst);
              if (invalidValue) break;
              uint64_t res = val & 1;
              for (int32_t i = 1; i < cst->VpiSize(); i++) {
                res = res & ((val & (1ULL << i)) >> i);
              }
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiUnaryNandOp: {
            if (operands.size() == 1) {
              // The AND runs over the operand's own bits, as vpiUnaryAndOp
              // does: over a fixed 32 it read the zero bits above an 8-bit
              // operand, so ~&8'hff folded to 1.
              constant *cst = any_cast<constant *>(reduceExpr(
                  operands[0], invalidValue, inst, pexpr, muteError));
              uint64_t val = get_value(invalidValue, cst);
              if (invalidValue) break;
              const int32_t size = cst->VpiSize();
              if (size <= 0 || size > 64) {
                invalidValue = true;
                break;
              }
              uint64_t res = val & 1;
              for (int32_t i = 1; i < size; i++) {
                res = res & ((val & (1ULL << i)) >> i);
              }
              res = !res;
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiUnaryOrOp: {
            if (operands.size() == 1) {
              uint64_t val =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t res = val & 1;
              for (uint32_t i = 1; i < 32; i++) {
                res = res | ((val & (1ULL << i)) >> i);
              }
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiUnaryNorOp: {
            if (operands.size() == 1) {
              uint64_t val =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t res = val & 1;
              for (uint32_t i = 1; i < 64; i++) {
                res = res | ((val & (1ULL << i)) >> i);
              }
              res = !res;
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiUnaryXorOp: {
            if (operands.size() == 1) {
              uint64_t val =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t res = val & 1;
              for (uint32_t i = 1; i < 64; i++) {
                res = res ^ ((val & (1ULL << i)) >> i);
              }
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiUnaryXNorOp: {
            if (operands.size() == 1) {
              uint64_t val =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              uint64_t res = val & 1;
              for (uint32_t i = 1; i < 64; i++) {
                res = res ^ ((val & (1ULL << i)) >> i);
              }
              res = !res;
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(res));
              c->VpiDecompile(std::to_string(res));
              c->VpiSize(1);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiModOp: {
            if (operands.size() == 2) {
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *expr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, expr0, expr1, isTime)) {
                result = t;
                break;
              }
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t val0 = get_value(invalidValueI, expr0);
              bool invalidValueI1 =
                  invalidValueI;  // each operand's own validity
              int64_t val1 = get_value(invalidValueI1, expr1);
              invalidValueI = invalidValueI || invalidValueI1;
              int64_t val = 0;
              if (val1 && (invalidValue == false) && (invalidValueI == false)) {
                val = wrapSMod(val0, val1);
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double val0 = get_double(invalidValueD, expr0);
                bool invalidValueD1 =
                    invalidValueD;  // each operand's own validity
                long double val1 = get_double(invalidValueD1, expr1);
                invalidValueD = invalidValueD || invalidValueD1;
                if (val1 && (invalidValue == false) &&
                    (invalidValueD == false)) {
                  long double val = 0;
                  val = std::fmod(val0, val1);
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
                if ((val1 == 0) && (invalidValue == false) &&
                    (invalidValueD == false)) {
                  // Divide by 0
                  std::string fullPath;
                  if (const gen_scope_array *in =
                          any_cast<const gen_scope_array *>(inst)) {
                    fullPath = in->VpiFullName();
                  } else if (inst &&
                             inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
                    fullPath = inst->VpiName();
                  } else if (const scope *spe = any_cast<const scope *>(inst)) {
                    fullPath = spe->VpiFullName();
                  }
                  if (muteError == false && m_muteError == false)
                    s.GetErrorHandler()(ErrorType::UHDM_DIVIDE_BY_ZERO,
                                        fullPath, expr1, nullptr);
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiPowerOp: {
            if (operands.size() == 2) {
              expr *expr0 =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              expr *expr1 =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t val0 = get_value(invalidValueI, expr0);
              bool invalidValueI1 =
                  invalidValueI;  // each operand's own validity
              int64_t val1 = get_value(invalidValueI1, expr1);
              invalidValueI = invalidValueI || invalidValueI1;
              int64_t val = 0;
              if ((invalidValue == false) && (invalidValueI == false)) {
                val = static_cast<int64_t>(std::pow<int64_t>(val0, val1));
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double val0 = get_double(invalidValueD, expr0);
                bool invalidValueD1 =
                    invalidValueD;  // each operand's own validity
                long double val1 = get_double(invalidValueD1, expr1);
                invalidValueD = invalidValueD || invalidValueD1;
                if ((invalidValue == false) && (invalidValueD == false)) {
                  long double val = 0;
                  val = pow(val0, val1);
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
            }
            break;
          }
          case vpiDivOp: {
            if (operands.size() == 2) {
              bool divideByZero = true;
              expr *div_expr =
                  reduceExpr(operands[1], invalidValue, inst, pexpr, muteError);
              expr *num_expr =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              if (bool isTime = false;
                  expr *t = foldTimeOp(*this, op, num_expr, div_expr, isTime)) {
                result = t;
                break;
              }
              bool invalidValueI = false;
              bool invalidValueD = false;
              int64_t divisor = get_value(invalidValueI, div_expr);
              bool invalidValueI1 =
                  invalidValueI;  // each operand's own validity
              int64_t num = get_value(invalidValueI1, num_expr);
              invalidValueI = invalidValueI || invalidValueI1;
              if (divisor && (invalidValue == false) &&
                  (invalidValueI == false)) {
                divideByZero = false;
                int64_t val = wrapSDiv(num, divisor);
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(val));
                c->VpiDecompile(std::to_string(val));
                c->VpiSize(64);
                c->VpiConstType(vpiIntConst);
                result = c;
              } else {
                invalidValueD = false;
                long double divisor = get_double(invalidValueD, div_expr);
                bool invalidValueD1 =
                    invalidValueD;  // each operand's own validity
                long double num = get_double(invalidValueD1, num_expr);
                invalidValueD = invalidValueD || invalidValueD1;
                if (divisor && (invalidValue == false) &&
                    (invalidValueD == false)) {
                  divideByZero = false;
                  long double val = num / divisor;
                  constant *c = s.MakeConstant();
                  c->VpiValue("REAL:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiRealConst);
                  result = c;
                }
                if (divisor) {
                  divideByZero = false;
                }
              }
              if (invalidValueI && invalidValueD) invalidValue = true;
              if (divideByZero && (!invalidValue)) {
                // Divide by 0
                std::string fullPath;
                if (const gen_scope_array *in =
                        any_cast<const gen_scope_array *>(inst)) {
                  fullPath = in->VpiFullName();
                } else if (inst &&
                           inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
                  fullPath = inst->VpiName();
                } else if (const scope *spe = any_cast<const scope *>(inst)) {
                  fullPath = spe->VpiFullName();
                }
                if (muteError == false && m_muteError == false)
                  s.GetErrorHandler()(ErrorType::UHDM_DIVIDE_BY_ZERO, fullPath,
                                      div_expr, nullptr);
              }
            }
            break;
          }
          case vpiConditionOp: {
            if (operands.size() == 3) {
              bool localInvalidValue = false;
              expr *cond =
                  reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
              int64_t condVal = get_value(invalidValue, cond);
              if (invalidValue) break;
              int64_t val = 0;
              expr *the_val = nullptr;
              if (condVal) {
                the_val = reduceExpr(operands[1], localInvalidValue, inst,
                                     pexpr, muteError);
              } else {
                the_val = reduceExpr(operands[2], localInvalidValue, inst,
                                     pexpr, muteError);
              }
              // An UNBASED UNSIZED fill literal (`'1`, `'0`, `'x`, `'z` —
              // VpiSize() == -1) must keep its fill identity: collapsing it
              // through get_value() yields INT:1, so a context-determined
              // `wide = cond ? … : '1` came out as the VALUE 1 instead of
              // all-ones (CVA6 cva6_ptw `req_port_o.data_be = CVA6Cfg.
              // IS_XLEN32 ? be_gen_32(…) : '1` → 8'h01 instead of 8'hff).
              // Hand the literal back unchanged and let the consumer
              // replicate it to the target width.
              bool the_val_is_fill = false;
              // A SIZED constant arm keeps its own width: `(OPT_MPY > 0) ?
              // 1'b1 : 1'b0` is one bit, and inside a concatenation
              // (`{1'b1, (OPT_MPY > 0) ? 1'b1 : 1'b0, ...}`, ZipCPU's
              // w_cpu_info) re-making it as a 64-bit integer shifted every
              // operand to its left out of the result.
              bool the_val_is_sized_const = false;
              if (the_val && the_val->UhdmType() == uhdmconstant) {
                the_val_is_fill = (((constant *)the_val)->VpiSize() == -1);
                the_val_is_sized_const = (((constant *)the_val)->VpiSize() > 0);
              }
              if (localInvalidValue == false && !the_val_is_fill &&
                  !the_val_is_sized_const) {
                val = get_value(localInvalidValue, the_val);
                if (localInvalidValue == false) {
                  constant *c = s.MakeConstant();
                  c->VpiValue("INT:" + std::to_string(val));
                  c->VpiDecompile(std::to_string(val));
                  c->VpiSize(64);
                  c->VpiConstType(vpiIntConst);
                  result = c;
                } else {
                  result = the_val;
                }
              } else {
                result = the_val;
              }
            }
            break;
          }
          case vpiMultiConcatOp: {
            if (operands.size() == 2) {
              int64_t n =
                  get_value(invalidValue, reduceExpr(operands[0], invalidValue,
                                                     inst, pexpr, muteError));
              if (invalidValue) break;
              // A replication count is an ordinary design parameter and can
              // legitimately be large: T-Head's OpenC910 masks 1024 PLIC
              // interrupts with `{{(INT_NUM-1){1'b1}}, 1'b0}`, so the count is
              // 1023.  Clamping it produced a SHORTER constant than the source
              // asks for, and every consumer then zero-extends that to the
              // expected width -- wrong hardware, with no diagnostic at all
              // (the OpenC910 mask came back 1001 bits instead of 1024, so the
              // top 23 bits of each hart's interrupt-enable were forced to 0).
              //
              // Keep a sanity bound, because a count that failed to resolve can
              // arrive as a huge or negative value and must not be turned into
              // a multi-gigabyte string -- but FAIL the reduction instead of
              // silently truncating it, so the caller falls back to its own
              // evaluation rather than being handed a wrong answer.
              static constexpr int64_t kMaxReplicationCount = 1 << 20;
              if (n < 0 || n > kMaxReplicationCount) {
                invalidValue = true;
                break;
              }
              expr *cv = (expr *)(operands[1]);
              if (cv->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant) {
                cv = reduceExpr(cv, invalidValue, inst, pexpr, muteError);
                if (cv->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant) {
                  break;
                }
                cv = shiftAtLeftWidth(s, *this, operands[1], cv, inst, pexpr,
                                      muteError);
              }
              constant *c = s.MakeConstant();
              int64_t width = cv->VpiSize();
              int32_t consttype = ((constant *)cv)->VpiConstType();
              c->VpiConstType(consttype);
              if (consttype == vpiBinaryConst) {
                std::string_view val = cv->VpiValue();
                val.remove_prefix(std::string_view("BIN:").length());
                std::string value;
                if (width > (int32_t)val.size()) {
                  value.append(width - val.size(), '0');
                }
                value += val;
                std::string res;
                for (uint32_t i = 0; i < n; i++) {
                  res += value;
                }
                c->VpiValue("BIN:" + res);
                c->VpiDecompile(res);
              } else if (consttype == vpiHexConst) {
                std::string_view val = cv->VpiValue();
                val.remove_prefix(std::string_view("HEX:").length());
                std::string res;
                for (uint32_t i = 0; i < n; i++) {
                  res += val;
                }
                c->VpiValue("HEX:" + res);
                c->VpiDecompile(res);
              } else if (consttype == vpiOctConst) {
                std::string_view val = cv->VpiValue();
                val.remove_prefix(std::string_view("OCT:").length());
                std::string res;
                for (uint32_t i = 0; i < n; i++) {
                  res += val;
                }
                c->VpiValue("OCT:" + res);
                c->VpiDecompile(res);
              } else if (consttype == vpiStringConst) {
                std::string_view val = cv->VpiValue();
                val.remove_prefix(std::string_view("STRING:").length());
                std::string res;
                for (uint32_t i = 0; i < n; i++) {
                  res += val;
                }
                c->VpiValue("STRING:" + res);
                c->VpiDecompile(res);
              } else {
                uint64_t val = get_value(invalidValue, cv);
                if (invalidValue) break;
                uint64_t res = 0;
                for (uint32_t i = 0; i < n; i++) {
                  res |= val << (i * width);
                }
                c->VpiValue("UINT:" + std::to_string(res));
                c->VpiDecompile(std::to_string(res));
                c->VpiConstType(vpiUIntConst);
              }
              c->VpiSize(static_cast<int32_t>(n * width));
              // Word size
              if (width) {
                int_typespec *ts = s.MakeInt_typespec();
                ts->VpiValue("UINT:" + std::to_string(width));
                ref_typespec *rt = s.MakeRef_typespec();
                rt->Actual_typespec(ts);
                rt->VpiParent(c);
                c->Typespec(rt);
              }
              result = c;
            }
            break;
          }
          case vpiConcatOp: {
            constant *c1 = s.MakeConstant();
            std::string cval;
            int32_t csize = 0;
            bool stringVal = false;
            std::vector<std::pair<size_t, bool>> segs;
            // A packed-array-typed concat (`logic [N-1:0][W-1:0] P = {eN, ...,
            // e0}`) whose operands are unfolded arithmetic (`{Width{1'b1}} -
            // ResetValue`) reduces each element to a DEFAULT-width 64-bit int.
            // The vpiIntConst / vpiUIntConst cases below then hit the
            // `size == 64` guard and abort the whole fold (c1 = nullptr), so
            // the concat is never folded and the parameter value is wrong
            // (OpenTitan prim_count's ResetValues).  Derive the true
            // per-operand element width from the concat's OWN typespec (total
            // width / operand count) so those 64-bit operands are truncated to
            // W bits instead.
            int64_t concatElemW = 0;
            if (const ref_typespec *ort = op->Typespec()) {
              if (const typespec *ots = ort->Actual_typespec()) {
                bool ivw = false;
                int64_t totW = size(ots, ivw, inst, pexpr, true, muteError);
                if (!ivw && totW > 0 && !operands.empty() &&
                    (totW % (int64_t)operands.size() == 0))
                  concatElemW = totW / (int64_t)operands.size();
              }
            }
            for (uint32_t i = 0; i < operands.size(); i++) {
              any *oper = operands[i];
              UHDM_OBJECT_TYPE optype = oper->UhdmType();
              int32_t operType = 0;
              if (optype == UHDM_OBJECT_TYPE::uhdmoperation) {
                operation *o = (operation *)oper;
                operType = o->VpiOpType();
              }
              if ((optype != UHDM_OBJECT_TYPE::uhdmconstant) &&
                  (operType != vpiConcatOp) &&
                  (operType != vpiMultiAssignmentPatternOp) &&
                  (operType != vpiAssignmentPatternOp)) {
                if (expr *tmp = reduceExpr(oper, invalidValue, inst, pexpr,
                                           muteError)) {
                  oper = shiftAtLeftWidth(s, *this, operands[i], tmp, inst,
                                          pexpr, muteError);
                }
                optype = oper->UhdmType();
              }
              if (optype == UHDM_OBJECT_TYPE::uhdmconstant) {
                constant *c2 = (constant *)oper;
                std::string_view sv = c2->VpiValue();
                int32_t size = c2->VpiSize();
                csize += size;
                int32_t type = c2->VpiConstType();
                // Where this operand starts in `cval`, and whether it is a
                // string.
                const size_t segStart = cval.size();
                switch (type) {
                  case vpiBinaryConst: {
                    sv.remove_prefix(std::string_view("BIN:").length());
                    std::string value;
                    if (size > (int32_t)sv.size()) {
                      // IEEE 1800-2017 5.7.1: a literal whose leftmost digit
                      // is x / z / ? is extended with that digit --
                      // `{64'b????????????????}` means EVERY address, and
                      // zero-extended it matched only the low 64 KiB
                      // (black-parrot bp_sacc_vdp's register decode).
                      char pad = '0';
                      if (!sv.empty() &&
                          (sv[0] == 'x' || sv[0] == 'X' || sv[0] == 'z' ||
                           sv[0] == 'Z' || sv[0] == '?'))
                        pad = sv[0];
                      value.append(size - sv.size(), pad);
                    }
                    if (op->VpiReordered()) {
                      value.append(sv.rbegin(), sv.rend());
                    } else {
                      value.append(sv.begin(), sv.end());
                    }
                    cval += value;
                    break;
                  }
                  case vpiDecConst: {
                    sv.remove_prefix(std::string_view("DEC:").length());
                    int64_t iv = 0;
                    if (NumUtils::parseInt64(sv, &iv) == nullptr) {
                      iv = 0;
                    }
                    std::string bin = NumUtils::toBinary(size, iv);
                    if (op->VpiReordered()) {
                      std::reverse(bin.begin(), bin.end());
                    }
                    cval += bin;
                    break;
                  }
                  case vpiHexConst: {
                    sv.remove_prefix(std::string_view("HEX:").length());
                    std::string tmp = NumUtils::hexToBin(sv);
                    std::string value;
                    if (size > (int32_t)tmp.size()) {
                      char pad = '0';
                      if (!tmp.empty() &&
                          (tmp[0] == 'x' || tmp[0] == 'z' || tmp[0] == '?'))
                        pad = tmp[0];
                      value.append(size - tmp.size(), pad);
                    } else if (size < (int32_t)tmp.size()) {
                      tmp.erase(0, (int32_t)tmp.size() - size);
                    }
                    if (op->VpiReordered()) {
                      std::reverse(tmp.begin(), tmp.end());
                    }
                    value += tmp;
                    cval += value;
                    break;
                  }
                  case vpiOctConst: {
                    sv.remove_prefix(std::string_view("OCT:").length());
                    int64_t iv = 0;
                    if (NumUtils::parseOctal(sv, &iv) == nullptr) {
                      iv = 0;
                    }
                    std::string bin = NumUtils::toBinary(size, iv);
                    if (op->VpiReordered()) {
                      std::reverse(bin.begin(), bin.end());
                    }
                    cval += bin;
                    break;
                  }
                  case vpiIntConst: {
                    // A default-width 64-bit operand whose real element width
                    // is known from the concat typespec is truncated to that
                    // width instead of aborting the fold.
                    int32_t useSize = size;
                    if (size == 64 && operands.size() != 1 && concatElemW > 0 &&
                        concatElemW < 64) {
                      useSize = (int32_t)concatElemW;
                      csize += useSize - size;
                    }
                    if (operands.size() == 1 || (useSize != 64)) {
                      sv.remove_prefix(std::string_view("INT:").length());
                      int64_t iv = 0;
                      if (NumUtils::parseInt64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(useSize, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else {
                      c1 = nullptr;
                    }
                    break;
                  }
                  case vpiUIntConst: {
                    int32_t useSize = size;
                    if (size == 64 && operands.size() != 1 && concatElemW > 0 &&
                        concatElemW < 64) {
                      useSize = (int32_t)concatElemW;
                      csize += useSize - size;
                    }
                    if (operands.size() == 1 || (useSize != 64)) {
                      sv.remove_prefix(std::string_view("UINT:").length());
                      uint64_t iv = 0;
                      if (NumUtils::parseUint64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(useSize, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else {
                      c1 = nullptr;
                    }
                    break;
                  }
                  case vpiStringConst: {
                    sv.remove_prefix(std::string_view("STRING:").length());
                    cval += sv;
                    stringVal = true;
                    break;
                  }
                  default: {
                    if (sv.find("UINT:") == 0) {
                      sv.remove_prefix(std::string_view("UINT:").length());
                      uint64_t iv = 0;
                      if (NumUtils::parseUint64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(size, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else if (sv.find("HEX:") == 0) {
                      // A constant with an unset VpiConstType can still
                      // carry a typed value string (enum_const values are
                      // stored as HEX:); parse by prefix instead of
                      // misreading it through the IINT: fallback below,
                      // which would fold the operand to 0.
                      sv.remove_prefix(std::string_view("HEX:").length());
                      std::string tmp = NumUtils::hexToBin(sv);
                      std::string value;
                      if (size > (int32_t)tmp.size()) {
                        value.append(size - tmp.size(), '0');
                      } else if (size < (int32_t)tmp.size()) {
                        tmp.erase(0, (int32_t)tmp.size() - size);
                      }
                      if (op->VpiReordered()) {
                        std::reverse(tmp.begin(), tmp.end());
                      }
                      value += tmp;
                      cval += value;
                    } else if (sv.find("BIN:") == 0) {
                      sv.remove_prefix(std::string_view("BIN:").length());
                      std::string value;
                      if (size > (int32_t)sv.size()) {
                        value.append(size - sv.size(), '0');
                      }
                      if (op->VpiReordered()) {
                        value.append(sv.rbegin(), sv.rend());
                      } else {
                        value.append(sv.begin(), sv.end());
                      }
                      cval += value;
                    } else if (sv.find("DEC:") == 0) {
                      sv.remove_prefix(std::string_view("DEC:").length());
                      int64_t iv = 0;
                      if (NumUtils::parseInt64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(size, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else if (sv.find("OCT:") == 0) {
                      sv.remove_prefix(std::string_view("OCT:").length());
                      int64_t iv = 0;
                      if (NumUtils::parseOctal(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(size, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else if (sv.find("INT:") == 0) {
                      // Signed-int constant value string.  Without this the
                      // IINT: fallback below strips 5 chars from "INT:<v>" and
                      // mis-parses the value to 0 — folding a concat operand
                      // such as `{Width{1'b1}} - ResetValue` (INT:3) to 0 and
                      // corrupting the whole concatenation (prim_count).
                      sv.remove_prefix(std::string_view("INT:").length());
                      int64_t iv = 0;
                      if (NumUtils::parseInt64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(size, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    } else {
                      sv.remove_prefix(std::string_view("IINT:").length());
                      int64_t iv = 0;
                      if (NumUtils::parseInt64(sv, &iv) == nullptr) {
                        iv = 0;
                      }
                      std::string bin = NumUtils::toBinary(size, iv);
                      if (op->VpiReordered()) {
                        std::reverse(bin.begin(), bin.end());
                      }
                      cval += bin;
                    }
                    break;
                  }
                }
                segs.emplace_back(segStart, type == vpiStringConst);
              } else {
                c1 = nullptr;
                break;
              }
            }
            if (c1) {
              // A string concatenated with other values (VHDL `SOH & "ab"`,
              // Surelog #4804): each 8 bits of a non-string operand are one
              // character, not eight '0' / '1' characters.  An operand whose
              // bits are not whole characters, or not all 0 / 1, or NUL,
              // does not fold.
              if (stringVal && !op->VpiReordered()) {
                std::string str;
                for (size_t g = 0; g < segs.size() && c1; g++) {
                  const size_t from = segs[g].first;
                  const size_t to =
                      g + 1 < segs.size() ? segs[g + 1].first : cval.size();
                  std::string_view seg(cval.data() + from, to - from);
                  if (segs[g].second) {
                    str += seg;
                    continue;
                  }
                  if (seg.size() % 8 != 0 ||
                      seg.find_first_not_of("01") != std::string_view::npos) {
                    c1 = nullptr;
                    break;
                  }
                  for (size_t b = 0; b < seg.size() && c1; b += 8) {
                    const int ch =
                        std::stoi(std::string(seg.substr(b, 8)), nullptr, 2);
                    // NUL: a string value does not hold it.
                    if (ch == 0) c1 = nullptr;
                    str += (char)ch;
                  }
                }
                if (c1 == nullptr) break;
                cval = str;
              }
              if (stringVal) {
                c1->VpiValue("STRING:" + cval);
                c1->VpiSize(static_cast<int32_t>(cval.size() * 8));
                c1->VpiConstType(vpiStringConst);
              } else {
                if (op->VpiReordered()) {
                  std::reverse(cval.begin(), cval.end());
                }
                if (cval.size() > UHDM_MAX_BIT_WIDTH) {
                  std::string fullPath;
                  if (const gen_scope_array *in =
                          any_cast<const gen_scope_array *>(inst)) {
                    fullPath = in->VpiFullName();
                  } else if (inst &&
                             inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
                    fullPath = inst->VpiName();
                  } else if (const scope *spe = any_cast<const scope *>(inst)) {
                    fullPath = spe->VpiFullName();
                  }
                  if (muteError == false && m_muteError == false)
                    s.GetErrorHandler()(
                        ErrorType::UHDM_INTERNAL_ERROR_OUT_OF_BOUND, fullPath,
                        op, nullptr);
                  cval = "0";
                }
                c1->VpiValue("BIN:" + cval);
                c1->VpiSize(csize);
                c1->VpiConstType(vpiBinaryConst);
              }
              result = c1;
            }
            break;
          }
          case vpiCastOp: {
            // The parameter a name in the operand refers to, for the
            // operand's signedness: the reference is not bound when
            // Surelog reduces against its placeholder instance.
            const ParamResolver resolveParam =
                [&](std::string_view name) -> const param_assign * {
              if (const param_assign *pa = scopeParamAssign(name, inst))
                return pa;
              if (getObjectFunctor == nullptr) return nullptr;
              return any_cast<const param_assign *>(
                  getObjectFunctor(name, inst, pexpr));
            };
            // A literal operand with x / z / ? digits has no numeric value;
            // reduceExpr() would hand back a number with those digits as 0.
            // Keep its binary image for the size-cast branch below.
            std::string castWildcardImg;
            wildcardBinaryImage(any_cast<const constant *>(operands[0]),
                                castWildcardImg);
            expr *oper =
                reduceExpr(operands[0], invalidValue, inst, pexpr, muteError);
            // A size/type cast of a STRUCT assignment pattern — directly or
            // through a parameter holding one (OpenTitan lc_ctrl:
            // `localparam lc_hw_rev_t HwRev = '{silicon_creator_id: ...};
            // prim_const #(.ConstVal(HwRevWidth'(HwRev)))`): the pattern does
            // not reduce to a single value, get_value() failed and the cast
            // was left unfolded, so every downstream `if (ConstVal[i])`
            // generate picked the else branch and the hardware revision read
            // as 0.  Fold the pattern against its typespec first.
            {
              const operation *pop = any_cast<const operation *>(oper);
              if (pop && (pop->VpiOpType() == vpiAssignmentPatternOp ||
                          pop->VpiOpType() == vpiMultiAssignmentPatternOp)) {
                const typespec *pts = nullptr;
                if (pop->Typespec()) pts = pop->Typespec()->Actual_typespec();
                if (pts == nullptr) {
                  if (const ref_obj *ro =
                          any_cast<const ref_obj *>(operands[0])) {
                    if (const parameter *pp =
                            any_cast<const parameter *>(ro->Actual_group())) {
                      if (pp->Typespec())
                        pts = pp->Typespec()->Actual_typespec();
                    }
                  }
                }
                if (pts != nullptr) {
                  if (constant *fc = foldPatternToConstant(
                          pop, pts, this, s, inst, pexpr, muteError)) {
                    oper = fc;
                    invalidValue = false;
                  }
                }
              }
            }
            uint64_t val0 = get_value(invalidValue, oper);
            if (invalidValue) {
              if (castWildcardImg.empty()) break;
              invalidValue = false;  // the wildcard image is folded below
            }
            const typespec *tps = nullptr;
            if (const ref_typespec *rt = op->Typespec()) {
              tps = rt->Actual_typespec();
              // A cast to a TYPE PARAMETER (`sid_t'(NumPorts - 1)` under
              // `parameter type sid_t = logic`) is compiled once, on the
              // definition, so the typespec attached here is the parameter's
              // DEFAULT.  Reduced for an instance that binds the parameter to
              // a 3-bit type, that default truncated the value to ONE bit --
              // and a folded constant leaves a reader nothing to recover
              // (CVA6 HPDcache: every store / prefetch request carried memory
              // id 0 / 1 instead of NumPorts-1 / NumPorts).  The elaborated
              // instance carries the binding on its own type_parameter of
              // that name; the name is on the ref_typespec (stamped by the
              // compiler) or is the default typespec's parent parameter.
              std::string_view tpname = rt->VpiName();
              if (tpname.empty() && tps != nullptr) {
                if (const type_parameter *dtp =
                        any_cast<const type_parameter *>(tps->VpiParent()))
                  tpname = dtp->VpiName();
              }
              if (!tpname.empty()) {
                const any *scopeInst = inst;
                bool boundFound = false;
                for (int depth = 0; scopeInst && depth < 16; depth++) {
                  const typespec *bound = nullptr;
                  if (const scope *sc = any_cast<const scope *>(scopeInst)) {
                    if (sc->Parameters()) {
                      for (any *p : *sc->Parameters()) {
                        if (p->UhdmType() !=
                            UHDM_OBJECT_TYPE::uhdmtype_parameter)
                          continue;
                        if (p->VpiName() != tpname) continue;
                        if (const ref_typespec *brt =
                                ((type_parameter *)p)->Typespec())
                          bound = brt->Actual_typespec();
                        break;
                      }
                    }
                  }
                  if (bound != nullptr) {
                    tps = bound;
                    boundFound = true;
                    break;
                  }
                  scopeInst = scopeInst->VpiParent();
                }
                // Surelog reduces against a PLACEHOLDER instance that carries
                // only param_assigns; its typespec functor knows the real
                // instance's type-parameter bindings.
                if (!boundFound && getTypespecFunctor) {
                  if (const typespec *bound = any_cast<const typespec *>(
                          getTypespecFunctor(tpname, inst, pexpr)))
                    tps = bound;
                }
              }
            }
            if (tps == nullptr) break;
            UHDM_OBJECT_TYPE ttps = tps->UhdmType();
            if (ttps == UHDM_OBJECT_TYPE::uhdmint_typespec) {
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string((int32_t)val0));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmlong_int_typespec) {
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string((int64_t)val0));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmbit_typespec &&
                       (((const bit_typespec *)tps)->VpiVector() ||
                        (((const bit_typespec *)tps)->Ranges() &&
                         !((const bit_typespec *)tps)->Ranges()->empty()))) {
              // A conversion to an array of bits (VHDL `bit_vector(f)`,
              // Surelog #4794) keeps the operand's bits: a constant of a
              // known size stays that constant; anything else is not
              // folded here -- a one-bit image dropped all but the low bit.
              const bit_typespec *btps = (const bit_typespec *)tps;
              if (btps->Ranges() && !btps->Ranges()->empty()) {
                // A constrained array of bits (`bit [3:0]'(x)`): x at that
                // width.
                bool sizeInvalid = false;
                uint64_t w =
                    size(tps, sizeInvalid, inst, pexpr, true, muteError);
                if (sizeInvalid || w == 0 || w > 64) break;
                std::string bits;
                for (uint64_t i = w; i-- > 0;)
                  bits += ((val0 >> i) & 1) ? '1' : '0';
                constant *c = s.MakeConstant();
                c->VpiValue("BIN:" + bits);
                c->VpiDecompile(bits);
                c->VpiSize(static_cast<int32_t>(w));
                c->VpiConstType(vpiBinaryConst);
                result = c;
                break;
              }
              const constant *oc = any_cast<const constant *>(oper);
              if (oc == nullptr || oc->VpiSize() <= 0) break;
              // An unconstrained one is as wide as its operand.  A copy: the
              // operand may be an object of the model (the value a function
              // body returns), which the caller relocates.
              constant *c = s.MakeConstant();
              c->VpiValue(oc->VpiValue());
              c->VpiDecompile(oc->VpiDecompile());
              c->VpiSize(oc->VpiSize());
              c->VpiConstType(oc->VpiConstType());
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmbit_typespec) {
              constant *c = s.MakeConstant();
              c->VpiValue("BIN:" + std::to_string((int64_t)val0 & 1));
              c->VpiSize(1);
              c->VpiConstType(vpiBinaryConst);
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmshort_int_typespec) {
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string((int16_t)val0));
              c->VpiSize(16);
              c->VpiConstType(vpiUIntConst);
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdminteger_typespec) {
              integer_typespec *itps = (integer_typespec *)tps;
              std::string_view val = itps->VpiValue();
              uint64_t cast_to = 0;
              if (val.empty()) {
                // A size cast `N'(expr)` whose width N is a constant
                // EXPRESSION (e.g. `$clog2(X)'(...)`) leaves VpiValue empty
                // and stores the width expression in the typespec's Expr().
                // Evaluate it instead of defaulting to the 32-bit `integer`
                // width (which would skip the intended truncation).
                cast_to = 32;
                if (const expr *we = itps->Expr()) {
                  bool wiv = false;
                  uint64_t w = get_value(
                      wiv, reduceExpr((any *)we, wiv, inst, pexpr, muteError));
                  if (!wiv && w > 0) cast_to = w;
                }
              } else if (val.find("UINT:") == 0) {
                val.remove_prefix(std::string_view("UINT:").length());
                if (NumUtils::parseUint64(val, &cast_to) == nullptr) {
                  cast_to = 32;
                }
              } else {
                val.remove_prefix(std::string_view("INT:").length());
                if (NumUtils::parseIntLenient(val, &cast_to) == nullptr) {
                  cast_to = 32;
                }
              }
              // SV LRM §6.24.1: a size cast `N'(expr)` preserves the
              // OPERAND's signedness, which the operand as written gives
              // (exprSigned: `8'(-5)` is signed, `8'(8'hFB)` is not; Surelog
              // #4919).  The folded value cannot: `vpiIntConst` alone is
              // unreliable because Surelog stores arithmetic results (e.g.
              // `PartEnd - 4` from an unsigned PartEnd) as `vpiIntConst`
              // regardless of operand signedness.  When the operand does
              // not say, an EXPLICIT signed marker on the folded constant
              // decides: `$signed(...)` and a signed size cast attach one, so
              // that `8'(4'(signed'(-8'd1)))` correctly sign-extends.
              bool signKnown = false;
              bool oper_signed =
                  exprSigned(operands[0], resolveParam, signKnown);
              if (constant *oc =
                      signKnown ? nullptr : any_cast<constant *>(oper)) {
                if (const ref_typespec *ort = oc->Typespec()) {
                  if (const typespec *ots = ort->Actual_typespec()) {
                    UHDM_OBJECT_TYPE ott = ots->UhdmType();
                    if (ott == UHDM_OBJECT_TYPE::uhdmlogic_typespec)
                      oper_signed = ((const logic_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdmbit_typespec)
                      oper_signed = ((const bit_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdmint_typespec)
                      oper_signed = ((const int_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdminteger_typespec)
                      oper_signed =
                          ((const integer_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdmbyte_typespec)
                      oper_signed = ((const byte_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdmshort_int_typespec)
                      oper_signed =
                          ((const short_int_typespec *)ots)->VpiSigned();
                    else if (ott == UHDM_OBJECT_TYPE::uhdmlong_int_typespec)
                      oper_signed =
                          ((const long_int_typespec *)ots)->VpiSigned();
                  }
                }
              }
              constant *c = s.MakeConstant();
              // `1ULL << 64` is undefined (x86 yields 1, so the mask became
              // 0): a 64-bit-or-wider size cast `64'(X)` folded to ZERO
              // (OpenTitan hmac_core: `localparam bit [63:0]
              // BlockSizeSHA256in64 = 64'(BlockSizeSHA256)` and every constant
              // derived from it).
              uint64_t mask = (cast_to >= 64)
                                  ? ~0ULL
                                  : ((uint64_t)(1ULL << cast_to)) - 1ULL;
              // A wildcard operand (`(dev_addr_width_gp)'('h0_8???)`, an
              // address MATCH pattern) has no numeric value: the fold below
              // produced UINT:8 and black-parrot's ucode-match register took
              // the freeze register's address.  Resize its binary image per
              // 5.7.1 instead.
              {
                std::string wimg = castWildcardImg;
                if (!wimg.empty() ||
                    wildcardBinaryImage(any_cast<const constant *>(oper),
                                        wimg)) {
                  if ((int64_t)wimg.size() < (int64_t)cast_to) {
                    char pad = '0';
                    char msb = wimg.empty() ? '0' : wimg[0];
                    if (msb == 'x' || msb == 'z' || msb == '?') pad = msb;
                    wimg.insert(0, cast_to - wimg.size(), pad);
                  } else if ((int64_t)wimg.size() > (int64_t)cast_to) {
                    wimg.erase(0, wimg.size() - cast_to);
                  }
                  constant *wc = s.MakeConstant();
                  wc->VpiValue("BIN:" + wimg);
                  wc->VpiSize((int32_t)cast_to);
                  wc->VpiConstType(vpiBinaryConst);
                  result = wc;
                  break;
                }
              }
              resize(oper, cast_to);
              val0 = get_value(invalidValue, oper);
              // The operand's value at its own width first: sign-extended
              // when it is signed (`32'($signed(8'hFB))` is -5, not 251),
              // zero-extended when it is not (`32'(S8 + 8'd0)` is 251).
              if (const constant *oc = any_cast<const constant *>(oper)) {
                const int32_t osize = oc->VpiSize();
                if (osize > 0 && osize < 64) {
                  const uint64_t omask = NumUtils::getMask(osize);
                  if (oper_signed && ((val0 >> (osize - 1)) & 1))
                    val0 |= ~omask;
                  else
                    val0 &= omask;
                }
              }
              uint64_t res = val0 & mask;
              if (oper_signed) {
                int64_t sres = (int64_t)res;
                if (cast_to < 64) {
                  uint64_t sign = 1ULL << (cast_to - 1);
                  if (res & sign) sres = (int64_t)(res | ~mask);
                }
                c->VpiValue("INT:" + std::to_string(sres));
                c->VpiConstType(vpiIntConst);
                // Propagate the signed marker so a chained outer cast
                // (`8'(4'(...))`) still sees its operand as signed.
                logic_typespec *lt = s.MakeLogic_typespec();
                lt->VpiSigned(true);
                ref_typespec *rt = s.MakeRef_typespec();
                rt->VpiParent(c);
                rt->Actual_typespec(lt);
                c->Typespec(rt);
              } else {
                c->VpiValue("UINT:" + std::to_string(res));
                c->VpiConstType(vpiUIntConst);
              }
              c->VpiSize(static_cast<int32_t>(cast_to));
              result = c;
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
              // `W'(expr)` with W a PARAMETER: Surelog types the cast with a
              // logic_typespec spanning W bits (a literal `16'(expr)` gets
              // an integer_typespec, handled above).  No branch matched, the
              // cast stayed unfolded and a downstream `if (ConstVal[i])`
              // generate saw 0 (OpenTitan lc_ctrl `HwRevWidth'(HwRev)`).
              // Zero-extend / truncate the operand to the typespec width.
              // An unconstrained array of std_ulogic (VHDL
              // `std_ulogic_vector(c)`, `signed'("11")`, Surelog #4844) has
              // no width of its own: its size() is the element's, and the
              // conversion of a 4-bit constant folded to its low bit.  Not
              // folded: the operand's bits as a number lose what the type
              // gives them -- a signed value, numeric_std's wrapping
              // widths -- in the integer folds of the operations above it.
              if (const logic_typespec *lts = (const logic_typespec *)tps;
                  lts->VpiVector() &&
                  (lts->Ranges() == nullptr || lts->Ranges()->empty()))
                break;
              bool wiv = false;
              uint64_t cast_to = size(tps, wiv, inst, pexpr, true, muteError);
              if (wiv || cast_to == 0) break;
              constant *oc = any_cast<constant *>(oper);
              // A wildcard literal operand has no numeric value: the UINT
              // fold below turned `dev_addr_width_gp'('h0_b00?)` -- the
              // address MATCH pattern of black-parrot's clint registers,
              // where the width is a bare PARAMETER name and so lands in
              // this logic_typespec branch rather than the integer_typespec
              // one above -- into UINT:2816, dropping the `?` nibble, and
              // the decoder's `addr inside {pattern}` matched exactly one
              // address.  Resize the binary image per 5.7.1 instead, exactly
              // as the integer_typespec branch does.
              {
                std::string wimg = castWildcardImg;
                if (!wimg.empty() || wildcardBinaryImage(oc, wimg)) {
                  if ((int64_t)wimg.size() < (int64_t)cast_to) {
                    char pad = '0';
                    char msb = wimg.empty() ? '0' : wimg[0];
                    if (msb == 'x' || msb == 'z' || msb == '?') pad = msb;
                    wimg.insert(0, cast_to - wimg.size(), pad);
                  } else if ((int64_t)wimg.size() > (int64_t)cast_to) {
                    wimg.erase(0, wimg.size() - cast_to);
                  }
                  constant *wc = s.MakeConstant();
                  wc->VpiValue("BIN:" + wimg);
                  wc->VpiDecompile(wimg);
                  wc->VpiSize((int32_t)cast_to);
                  wc->VpiConstType(vpiBinaryConst);
                  result = wc;
                  break;
                }
              }
              // A signed operand must SIGN-extend (LRM 6.24.1); leave a
              // negative one widened to the consumer rather than
              // zero-extending here.  An unsigned one is zero-extended from
              // its own width.
              bool signKnown = false;
              const bool signedOperand =
                  exprSigned(operands[0], resolveParam, signKnown);
              if (signKnown && oc && oc->VpiSize() > 0 && oc->VpiSize() < 64) {
                const int32_t osize = oc->VpiSize();
                if (!signedOperand) {
                  val0 &= NumUtils::getMask(osize);
                } else if (((val0 >> (osize - 1)) & 1) &&
                           cast_to > (uint64_t)osize) {
                  break;
                }
              } else if (signKnown && signedOperand && (int64_t)val0 < 0) {
                break;
              }
              if (oc && !signKnown) {
                if (oc->VpiValue().rfind("INT:-", 0) == 0) break;
                if (const ref_typespec *ort = oc->Typespec())
                  if (const logic_typespec *olt =
                          any_cast<const logic_typespec *>(
                              ort->Actual_typespec()))
                    if (olt->VpiSigned()) break;
              }
              if (cast_to > 64 || (oc && oc->VpiSize() > 64)) {
                if (!oc) break;
                std::string b = toBinary(oc);
                if (b.empty()) break;
                if (b.size() > cast_to)
                  b = b.substr(b.size() - cast_to);
                else
                  b.insert(0, cast_to - b.size(), '0');
                constant *c = s.MakeConstant();
                c->VpiValue("BIN:" + b);
                c->VpiDecompile(b);
                c->VpiSize(static_cast<int32_t>(cast_to));
                c->VpiConstType(vpiBinaryConst);
                result = c;
              } else {
                uint64_t mask = (cast_to >= 64)
                                    ? ~0ULL
                                    : ((uint64_t)(1ULL << cast_to)) - 1ULL;
                constant *c = s.MakeConstant();
                c->VpiValue("UINT:" + std::to_string(val0 & mask));
                c->VpiSize(static_cast<int32_t>(cast_to));
                c->VpiConstType(vpiUIntConst);
                result = c;
              }
            } else if (ttps == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
              // TODO: Should check the value is in range of the enum and
              // issue error if not
              constant *c = s.MakeConstant();
              c->VpiValue("UINT:" + std::to_string(val0));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
            }
            break;
          }
          case vpiMultiAssignmentPatternOp:
          case vpiAssignmentPatternOp:
            // Don't reduce these ops
            break;
          default: {
            invalidValue = true;
            break;
          }
        }
      }
    }
    return (expr *)result;
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmconstant) {
    return (expr *)result;
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmsys_func_call) {
    sys_func_call *scall = (sys_func_call *)result;
    const std::string_view name = scall->VpiName();
    // Per SV LRM §20.7, `$size(arr [, dim])` returns the size of the
    // numbered dimension (1 = outermost).  The old handler routed
    // `$size` through the generic `size()` function which (a) added
    // the dim-index argument's bit-width to the running total, (b)
    // applied the LAST range only (`ranges->back()`) instead of the
    // requested one, and (c) had no `array_net` case at all — so
    // `$size(z)` / `$size(z, N)` on an unpacked array net returned
    // wrong values.  Handle `$size` independently before the generic
    // path.
    // `$left` / `$right` / `$high` / `$low` take the same `[, dim]`
    // argument and the generic path below is wrong for them in the same
    // ways: it reads `ranges->at(0)` whatever dimension was asked for,
    // and when the object is an unpacked array (an `array_net` /
    // `array_var`, whose element typespec carries no range it looks at)
    // it falls through to the bit-count sum and answers `$left(arr, 2)`
    // on a `logic [31:0] arr [15:0]` with 512.  Walk the dimensions for
    // them too.
    const bool is_bound_query = (name == "$left") || (name == "$right") ||
                                (name == "$high") || (name == "$low");
    if ((name == "$size") || is_bound_query) {
      // Collect all dimensions (outer → inner: unpacked first, packed
      // last) of the first call argument.  `strip_outer` counts
      // bit_select / var_select indices we still need to strip from
      // the front of the dim list.
      struct DimEntry {
        int64_t left, right;
        expr *lexpr, *rexpr;
      };
      std::vector<DimEntry> alldims;
      int strip_outer = 0;
      bool dim_ok = true;

      std::function<void(const any *)> walk_ts;
      std::function<void(const any *)> walk_obj;

      walk_ts = [&](const any *ts) {
        if (!ts) return;
        UHDM_OBJECT_TYPE tt = ts->UhdmType();
        if (tt == uhdmref_typespec) {
          ts = ((ref_typespec *)ts)->Actual_typespec();
          if (!ts) return;
          tt = ts->UhdmType();
        }
        VectorOfrange *rs = nullptr;
        const any *elem_ts = nullptr;
        if (tt == uhdmlogic_typespec) {
          auto *t = (logic_typespec *)ts;
          rs = t->Ranges();
          if (t->Elem_typespec())
            elem_ts = t->Elem_typespec()->Actual_typespec();
        } else if (tt == uhdmbit_typespec) {
          rs = ((bit_typespec *)ts)->Ranges();
        } else if (tt == uhdmint_typespec) {
          rs = ((int_typespec *)ts)->Ranges();
        } else if (tt == uhdmpacked_array_typespec) {
          auto *t = (packed_array_typespec *)ts;
          rs = t->Ranges();
          if (t->Elem_typespec())
            elem_ts = t->Elem_typespec()->Actual_typespec();
        } else if (tt == uhdmarray_typespec) {
          auto *t = (array_typespec *)ts;
          rs = t->Ranges();
          if (t->Elem_typespec())
            elem_ts = t->Elem_typespec()->Actual_typespec();
        }
        if (rs) {
          for (range *r : *rs) {
            bool inv = false;
            expr *le = reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError);
            expr *re = reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError);
            int64_t lv = getValue(le);
            int64_t rv = getValue(re);
            if (inv) {
              dim_ok = false;
              return;
            }
            alldims.push_back({lv, rv, le, re});
          }
        }
        if (elem_ts) walk_ts(elem_ts);
      };

      walk_obj = [&](const any *obj) {
        if (!obj) {
          dim_ok = false;
          return;
        }
        UHDM_OBJECT_TYPE ot = obj->UhdmType();
        if (ot == uhdmarray_net) {
          auto *an = (array_net *)obj;
          if (an->Ranges()) {
            for (range *r : *an->Ranges()) {
              bool inv = false;
              expr *le =
                  reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError);
              expr *re =
                  reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError);
              int64_t lv = getValue(le);
              int64_t rv = getValue(re);
              if (inv) {
                dim_ok = false;
                return;
              }
              alldims.push_back({lv, rv, le, re});
            }
          }
          if (an->Nets() && !an->Nets()->empty()) {
            auto *n = (*an->Nets())[0];
            if (n->Typespec()) walk_ts(n->Typespec()->Actual_typespec());
          }
        } else if (auto *lvar = any_cast<logic_var *>(obj)) {
          if (lvar->Typespec()) walk_ts(lvar->Typespec()->Actual_typespec());
        } else if (auto *lnet = any_cast<logic_net *>(obj)) {
          if (lnet->Typespec()) walk_ts(lnet->Typespec()->Actual_typespec());
        } else if (auto *var = any_cast<array_var *>(obj)) {
          if (var->Ranges()) {
            for (range *r : *var->Ranges()) {
              bool inv = false;
              expr *le =
                  reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError);
              expr *re =
                  reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError);
              int64_t lv = getValue(le);
              int64_t rv = getValue(re);
              if (inv) {
                dim_ok = false;
                return;
              }
              alldims.push_back({lv, rv, le, re});
            }
          }
          if (var->Variables() && !var->Variables()->empty()) {
            variables *v = (*var->Variables())[0];
            if (v->Typespec()) walk_ts(v->Typespec()->Actual_typespec());
          }
        }
      };

      if (scall->Tf_call_args() && !scall->Tf_call_args()->empty()) {
        any *arg0 = scall->Tf_call_args()->at(0);
        UHDM_OBJECT_TYPE at = arg0->UhdmType();
        // bit_select / var_select strip outer dims by Exprs().size().
        if (at == uhdmbit_select) {
          ++strip_outer;
          auto *bs = (bit_select *)arg0;
          std::string_view bname = bs->VpiName();
          any *obj = getObject(bname, inst, pexpr, muteError);
          walk_obj(obj);
        } else if (at == uhdmvar_select) {
          auto *vs = (var_select *)arg0;
          if (vs->Exprs()) strip_outer = (int)vs->Exprs()->size();
          std::string_view bname = vs->VpiName();
          any *obj = getObject(bname, inst, pexpr, muteError);
          walk_obj(obj);
        } else if (at == uhdmref_obj) {
          auto *ref = (ref_obj *)arg0;
          std::string_view objname = ref->VpiName();
          any *obj = getObject(objname, inst, pexpr, muteError);
          if (obj == nullptr) {
            // Fall back to typespec on the ref itself.
            if (ref->Typespec()) walk_ts(ref->Typespec()->Actual_typespec());
          } else {
            walk_obj(obj);
          }
        } else if (at == uhdmref_typespec) {
          // A data type operand: `$size(logic [N-1:0])`.
          walk_ts(arg0);
        } else {
          dim_ok = false;
        }
      } else {
        dim_ok = false;
      }

      // Determine the dim index from the optional 2nd arg.
      int64_t dim_index = 1;
      if (dim_ok && scall->Tf_call_args()->size() >= 2) {
        bool inv = false;
        dim_index = getValue(reduceExpr(scall->Tf_call_args()->at(1), inv, inst,
                                        pexpr, muteError));
        if (inv) dim_ok = false;
      }

      if (dim_ok) {
        // Apply outer-dim stripping from bit/var-selects.
        while (strip_outer > 0 && !alldims.empty()) {
          alldims.erase(alldims.begin());
          --strip_outer;
        }
        if (dim_index >= 1 && dim_index <= (int64_t)alldims.size()) {
          const DimEntry &d = alldims[dim_index - 1];
          int64_t v = 0;
          if (name == "$size") {
            v = (d.left > d.right) ? (d.left - d.right) + 1
                                   : (d.right - d.left) + 1;
          } else if (name == "$left") {
            v = d.left;
          } else if (name == "$right") {
            v = d.right;
          } else if (name == "$high") {
            v = (d.left > d.right) ? d.left : d.right;
          } else {  // $low
            v = (d.left > d.right) ? d.right : d.left;
          }
          // A bound query answers with the range's OWN bound node when that
          // is a constant, as the generic path always did: a fresh 64-bit
          // constant in its place made the consumer (Surelog's adjustSize)
          // re-size and clone it, which changed nine regression goldens by
          // object counts alone.  Only `$size` has no node to hand back.
          if (name != "$size") {
            expr *node = nullptr;
            if (name == "$left")
              node = d.lexpr;
            else if (name == "$right")
              node = d.rexpr;
            else if (name == "$high")
              node = (d.left > d.right) ? d.lexpr : d.rexpr;
            else
              node = (d.left > d.right) ? d.rexpr : d.lexpr;  // $low
            if (node && node->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)
              return node;
          }
          constant *c = s.MakeConstant();
          if (v < 0) {
            c->VpiValue("INT:" + std::to_string(v));
            c->VpiConstType(vpiIntConst);
          } else {
            c->VpiValue("UINT:" + std::to_string(v));
            c->VpiConstType(vpiUIntConst);
          }
          c->VpiDecompile(std::to_string(v));
          c->VpiSize(64);
          return c;
        }
      }
      // Fall through to generic handler below if our walker couldn't
      // resolve the dim — preserves behavior for cases we don't cover
      // (struct fields, function-call args, etc).
    }
    if ((name == "$bits") || (name == "$size") || (name == "$high") ||
        (name == "$low") || (name == "$left") || (name == "$right")) {
      uint64_t bits = 0;
      bool found = false;
      for (auto arg : *scall->Tf_call_args()) {
        UHDM_OBJECT_TYPE argtype = arg->UhdmType();
        if (argtype == UHDM_OBJECT_TYPE::uhdmref_obj) {
          ref_obj *ref = (ref_obj *)arg;
          const std::string_view objname = ref->VpiName();
          any *object = getObject(objname, inst, pexpr, muteError);
          if (object == nullptr) {
            if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmpackage) {
              std::string name(inst->VpiName());
              name.append("::").append(objname);
              object = getObject(name, inst, pexpr, muteError);
            }
          }
          if (object) {
            if (param_assign *passign = any_cast<param_assign *>(object)) {
              object = passign->Rhs();
            }
          }
          if (object == nullptr) {
            object = getValue(objname, inst, pexpr, muteError);
          }
          const typespec *tps = nullptr;
          if (any_cast<array_var *>(object)) {
            // Size the object, not its typespec
          } else if (expr *exp = any_cast<expr *>(object)) {
            if (ref_typespec *rt = exp->Typespec()) {
              tps = rt->Actual_typespec();
            }
          } else if (typespec *tp = any_cast<typespec *>(object)) {
            tps = tp;
          }

          if ((name == "$high") || (name == "$low") || (name == "$left") ||
              (name == "$right")) {
            VectorOfrange *ranges = nullptr;
            if (tps) {
              switch (tps->UhdmType()) {
                case uhdmbit_typespec: {
                  bit_typespec *bts = (bit_typespec *)tps;
                  ranges = bts->Ranges();
                  break;
                }
                case uhdmint_typespec: {
                  int_typespec *bts = (int_typespec *)tps;
                  ranges = bts->Ranges();
                  break;
                }
                case uhdmlogic_typespec: {
                  logic_typespec *bts = (logic_typespec *)tps;
                  ranges = bts->Ranges();
                  break;
                }
                case uhdmarray_typespec: {
                  array_typespec *bts = (array_typespec *)tps;
                  ranges = bts->Ranges();
                  break;
                }
                case uhdmpacked_array_typespec: {
                  packed_array_typespec *bts = (packed_array_typespec *)tps;
                  ranges = bts->Ranges();
                  break;
                }
                default:
                  break;
              }
            }
            if (ranges) {
              range *r = ranges->at(0);
              expr *lr = r->Left_expr();
              expr *rr = r->Right_expr();
              bool invalidValue = false;
              lr = reduceExpr(lr, invalidValue, inst, pexpr, muteError);
              UHDM::ExprEval eval;
              int64_t lrv = eval.get_value(invalidValue, lr);
              rr = reduceExpr(rr, invalidValue, inst, pexpr, muteError);
              int64_t rrv = eval.get_value(invalidValue, rr);
              if (name == "$left") {
                return lr;
              } else if (name == "$right") {
                return rr;
              } else if (name == "$high") {
                if (lrv > rrv) {
                  return lr;
                } else {
                  return rr;
                }
              } else if (name == "$low") {
                if (lrv > rrv) {
                  return rr;
                } else {
                  return lr;
                }
              }
            }
            // No range to answer from: leave the call for the consumer
            // rather than returning the object's BIT COUNT as a bound.
            return (expr *)result;
          }

          if (tps) {
            bits += size(tps, invalidValue, inst, pexpr, (name != "$size"));
            found = true;
          } else {
            if (object) {
              bits +=
                  size(object, invalidValue, inst, pexpr, (name != "$size"));
              found = true;
            } else {
              invalidValue = true;
            }
          }
        } else if (argtype == UHDM_OBJECT_TYPE::uhdmref_typespec &&
                   (name == "$bits")) {
          // A data type operand (`$bits(logic [N-1:0])`), sized in this
          // instance.  (`$size` and the bound queries walk its dimensions
          // above.)
          bool invalid = false;
          const uint64_t tbits =
              size(arg, invalid, inst, pexpr, true, muteError);
          if (!invalid && tbits != 0) {
            bits += tbits;
            found = true;
          }
        } else if (argtype == UHDM_OBJECT_TYPE::uhdmoperation) {
          operation *oper = (operation *)arg;
          if (oper->VpiOpType() == vpiConcatOp) {
            for (auto op : *oper->Operands()) {
              bits += size(op, invalidValue, inst, pexpr, (name != "$size"));
            }
            found = true;
          }
        } else if (argtype == UHDM_OBJECT_TYPE::uhdmhier_path) {
          hier_path *path = (hier_path *)arg;
          auto elems = path->Path_elems();
          if (elems && (elems->size() > 1)) {
            const std::string_view base = elems->at(0)->VpiName();
            const std::string_view suffix = elems->at(1)->VpiName();
            any *var = getObject(base, inst, pexpr, muteError);
            if (var) {
              if (param_assign *passign = any_cast<param_assign *>(var)) {
                var = passign->Rhs();
              }
            }
            if (const port *p = any_cast<port>(var)) {
              if (const ref_typespec *prt = p->Typespec()) {
                if (const struct_typespec *tpss =
                        prt->Actual_typespec<struct_typespec>()) {
                  for (typespec_member *memb : *tpss->Members()) {
                    if (memb->VpiName() == suffix) {
                      if (const ref_typespec *rom = memb->Typespec()) {
                        bits += size(rom->Actual_typespec(), invalidValue, inst,
                                     pexpr, (name != "$size"));
                        found = true;
                      }
                      break;
                    }
                  }
                }
              }
            }
          }
        }
      }
      if (found) {
        constant *c = s.MakeConstant();
        c->VpiValue("UINT:" + std::to_string(bits));
        c->VpiDecompile(std::to_string(bits));
        c->VpiSize(64);
        c->VpiConstType(vpiUIntConst);
        result = c;
      }
    } else if (name == "$clog2") {
      bool invalidValue = false;
      for (auto arg : *scall->Tf_call_args()) {
        uint64_t clog2 = 0;
        expr *rarg = reduceExpr(arg, invalidValue, inst, pexpr, muteError);
        // A WIDE (>64-bit) argument: get_uvalue() refuses it, so compute the
        // ceiling log from the binary string instead of returning nothing —
        // `$clog2(320'h... & '1)` otherwise left the parameter unresolved.
        if (const constant *wc = any_cast<const constant *>(rarg)) {
          if (wc->VpiSize() > 64) {
            const std::string bits = toBinary(wc);
            size_t first_one = bits.find('1');
            if ((first_one != std::string::npos) &&
                (bits.find_first_not_of("01") == std::string::npos)) {
              const size_t msb = bits.size() - first_one;  // value < 2^msb
              const bool exact_pow2 =
                  (bits.find('1', first_one + 1) == std::string::npos);
              constant *c = s.MakeConstant();
              const uint64_t r = exact_pow2 ? (msb - 1) : msb;
              c->VpiValue("UINT:" + std::to_string(r));
              c->VpiDecompile(std::to_string(r));
              c->VpiSize(64);
              c->VpiConstType(vpiUIntConst);
              result = c;
              continue;
            }
          }
        }
        uint64_t val = get_uvalue(invalidValue, rarg);
        if (val) {
          val = val - 1;
          for (; val > 0; clog2 = clog2 + 1) {
            val = val >> 1;
          }
        }
        if (invalidValue == false) {
          constant *c = s.MakeConstant();
          c->VpiValue("UINT:" + std::to_string(clog2));
          c->VpiDecompile(std::to_string(clog2));
          c->VpiSize(64);
          c->VpiConstType(vpiUIntConst);
          result = c;
        }
      }
    } else if (name == "$signed" || name == "$unsigned") {
      if (scall->Tf_call_args()) {
        const typespec *optps = nullptr;
        if (const ref_typespec *rt = scall->Typespec()) {
          optps = rt->Actual_typespec();
        }
        for (auto arg : *scall->Tf_call_args()) {
          bool invalidTmpValue = false;
          expr *val = reduceExpr(arg, invalidTmpValue, inst, pexpr, muteError);
          if (val && (val->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) &&
              !invalidTmpValue) {
            constant *c = (constant *)val;
            if (c->VpiConstType() == vpiIntConst ||
                c->VpiConstType() == vpiDecConst) {
              int64_t value = get_value(invalidValue, val);
              int64_t size = c->VpiSize();
              if (name == "$signed") {
                // A sized value with its top bit set is negative:
                // `$signed(8'd251)` is -5.
                if (size > 0 && size < 64 && ((value >> (size - 1)) & 1) &&
                    value >= 0) {
                  constant *nc = s.MakeConstant();
                  value = (int64_t)((uint64_t)value | ~NumUtils::getMask(size));
                  nc->VpiValue("INT:" + std::to_string(value));
                  nc->VpiDecompile(std::to_string(value));
                  nc->VpiSize(static_cast<int32_t>(size));
                  nc->VpiConstType(vpiIntConst);
                  c = nc;
                }
                // Attach a signed typespec hint so downstream code (in
                // particular the size-cast handler) can distinguish a
                // genuinely-signed value from an incidental vpiIntConst
                // produced by arithmetic over unsigned operands.
                if (!c->Typespec()) {
                  logic_typespec *lt = s.MakeLogic_typespec();
                  lt->VpiSigned(true);
                  ref_typespec *rt = s.MakeRef_typespec();
                  rt->VpiParent(c);
                  rt->Actual_typespec(lt);
                  c->Typespec(rt);
                }
                return c;
              } else {
                uint64_t res = value;
                if (value >= 0) {
                  return c;
                } else {
                  res = ~value;
                  res = ~res;
                  uint64_t mask = NumUtils::getMask(size);
                  res = res & mask;
                  constant *c = s.MakeConstant();
                  c->VpiValue("UINT:" + std::to_string(res));
                  c->VpiDecompile(std::to_string(res));
                  c->VpiSize(static_cast<int32_t>(size));
                  c->VpiConstType(vpiUIntConst);
                  result = c;
                }
              }
            } else if (c->VpiConstType() == vpiUIntConst ||
                       c->VpiConstType() == vpiBinaryConst ||
                       c->VpiConstType() == vpiHexConst ||
                       c->VpiConstType() == vpiOctConst) {
              uint64_t value = get_uvalue(invalidValue, val);
              int64_t size = c->VpiSize();
              if (name == "$signed") {
                // The two's complement value of the operand's bits: its top
                // bit is the sign (20.5).  Clearing the sign bit and negating
                // the rest read 8'hFB as -123 (sign and magnitude, Surelog
                // #4919) where it is -5.
                int64_t res = value;
                const bool negsign =
                    size > 0 && size <= 64 && ((value >> (size - 1)) & 1);
                if (negsign && size < 64)
                  res = (int64_t)(value | ~NumUtils::getMask(size));
                if (optps && negsign) {
                  // Assigned to a wider UNSIGNED target (the typespec a
                  // continuous assignment stamps on its right-hand side),
                  // the sign-extended bits of the target's width.
                  uint32_t bits =
                      ExprEval::size(optps, invalidValue, inst, pexpr, false);
                  bool is_signed = false;
                  if (optps->UhdmType() ==
                      UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
                    logic_typespec *ltps = (logic_typespec *)optps;
                    is_signed = ltps->VpiSigned();
                  }
                  if (!is_signed && bits > size && bits < 64)
                    res = (int64_t)((uint64_t)res & NumUtils::getMask(bits));
                }
                constant *c = s.MakeConstant();
                c->VpiValue("INT:" + std::to_string(res));
                c->VpiDecompile(std::to_string(res));
                c->VpiSize(static_cast<int32_t>(size));
                c->VpiConstType(vpiIntConst);
                // Attach signed typespec hint (see comment above).
                logic_typespec *lt = s.MakeLogic_typespec();
                lt->VpiSigned(true);
                ref_typespec *rt = s.MakeRef_typespec();
                rt->VpiParent(c);
                rt->Actual_typespec(lt);
                c->Typespec(rt);
                result = c;
              } else {
                result = c;
              }
            }
          }
        }
      }
    }
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmfunc_call) {
    func_call *scall = (func_call *)result;
    const std::string_view name = scall->VpiName();
    std::vector<any *> *args = scall->Tf_call_args();
    function *actual_func = nullptr;
    if (task_func *func = getTaskFunc(name, inst)) {
      actual_func = any_cast<function *>(func);
    }
    // The function the name finds is not always the one the call is bound
    // to, and evaluating the wrong one can recurse until the stack runs
    // out (which an 8MB stack survives and MinGW's 2MB does not).  The
    // binding is used when the name finds
    // * a function whose arity does not match the call's while the
    //   binding's does.  SystemVerilog has no overloading, so this is a
    //   VHDL overload the name cannot tell apart: an architecture's
    //   `from_slv(x)` returning the package's `from_slv(x, DWIDTH)` (nvc's
    //   issue1171), or a nested `calculate_b(prefix, n)` calling itself
    //   inside an outer `calculate_b` (ghdl's issue1993);
    // * a function of another package than the binding's.  VHDL's
    //   `return work.pack1.get_string;` in pack2's own `get_string` found
    //   the caller itself (nvc's genpack19).
    // Otherwise the lookup stands: it finds the elaborated copy of a module
    // or package function.
    if (function *bound = scall->Function();
        bound && actual_func && bound != actual_func) {
      auto arity = [](const function *f) {
        return f->Io_decls() ? f->Io_decls()->size() : 0;
      };
      const size_t nargs = args ? args->size() : 0;
      const any *bp = bound->VpiParent();
      const any *ap = actual_func->VpiParent();
      if (arity(bound) == nargs && arity(actual_func) != nargs)
        actual_func = bound;
      else if (bp && ap && bp->UhdmType() == UHDM_OBJECT_TYPE::uhdmpackage &&
               ap->UhdmType() == UHDM_OBJECT_TYPE::uhdmpackage &&
               ap->VpiName() != bp->VpiName())
        actual_func = bound;
    }
    if (actual_func == nullptr) {
      if (muteError == false && m_muteError == false) {
        const std::string errMsg(name);
        s.GetErrorHandler()(ErrorType::UHDM_UNDEFINED_USER_FUNCTION, errMsg,
                            scall, nullptr);
      }
      invalidValue = true;
    }
    if (expr *tmp = evalFunc(actual_func, args, invalidValue, inst,
                             (any *)pexpr, muteError)) {
      // A non-constant call reduces to the function's BODY expression, whose
      // operands still name the function's FORMALS.  Those names mean nothing
      // in the caller's scope, so replacing the call with that body loses the
      // computation: a port actual `.key_i(swap_endianess_byte(key_in))`
      // (OpenTitan ascon_core) left the child's input undriven.  Keep the
      // call unless the result is formal-free.
      bool leaks_formal = false;
      if (!invalidValue && actual_func && actual_func->Io_decls() &&
          tmp->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
        for (auto io : *actual_func->Io_decls())
          if (exprRefsName(tmp, io->VpiName())) {
            leaks_formal = true;
            break;
          }
      // A VHDL call is replaced only by its value, a constant.  What the
      // body reduces to otherwise is not the call's value: the evaluator
      // does not model every statement of a VHDL body, and `rs(s, l, r)`,
      // whose `result(hi downto lo) := invec` it does not, reduced to its
      // argument `s` -- a `return rs(s, l, r)` the reader then read as
      // `return s`.
      const bool vhdlNonConstant =
          tmp->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant &&
          inVhdlUnit(actual_func, inst);
      if (!invalidValue && !leaks_formal && !vhdlNonConstant)
        result = tmp;
      else if (leaks_formal)
        invalidValue = true;
    }
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmref_obj) {
    ref_obj *ref = (ref_obj *)result;
    const std::string_view name = ref->VpiName();
    // A local or formal of a subprogram has no value outside the evaluation
    // of a call: looking its name up would find an outer parameter it hides
    // (VHDL `constant params : T := f(x)` next to f's `variable params`
    // turned f's `return params` into `return f(x)`).
    if (isSubprogramLocal(ref->Actual_group()) && !inFuncFrame(inst))
      return (expr *)result;
    // A constant of a VHDL process, named in a subprogram the process
    // declares: its value is the process's, not that of the instance's
    // object of the same name (Surelog #4783).
    if (const scope *blk = processDeclaration(ref->Actual_group())) {
      if (blk->Param_assigns()) {
        for (const param_assign *pa : *blk->Param_assigns()) {
          if (pa->Lhs() != ref->Actual_group() || pa->Rhs() == nullptr)
            continue;
          bool iv = false;
          expr *v = reduceExpr(pa->Rhs(), iv, inst, pexpr, muteError);
          const constant *c = any_cast<const constant *>(v);
          if (iv || c == nullptr) break;
          constant *copy = s.MakeConstant();
          copy->VpiValue(c->VpiValue());
          copy->VpiDecompile(c->VpiDecompile());
          copy->VpiSize(c->VpiSize());
          copy->VpiConstType(c->VpiConstType());
          return copy;
        }
      }
      return (expr *)result;
    }
    // A VHDL character literal ('a') bound to the enumeration literal it
    // names: that literal's position.  Looked up by its name, it was the
    // literal of whichever enumeration of the scope has one of that name
    // (`type t_mix is (x, 'b', y, 'a')` next to t_abc: 'a' read as 3).
    if (!name.empty() && name.front() == '\'') {
      if (const enum_const *ec =
              any_cast<const enum_const *>(ref->Actual_group())) {
        if (constant *c = charLiteralValue(s, ec, name)) return c;
      }
    }
    if (any *tmp = getValue(name, inst, pexpr, muteError)) {
      result = tmp;
    } else if (const any *actual = ref->Actual_group()) {
      // Fallback: use the elaborated Actual pointer to resolve the value
      // This handles parameters/localparams in generate scopes that
      // can't be found by name lookup alone
      if (const parameter *param = any_cast<const parameter *>(actual)) {
        std::string_view val = param->VpiValue();
        if (!val.empty()) {
          bool tmpInvalid = false;
          get_value(tmpInvalid, (const expr *)param);
          if (!tmpInvalid) {
            constant *c = s.MakeConstant();
            c->VpiValue(std::string(val));
            c->VpiDecompile(param->VpiDecompile());
            c->VpiSize(param->VpiSize());
            c->VpiConstType(param->VpiConstType());
            result = c;
          }
        }
      }
    }
    return (expr *)result;
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmhier_path) {
    hier_path *path = (hier_path *)result;
    // A VHDL external constant (`<< constant .top.b1.k : natural >>`),
    // its leaf bound: the value of that constant (Surelog #4787).
    if (path->VpiExternalName() && path->Path_elems() &&
        !path->Path_elems()->empty()) {
      const ref_obj *leaf =
          any_cast<const ref_obj *>(path->Path_elems()->back());
      const parameter *k =
          leaf ? any_cast<const parameter *>(leaf->Actual_group()) : nullptr;
      const scope *sc = k ? any_cast<const scope *>(k->VpiParent()) : nullptr;
      if (sc != nullptr && sc->Param_assigns()) {
        for (const param_assign *pa : *sc->Param_assigns()) {
          if (pa->Lhs() != k || pa->Rhs() == nullptr) continue;
          bool iv = false;
          expr *v = reduceExpr(pa->Rhs(), iv, inst, pexpr, muteError);
          if (const constant *c = any_cast<const constant *>(v); c && !iv) {
            constant *copy = s.MakeConstant();
            copy->VpiValue(c->VpiValue());
            copy->VpiDecompile(c->VpiDecompile());
            copy->VpiSize(c->VpiSize());
            copy->VpiConstType(c->VpiConstType());
            return copy;
          }
          break;
        }
      }
    }
    return (expr *)decodeHierPath(path, invalidValue, inst, pexpr,
                                  ReturnType::VALUE);
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmstruct_var) {
    // A struct value computed by a constant function keeps its member values
    // as typespec_member Actual_value annotations (evalStmt's hier_path LHS
    // branch writes them member by member).  Assemble the packed constant
    // from those annotations so the struct_var reduces like any other
    // constant.  Without this, a parameter override whose actual is such a
    // value (`child #(.Cfg(Cfg))` with Cfg built by a struct-returning
    // function chain) never gets a usable value: the instance parameter is
    // stamped 0 and every member fold of it reads 0 — CVA6's
    // hpdcache_ctrl_pe read HPDcacheCfg.u.lowLatency as 0 that way.
    const struct_var *sv = (const struct_var *)result;
    std::function<bool(const struct_typespec *, std::string &)> assemble =
        [&](const struct_typespec *stps, std::string &bits) -> bool {
      if (!stps || !stps->Members()) return false;
      for (typespec_member *member : *stps->Members()) {
        const typespec *mts = member->Typespec()
                                  ? member->Typespec()->Actual_typespec()
                                  : nullptr;
        bool tmpInvalid = false;
        uint64_t mw = size(mts, tmpInvalid, inst, pexpr, true, muteError);
        if ((tmpInvalid || mw == 0) && mts &&
            mts->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_typespec) {
          // An ENUM member's size can come back 0 here; its packed width is
          // the base typespec's (default int = 32 when unspecified).
          const enum_typespec *ets = (const enum_typespec *)mts;
          tmpInvalid = false;
          mw = 0;
          if (ets->Base_typespec() && ets->Base_typespec()->Actual_typespec())
            mw = size(ets->Base_typespec()->Actual_typespec(), tmpInvalid, inst,
                      pexpr, true, muteError);
          if (tmpInvalid || mw == 0) {
            tmpInvalid = false;
            mw = 32;
          }
        }
        if (tmpInvalid || mw == 0) {
          return false;
        }
        const any *mv = member->Actual_value();
        if (!mv) mv = member->Default_value();
        if (!mv) {
          return false;
        }
        if (mv->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_var) {
          const struct_typespec *nstps = nullptr;
          if (const ref_typespec *nrt = ((const struct_var *)mv)->Typespec())
            nstps = nrt->Actual_typespec<struct_typespec>();
          if (!nstps && mts &&
              mts->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec)
            nstps = (const struct_typespec *)mts;
          std::string sub;
          if (!assemble(nstps, sub)) return false;
          if (sub.size() > mw)
            sub = sub.substr(sub.size() - mw);
          else
            while (sub.size() < mw) sub.insert(sub.begin(), '0');
          bits += sub;
        } else {
          bool iv = false;
          expr *rme = reduceExpr((any *)mv, iv, inst, pexpr, muteError);
          std::string b;
          if (!iv && rme && rme->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
            // Convert through the binary string, not a 64-bit integer —
            // config structs carry members far wider than 64 bits (CVA6's
            // region address/length arrays).
            b = toBinary((constant *)rme);
          } else {
            // A packed-array member value kept as an ASSIGNMENT PATTERN or
            // CONCAT of constants (`NonIdempotentAddrBase = '{...}`):
            // reduce each element and concatenate, first element = MSBs.
            const operation *op = any_cast<const operation *>(mv);
            if (!op && rme) op = any_cast<const operation *>(rme);
            int32_t optype = op ? op->VpiOpType() : 0;
            if (op && op->Operands() && op->Operands()->size() == 1 &&
                (optype == vpiMultiAssignmentPatternOp ||
                 optype == vpiAssignmentPatternOp || optype == vpiCastOp)) {
              // A CAST or pattern already folded to ONE constant narrower
              // than the member (CVA6's NonIdempotentAddrBase carries a
              // 128-bit cast constant for a [15:0][63:0] field): SV
              // assignment widening zero-extends — the generic left-pad
              // below applies it.
              bool eiv = false;
              expr *re =
                  reduceExpr((*op->Operands())[0], eiv, inst, pexpr, muteError);
              if (eiv || !re ||
                  re->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant) {
                return false;
              }
              b = toBinary((constant *)re);
            } else if (op && op->Operands() && op->Operands()->size() == 2 &&
                       (optype == vpiMultiAssignmentPatternOp ||
                        optype == vpiMultiConcatOp)) {
              // Replication (`'{N{value}}` / `{N{value}}`): repeat the
              // element's bits N times.
              bool civ = false;
              int64_t cnt = get_value(civ, reduceExpr((*op->Operands())[0], civ,
                                                      inst, pexpr, muteError));
              bool eiv = false;
              expr *re =
                  reduceExpr((*op->Operands())[1], eiv, inst, pexpr, muteError);
              if (civ || eiv || cnt <= 0 || !re ||
                  re->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant ||
                  (mw % (uint64_t)cnt) != 0) {
                return false;
              }
              uint64_t ew = mw / (uint64_t)cnt;
              std::string eb = toBinary((constant *)re);
              if (eb.size() > ew)
                eb = eb.substr(eb.size() - ew);
              else
                while (eb.size() < ew) eb.insert(eb.begin(), '0');
              for (int64_t r = 0; r < cnt; r++) b += eb;
            } else if (op && op->Operands() && !op->Operands()->empty() &&
                       (optype == vpiAssignmentPatternOp ||
                        optype == vpiConcatOp)) {
              size_t n = op->Operands()->size();
              if (mw % n) {
                return false;
              }
              uint64_t ew = mw / n;
              bool ok = true;
              for (auto operand : *op->Operands()) {
                bool eiv = false;
                expr *re = reduceExpr(operand, eiv, inst, pexpr, muteError);
                if (eiv || !re ||
                    re->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant) {
                  ok = false;
                  break;
                }
                std::string eb = toBinary((constant *)re);
                if (eb.size() > ew)
                  eb = eb.substr(eb.size() - ew);
                else
                  while (eb.size() < ew) eb.insert(eb.begin(), '0');
                b += eb;
              }
              if (!ok) {
                return false;
              }
            } else {
              return false;
            }
          }
          if (b.size() > mw)
            b = b.substr(b.size() - mw);
          else
            while (b.size() < mw) b.insert(b.begin(), '0');
          for (char bch : b)
            if (bch != '0' && bch != '1') {
              return false;
            }
          bits += b;
        }
      }
      return true;
    };
    const struct_typespec *stps = nullptr;
    if (const ref_typespec *rt = sv->Typespec())
      stps = rt->Actual_typespec<struct_typespec>();
    std::string bits;
    if (assemble(stps, bits) && !bits.empty()) {
      constant *c = s.MakeConstant();
      c->VpiValue("BIN:" + bits);
      c->VpiDecompile(bits);
      c->VpiSize(static_cast<int32_t>(bits.size()));
      c->VpiConstType(vpiBinaryConst);
      ref_typespec *rtc = s.MakeRef_typespec();
      rtc->Actual_typespec(const_cast<struct_typespec *>(stps));
      rtc->VpiParent(c);
      c->Typespec(rtc);
      return c;
    }
    return (expr *)result;
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmbit_select) {
    bit_select *sel = (bit_select *)result;
    const std::string_view name = sel->VpiName();
    const expr *index = sel->VpiIndex();
    uint64_t index_val = get_value(
        invalidValue,
        reduceExpr((expr *)index, invalidValue, inst, pexpr, muteError));
    if (invalidValue == false) {
      any *object = getObject(name, inst, pexpr, muteError);
      // Resolve the base's DECLARED typespec via the host functor.  When the
      // base is a packed-array parameter (`logic [N-1:0][W-1:0] P`), getObject
      // hands back P's already-folded value CONSTANT — which no longer carries
      // the packed-array dimensions — so a later element-select loses the
      // geometry and degrades to a single-bit select (OpenTitan prim_count's
      // `ResetValues[k]` returned 1 bit instead of the W-bit element).  Grab
      // the declared typespec by name and pass it to reducePackedElemSelect
      // below as cts_fallback so it can still find the ranges.
      const typespec *bsel_param_ts = nullptr;
      if (getTypespecFunctor) {
        if (any *tsobj = getTypespecFunctor(name, inst, pexpr))
          bsel_param_ts = any_cast<const typespec *>(tsobj);
      }
      // The declaration of a constant function's local unpacked array, kept
      // before `object` is replaced by its staged value (see
      // unpackedArrayBounds).
      const any *arrayDecl =
          (object && object->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_var)
              ? object
              : nullptr;
      // The DECLARED bounds of a selected array: element `index` is the
      // operand `index - left` (ascending) or `left - index` (descending) of
      // a positional pattern.  Taking the operand at the raw index read
      // `g(1)` of `g : t_vec(1 to 3) := (xa, xb, xc)` as xb.
      int64_t selLeft = 0, selRight = 0;
      bool selArray = arrayBounds(
          *this, bsel_param_ts ? bsel_param_ts : boundParameterTypespec(sel),
          inst, pexpr, muteError, selLeft, selRight);
      // Else the bounds of the variable the select reads -- a constant
      // function's local array (`variable v : A; ... v := (1, 2, 3, 4);
      // return v(k);` of `type A is array (1 to 4) of integer`): its
      // staged value is the pattern, whose operand at the raw index was
      // `v(k + 1)` (Surelog #4874).
      if (!selArray) {
        const any *decl = arrayDecl;
        if (decl == nullptr)
          decl = any_cast<const array_var *>(sel->Actual_group());
        if (const array_var *av = any_cast<const array_var *>(decl)) {
          if (av->Ranges() && !av->Ranges()->empty()) {
            bool inv = false;
            const range *r = av->Ranges()->at(0);
            selLeft = (int64_t)get_value(
                inv, reduceExpr(r->Left_expr(), inv, inst, pexpr, muteError));
            selRight = (int64_t)get_value(
                inv, reduceExpr(r->Right_expr(), inv, inst, pexpr, muteError));
            selArray = !inv;
          } else if (const ref_typespec *rt = av->Typespec()) {
            selArray = arrayBounds(*this, rt->Actual_typespec(), inst, pexpr,
                                   muteError, selLeft, selRight);
          }
        }
      }
      const int64_t selWidth = selArray ? std::abs(selLeft - selRight) + 1 : 0;
      if (object) {
        if (param_assign *passign = any_cast<param_assign *>(object)) {
          object = (any *)passign->Rhs();
        }
      }
      // A function FORMAL (io_decl) shadows its staged argument value in the
      // pexpr task_func chain; the formal carries no value, so resolve the
      // name through the value store instead (fpnew's
      // `cfg[fmt]` inside get_conv_lane_formats).  A function LOCAL's var
      // declaration shadows the same way (`lanefmts[fmt]` inside
      // get_conv_lane_int_formats after `lanefmts = get_conv_lane_formats(...)`
      // — the logic_var won the lookup and the whole RHS went invalid).
      if (object && (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmio_decl ||
                     any_cast<variables *>(object) != nullptr)) {
        if (any *valobj = getValue(name, inst, pexpr, muteError))
          object = valobj;
      }
      if (object == nullptr) {
        object = getValue(name, inst, pexpr, muteError);
      }
      if (object && (object != result)) {
        if (expr *tmp = reduceExpr((expr *)object, invalidValue, inst, pexpr,
                                   muteError)) {
          object = tmp;
        }
        UHDM_OBJECT_TYPE otype = object->UhdmType();
        if (otype == UHDM_OBJECT_TYPE::uhdmpacked_array_var) {
          packed_array_var *array = (packed_array_var *)object;
          VectorOfany *elems = array->Elements();
          if (elems && index_val < elems->size()) {
            any *elem = elems->at(index_val);
            if (elem->UhdmType() == UHDM_OBJECT_TYPE::uhdmenum_var ||
                elem->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_var ||
                elem->UhdmType() == UHDM_OBJECT_TYPE::uhdmunion_var ||
                elem->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_var) {
            } else {
              result = elems->at(index_val);
            }
          }
        } else if (otype == UHDM_OBJECT_TYPE::uhdmarray_expr) {
          array_expr *array = (array_expr *)object;
          VectorOfexpr *elems = array->Exprs();
          int64_t alo = 0, ahi = 0;
          if (arrayDecl && unpackedArrayBounds(*this, arrayDecl, inst, pexpr,
                                               muteError, alo, ahi)) {
            int64_t sl = unpackedSlot((int64_t)index_val, alo, ahi);
            if (sl >= 0) {
              if ((uint64_t)sl < elems->size() && elems->at(sl))
                result = elems->at(sl);
            } else {
              // LRM 7.4.6: reading an out-of-range element of a 4-state
              // array returns X (the element type's default uninitialized
              // value).
              const typespec *ets = nullptr;
              if (const ref_typespec *rt = ((array_var *)arrayDecl)->Typespec())
                if (const array_typespec *at =
                        rt->Actual_typespec<array_typespec>())
                  if (const ref_typespec *ert = at->Elem_typespec())
                    ets = ert->Actual_typespec();
              bool sinv = false;
              uint64_t w =
                  ets ? size(ets, sinv, inst, pexpr, true, muteError) : 0;
              if (!sinv && w > 0 && w <= 4096) {
                std::string xs(w, 'x');
                constant *c = s.MakeConstant();
                c->VpiValue("BIN:" + xs);
                c->VpiDecompile(std::to_string(w) + "'b" + xs);
                c->VpiSize(static_cast<int32_t>(w));
                c->VpiConstType(vpiBinaryConst);
                result = c;
              }
            }
          } else if (index_val < elems->size()) {
            result = elems->at(index_val);
          }
        } else if (otype == UHDM_OBJECT_TYPE::uhdmoperation) {
          operation *op = (operation *)object;
          int32_t opType = op->VpiOpType();
          // A STRUCT (or union) pattern's operands are its MEMBERS, not its
          // bits: `P[i]` over `parameter bit [31:0] P = mstatus_t'{...}`
          // selects bit i of the packed value, which operand i is not
          // (cv32e40x cs_registers' cv32e40x_csr `RESETVALUE[i]` took the
          // 11th MEMBER, mpp, for bit 10).  Fold the bit from the member that
          // holds it, or leave the select unreduced.
          bool structPattern = false;
          if (const ref_typespec *sprt = op->Typespec()) {
            if (const typespec *spts = sprt->Actual_typespec()) {
              structPattern =
                  spts->UhdmType() == UHDM_OBJECT_TYPE::uhdmstruct_typespec ||
                  spts->UhdmType() == UHDM_OBJECT_TYPE::uhdmunion_typespec;
            }
          }
          if (opType == vpiAssignmentPatternOp && structPattern) {
            if (constant *b = reduceStructPatternBitSelect(op, index_val, inst,
                                                           pexpr, muteError))
              result = b;
          } else if (opType == vpiAssignmentPatternOp) {
            VectorOfany *ops = op->Operands();
            // A positional pattern of as many elements as the declared
            // range: the element at its position from the left (operands
            // reversed when Surelog reordered them).  Out of the range: no
            // element, as an index past the operands.
            if (ops && selArray && selWidth == (int64_t)ops->size() &&
                std::none_of(ops->begin(), ops->end(), [](const any *o) {
                  return o->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern;
                })) {
              const int64_t idx = (int64_t)index_val;
              int64_t pos = selLeft <= selRight ? idx - selLeft : selLeft - idx;
              if (pos >= selWidth) pos = -1;
              if (pos >= 0 && op->VpiReordered()) pos = selWidth - 1 - pos;
              index_val = pos >= 0 ? (uint64_t)pos : ops->size();
            }
            if (ops && (index_val < ops->size())) {
              result = ops->at(index_val);
              if (result->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
                if (const ref_typespec *oprt = op->Typespec()) {
                  if (const array_typespec *atps =
                          oprt->Actual_typespec<array_typespec>()) {
                    if (const ref_typespec *ert = atps->Elem_typespec()) {
                      if (const typespec *ertts = ert->Actual_typespec()) {
                        ElaboratorContext elaboratorContext(&s, false,
                                                            muteError);
                        ref_typespec *celrt =
                            (ref_typespec *)clone_tree(ert, &elaboratorContext);
                        celrt->Actual_typespec(const_cast<typespec *>(ertts));
                        celrt->VpiParent((any *)result);
                        ((operation *)result)->Typespec(celrt);
                      }
                    }
                  } else if (const packed_array_typespec *patps =
                                 oprt->Actual_typespec<
                                     packed_array_typespec>()) {
                    if (const ref_typespec *ert = patps->Elem_typespec()) {
                      if (const typespec *ertts = ert->Actual_typespec()) {
                        ElaboratorContext elaboratorContext(&s, false,
                                                            muteError);
                        ref_typespec *celrt =
                            (ref_typespec *)clone_tree(ert, &elaboratorContext);
                        celrt->Actual_typespec(const_cast<typespec *>(ertts));
                        celrt->VpiParent((any *)result);
                        ((operation *)result)->Typespec(celrt);
                      }
                    }
                  }
                }
              }
            } else if (ops) {
              bool defaultTaggedPattern = false;
              for (auto op : *ops) {
                if (op->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern) {
                  tagged_pattern *tp = (tagged_pattern *)op;
                  if (const ref_typespec *rt = tp->Typespec()) {
                    if (const typespec *tps = rt->Actual_typespec()) {
                      if (tps->VpiName() == "default") {
                        defaultTaggedPattern = true;
                        break;
                      }
                    }
                  }
                }
              }
              if (!defaultTaggedPattern) invalidValue = true;
            } else {
              invalidValue = true;
            }
          } else if (opType == vpiConcatOp) {
            VectorOfany *ops = op->Operands();
            if (ops && (index_val < ops->size())) {
              result = ops->at(index_val);
            } else {
              invalidValue = true;
            }
          } else if (opType == vpiConditionOp) {
            expr *exp = reduceExpr(op, invalidValue, inst, pexpr, muteError);
            UHDM_OBJECT_TYPE otype = exp->UhdmType();
            if (otype == UHDM_OBJECT_TYPE::uhdmoperation) {
              operation *op = (operation *)exp;
              int32_t opType = op->VpiOpType();
              if (opType == vpiAssignmentPatternOp) {
                VectorOfany *ops = op->Operands();
                if (ops && (index_val < ops->size())) {
                  object = ops->at(index_val);
                } else {
                  invalidValue = true;
                }
              } else if (opType == vpiConcatOp) {
                VectorOfany *ops = op->Operands();
                if (ops && (index_val < ops->size())) {
                  object = ops->at(index_val);
                } else {
                  invalidValue = true;
                }
              }
            }
            if (object) result = object;
          } else if (opType == vpiMultiConcatOp) {
            result = reduceBitSelect(op, static_cast<uint32_t>(index_val),
                                     invalidValue, inst, pexpr);
          }
        } else if (otype == UHDM_OBJECT_TYPE::uhdmconstant) {
          const typespec *sts =
              bsel_param_ts ? bsel_param_ts : boundParameterTypespec(sel);
          // Element select on a packed-array-typed constant first (see
          // reducePackedElemSelect) — bit select only for scalar vectors.
          if (((constant *)object)->VpiConstType() == vpiStringConst &&
              charArrayTypespec(sts)) {
            // A character of a string of an array type (VHDL `f(1)` of
            // `constant f : t_abc_vec(1 to 3) := "abc"`): the element, or
            // left unfolded -- never a bit of the string's image.
            if (constant *ec =
                    stringElement(*this, s, (constant *)object, sts,
                                  (int64_t)index_val, inst, pexpr, muteError))
              result = ec;
          } else if (constant *ec = reducePackedElemSelect(
                         (constant *)object, (int64_t)index_val, this, s,
                         invalidValue, inst, pexpr, muteError, bsel_param_ts)) {
            result = ec;
          } else if (packedMultiDim(bsel_param_ts
                                        ? bsel_param_ts
                                        : boundParameterTypespec(sel))) {
            // An element of a packed array whose value could not be sliced
            // through its declared ranges: left unfolded.  A bit select of
            // the value read `P[1]` of `bit [1:-1][0:3] P` as one bit
            // (Surelog#4725).
          } else if (DeclRange dr = declaredRange(name, sel); dr.width > 0) {
            // A bit of a vector of one declared range (a function's local
            // one included): its position from the left (most significant)
            // bit.  Out of the range, or a value whose bits are not known:
            // left unfolded.
            const int64_t selWidth = dr.width;
            const int64_t lsb = dr.lsbOf((int64_t)index_val);
            const int64_t pos =
                (lsb < 0 || lsb >= selWidth) ? -1 : selWidth - 1 - lsb;
            std::string bin = toBinary((constant *)object);
            if (!bin.empty() && (int64_t)bin.size() < selWidth)
              bin.insert(0, selWidth - bin.size(), '0');
            else if ((int64_t)bin.size() > selWidth)
              bin = bin.substr(bin.size() - selWidth);
            if (pos >= 0 && (int64_t)bin.size() == selWidth) {
              const std::string v(1, bin[pos]);
              constant *c = s.MakeConstant();
              c->VpiValue("BIN:" + v);
              c->VpiDecompile("1'b" + v);
              c->VpiSize(1);
              c->VpiConstType(vpiBinaryConst);
              // Located as reduceBitSelect() locates the bit: at the value.
              const constant *val = (const constant *)object;
              c->VpiFile(val->VpiFile());
              c->VpiLineNo(val->VpiLineNo());
              c->VpiColumnNo(val->VpiColumnNo());
              c->VpiEndLineNo(val->VpiEndLineNo());
              c->VpiEndColumnNo(val->VpiColumnNo() + 1);
              result = c;
            }
          } else {
            result = reduceBitSelect((constant *)object,
                                     static_cast<uint32_t>(index_val),
                                     invalidValue, inst, pexpr);
          }
        } else {
        }
      }
    }
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmpart_select) {
    part_select *sel = (part_select *)result;
    std::string_view name = sel->VpiName();
    if (name.empty()) name = sel->VpiDefName();
    any *object = getObject(name, inst, pexpr, muteError);
    if (object) {
      if (param_assign *passign = any_cast<param_assign *>(object)) {
        object = passign->Rhs();
      }
    }
    if (object == nullptr) {
      object = getValue(name, inst, pexpr, muteError);
    }
    if (object && (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)) {
      constant *co = (constant *)object;
      std::string binary = toBinary(co);
      int64_t l = get_value(
          invalidValue,
          reduceExpr(sel->Left_range(), invalidValue, inst, pexpr, muteError));
      int64_t r = get_value(
          invalidValue,
          reduceExpr(sel->Right_range(), invalidValue, inst, pexpr, muteError));
      std::reverse(binary.begin(), binary.end());
      // Map both bounds through the DECLARED range (`p[13:9]` of a
      // `[5:15]` vector is LSB bits 2..6, not 9..13).
      DeclRange dr = declaredRange(name, sel);
      if (dr.width > (int64_t)binary.size()) binary.resize(dr.width, '0');
      int64_t pl = dr.lsbOf(l), pr = dr.lsbOf(r);
      int64_t lo = std::min(pl, pr), hi = std::max(pl, pr);
      std::string sub;
      if (lo < 0 || hi >= (int64_t)binary.size()) {
        sub = "0";
      } else {
        sub = binary.substr(lo, hi - lo + 1);
      }
      std::reverse(sub.begin(), sub.end());
      constant *c = s.MakeConstant();
      c->VpiValue("BIN:" + sub);
      c->VpiDecompile(sub);
      c->VpiSize(static_cast<int32_t>(sub.size()));
      c->VpiConstType(vpiBinaryConst);
      result = c;
    }
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmindexed_part_select) {
    indexed_part_select *sel = (indexed_part_select *)result;
    std::string_view name = sel->VpiName();
    if (name.empty()) name = sel->VpiDefName();
    any *object = getObject(name, inst, pexpr, muteError);
    if (object) {
      if (param_assign *passign = any_cast<param_assign *>(object)) {
        object = (any *)passign->Rhs();
      }
    }
    if (object == nullptr) {
      object = getValue(name, inst, pexpr, muteError);
    }
    if (object && (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)) {
      constant *co = (constant *)object;
      std::string binary = toBinary(co);
      int64_t base = get_value(
          invalidValue,
          reduceExpr(sel->Base_expr(), invalidValue, inst, pexpr, muteError));
      int64_t offset = get_value(
          invalidValue,
          reduceExpr(sel->Width_expr(), invalidValue, inst, pexpr, muteError));
      std::reverse(binary.begin(), binary.end());
      // The selected indices are [a, a + width - 1] -- `base +: w` starts at
      // base, `base -: w` ENDS there (LRM 11.5.1) -- mapped through the
      // DECLARED range: `p[13 -: 5]` of a `[5:15]` vector is LSB bits 2..6.
      // The `-:` start used to be `base - w`, one bit low even on `[N-1:0]`
      // (`r[7 -: 5]` folded bits 6..2), and a range not ending at 0 indexed
      // past the value and folded to an EMPTY constant.
      DeclRange dr = declaredRange(name, sel);
      if (dr.width > (int64_t)binary.size()) binary.resize(dr.width, '0');
      int64_t a = (sel->VpiIndexedPartSelectType() == vpiPosIndexed)
                      ? base
                      : base - offset + 1;
      int64_t pa = dr.lsbOf(a), pb = dr.lsbOf(a + offset - 1);
      int64_t lo = std::min(pa, pb);
      std::string sub;
      if (offset > 0 && lo >= 0 && lo + offset <= (int64_t)binary.size())
        sub = binary.substr(lo, offset);
      std::reverse(sub.begin(), sub.end());
      // Out of range (or an unresolved bound): leave the select unfolded
      // rather than fold it to an EMPTY constant, which reads as 0.
      if (!sub.empty()) {
        constant *c = s.MakeConstant();
        c->VpiValue("BIN:" + sub);
        c->VpiDecompile(sub);
        c->VpiSize(static_cast<int32_t>(sub.size()));
        c->VpiConstType(vpiBinaryConst);
        result = c;
      }
    }
  } else if (objtype == UHDM_OBJECT_TYPE::uhdmvar_select) {
    var_select *sel = (var_select *)result;
    const std::string_view name = sel->VpiName();
    any *object = getObject(name, inst, pexpr, muteError);
    if (object) {
      if (param_assign *passign = any_cast<param_assign *>(object)) {
        object = passign->Rhs();
      }
    }
    if (object == nullptr) {
      object = getValue(name, inst, pexpr, muteError);
    }
    bool selection = false;
    uint32_t sel_dim = 0;
    // The table's DECLARED type, for element selects on its folded value.
    const typespec *decl_tts = nullptr;
    // A select path with a RANGE tail (`pkg::RC[11][8 +: 4]`, `RC[2][63 -: 2]`,
    // `RC[0][W-1:0]`) is not a chain of element indices: the pre-selection
    // and flat-concat branches below must leave it to the paths that handled
    // it before -- element-selecting at the first index and then treating the
    // range node as an index bit-selected garbage out of the element
    // (pkg_param_table_varselect_partsel: b_o 0x0a for 0xd6).
    bool range_tail = false;
    for (auto x : *sel->Exprs()) {
      UHDM_OBJECT_TYPE xt = x->UhdmType();
      if (xt == UHDM_OBJECT_TYPE::uhdmpart_select ||
          xt == UHDM_OBJECT_TYPE::uhdmindexed_part_select ||
          xt == UHDM_OBJECT_TYPE::uhdmrange)
        range_tail = true;
    }
    if (const parameter *par = any_cast<const parameter *>(sel->Actual_group()))
      if (par->Typespec()) decl_tts = par->Typespec()->Actual_typespec();
    // A PACKAGE-qualified table (`pkg::LUT[1][0]`) has no Actual_group on the
    // var_select; its declaration is reachable the way decodeHierPath and
    // the bit_select path reach it.
    if (decl_tts == nullptr) {
      if (any *bobj = getObject(name, inst, pexpr, muteError)) {
        if (param_assign *bpa = any_cast<param_assign *>(bobj))
          bobj = (any *)bpa->Lhs();
        if (const parameter *bp = any_cast<const parameter *>(bobj))
          if (bp->Typespec()) decl_tts = bp->Typespec()->Actual_typespec();
      }
    }
    if (decl_tts == nullptr && getTypespecFunctor) {
      if (any *tsobj = getTypespecFunctor(name, inst, pexpr))
        decl_tts = any_cast<const typespec *>(tsobj);
    }
    // The declared type of the dimension the next index selects, and how
    // many dimensions of it are already selected (see selectedTypespec).
    const typespec *dim_ts = decl_tts;
    uint32_t dim_rng = 0;
    for (auto index : *sel->Exprs()) {
      uint64_t index_val = get_value(
          invalidValue,
          reduceExpr((expr *)index, invalidValue, inst, pexpr, muteError));
      const uint32_t this_dim = sel_dim++;
      // The declared bounds of this dimension: element `index` of a
      // positional aggregate is its operand `index - left` (ascending),
      // `left - index` (descending), as for a bit select.  Taking the
      // operand at the raw index read `a(1)(1)` of `a : int_vec2(1 to 3)(1
      // to 2) := ((1, 2), (3, 4), (5, 6))` as 4 (Surelog#4821).
      const typespec *this_ts = dim_ts;
      const uint32_t this_rng = dim_rng;
      int64_t dimLeft = 0, dimRight = 0;
      const bool dimKnown =
          !range_tail && arrayDimBounds(*this, this_ts, dim_rng, inst, pexpr,
                                        muteError, dimLeft, dimRight);
      dim_ts = selectedTypespec(dim_ts, dim_rng);
      if (object && !range_tail &&
          object->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant &&
          ((constant *)object)->VpiConstType() == vpiStringConst &&
          charArrayTypespec(this_ts)) {
        // A character of a string (see stringElement), or left unfolded.
        if (constant *ec =
                stringElement(*this, s, (constant *)object, this_ts,
                              (int64_t)index_val, inst, pexpr, muteError)) {
          object = ec;
          selection = true;
        } else {
          invalidValue = true;
        }
        continue;
      }
      if (object) {
        UHDM_OBJECT_TYPE otype = object->UhdmType();
        if (otype == UHDM_OBJECT_TYPE::uhdmconstant && !selection &&
            !range_tail) {
          // The table's value is ALREADY a folded constant (a flat concat
          // `{8'd3, 8'd5, 8'd6, 8'd7}` for a `logic [1:0][1:0][7:0]` table,
          // core-v-mcu's ClosRLut): no branch below handled a constant
          // BEFORE any selection, so `T[1][0]` resolved to nothing and every
          // generate loop bounded by it ran ZERO times.  Slice the first
          // dimension by the declared type; the element constant carries
          // the remaining type for the next index.
          if (constant *ec = reducePackedElemSelect(
                  (constant *)object, (int64_t)index_val, this, s, invalidValue,
                  inst, pexpr, muteError, decl_tts)) {
            object = ec;
            selection = true;
            continue;
          }
        }
        if (otype == UHDM_OBJECT_TYPE::uhdmconstant && selection) {
          // The previous dimensions selected a ROW that is a plain
          // constant (`mat_p[1][i]` of a `bit [1:0][2:0][2:0]` table): a
          // further index is a BIT of that row.  Left as the whole row,
          // `mat_p[1][i][0] + mat_p[1][i][1] + mat_p[1][i][2]` summed the
          // row three times instead of counting its ones.
          constant *rc = (constant *)object;
          // ...unless the row still has PACKED DIMENSIONS of its own (the
          // element constant made by the flat-concat branch below carries
          // the table type minus the dimensions already selected): then the
          // index selects the next ELEMENT, not a bit.
          if (constant *ec = reducePackedElemSelect(
                  rc, (int64_t)index_val, this, s, invalidValue, inst, pexpr,
                  muteError, nullptr)) {
            object = ec;
            continue;
          }
          std::string img;
          std::string_view v = rc->VpiValue();
          if (v.find("BIN:") == 0)
            img = std::string(v.substr(4));
          else if (v.find("HEX:") == 0)
            img = NumUtils::hexToBin(v.substr(4));
          else if (v.find("UINT:") == 0 || v.find("INT:") == 0 ||
                   v.find("DEC:") == 0) {
            bool iv2 = false;
            uint64_t uv = get_value(iv2, rc);
            if (!iv2)
              img = NumUtils::toBinary(rc->VpiSize() > 0 ? rc->VpiSize() : 64,
                                       uv);
          }
          int32_t rsz = rc->VpiSize() > 0 ? rc->VpiSize() : (int32_t)img.size();
          if (!img.empty() && rsz > 0) {
            if ((int32_t)img.size() < rsz)
              img.insert(0, rsz - img.size(), '0');
            else if ((int32_t)img.size() > rsz)
              img.erase(0, img.size() - rsz);
            // The bit's position from the LSB, through the row's declared
            // range when its type is known: `P[1][0]` of `bit [1:-1][0:3] P`
            // is the row's most significant bit (Surelog#4725).
            int64_t lsb = (int64_t)index_val;
            // The row's own type, else the declared type of the dimension
            // this index selects (a VHDL `p(1)(0)` of an array of
            // bit_vector(0 to 3), `md(1, 0)` of an `array (1 downto -1, 0
            // to 3) of bit`): the row constant of an aggregate has none.
            const range *rowRange = nullptr;
            auto singleRange = [](const typespec *ts) -> const range * {
              VectorOfrange *rrg = nullptr;
              if (const logic_typespec *lt =
                      any_cast<const logic_typespec *>(ts))
                rrg = lt->Ranges();
              else if (const bit_typespec *bt =
                           any_cast<const bit_typespec *>(ts))
                rrg = bt->Ranges();
              return (rrg && rrg->size() == 1) ? rrg->at(0) : nullptr;
            };
            if (const typespec *rts = rc->Typespec()
                                          ? rc->Typespec()->Actual_typespec()
                                          : nullptr)
              rowRange = singleRange(rts);
            if (rowRange == nullptr && this_ts != nullptr) {
              if (const array_typespec *at =
                      any_cast<const array_typespec *>(this_ts)) {
                if (at->Ranges() && this_rng < at->Ranges()->size())
                  rowRange = at->Ranges()->at(this_rng);
              } else {
                rowRange = singleRange(this_ts);
              }
            }
            if (rowRange) {
              int64_t l = 0, r = 0;
              if (rangeBounds(*this, rowRange, inst, pexpr, true, l, r) &&
                  std::abs(l - r) + 1 == rsz)
                lsb = l < r ? r - (int64_t)index_val : (int64_t)index_val - r;
              else
                lsb = -1;
            }
            if (lsb >= 0 && lsb < rsz) {
              char b = img[img.size() - 1 - lsb];
              constant *bc = s.MakeConstant();
              bc->VpiValue(std::string("BIN:") + b);
              bc->VpiSize(1);
              bc->VpiConstType(vpiBinaryConst);
              object = bc;
              continue;
            }
          }
          invalidValue = true;
          continue;
        }
        if (otype == UHDM_OBJECT_TYPE::uhdmarray_expr) {
          // An UNPACKED array value expanded from a `default:` pattern is an
          // array_expr, not an assignment-pattern operation, so `P[i][j]` on
          // such a parameter selected nothing and the enclosing const function
          // never folded (axi_id_serialize's `IdMap[i][0]`).
          array_expr *ae = (array_expr *)object;
          VectorOfexpr *ops = ae->Exprs();
          if (ops && (index_val < ops->size())) {
            object = ops->at(index_val);
            selection = true;
          } else {
            invalidValue = true;
          }
        } else if (otype == UHDM_OBJECT_TYPE::uhdmoperation) {
          operation *op = (operation *)object;
          int32_t opType = op->VpiOpType();
          if (opType == vpiAssignmentPatternOp) {
            VectorOfany *ops = op->Operands();
            const int64_t dimWidth =
                dimKnown ? std::abs(dimLeft - dimRight) + 1 : 0;
            if (ops && dimKnown && dimWidth == (int64_t)ops->size() &&
                std::none_of(ops->begin(), ops->end(), [](const any *o) {
                  return o->UhdmType() == UHDM_OBJECT_TYPE::uhdmtagged_pattern;
                })) {
              const int64_t idx = (int64_t)index_val;
              int64_t pos = dimLeft <= dimRight ? idx - dimLeft : dimLeft - idx;
              if (pos >= dimWidth) pos = -1;
              if (pos >= 0 && op->VpiReordered()) pos = dimWidth - 1 - pos;
              index_val = pos >= 0 ? (uint64_t)pos : ops->size();
            }
            if (ops && (index_val < ops->size())) {
              object = ops->at(index_val);
              selection = true;
            } else {
              invalidValue = true;
            }
          } else if (opType == vpiConcatOp) {
            VectorOfany *ops = op->Operands();
            // A table written as ONE FLAT concat (`logic [1:0][1:0][7:0] T =
            // {8'd3, 8'd5, 8'd6, 8'd7}`, core-v-mcu's ClosRLut) has more
            // operands than the outer dimension has elements: walking the
            // operands per index picked operand `index` of the flat list
            // (an element of the LAST dimension) and the next index then
            // bit-selected it -- `T[1][0]` read bit 0 of 8'd6, and every
            // generate loop bounded by ClosR/ClosM/ClosN ran ZERO times.
            // Fold the concat and slice the element by the DECLARED range
            // instead; the element constant carries the remaining type.
            int64_t dim_n = -1;
            const typespec *tts = decl_tts;
            if (tts == nullptr)
              if (const ref_typespec *rt = op->Typespec())
                tts = rt->Actual_typespec();
            if (tts) {
              VectorOfrange *trg = nullptr;
              if (const logic_typespec *lt =
                      any_cast<const logic_typespec *>(tts))
                trg = lt->Ranges();
              else if (const bit_typespec *bt =
                           any_cast<const bit_typespec *>(tts))
                trg = bt->Ranges();
              else if (const packed_array_typespec *pt =
                           any_cast<const packed_array_typespec *>(tts))
                trg = pt->Ranges();
              if (trg && this_dim < trg->size()) {
                bool iv = false;
                int64_t l =
                    get_value(iv, reduceExpr(trg->at(this_dim)->Left_expr(), iv,
                                             inst, pexpr, muteError));
                bool iv1 = iv;  // each operand's own validity
                int64_t r =
                    get_value(iv1, reduceExpr(trg->at(this_dim)->Right_expr(),
                                              iv1, inst, pexpr, muteError));
                iv = iv || iv1;
                if (!iv) dim_n = std::abs(l - r) + 1;
              }
            }
            if (ops && dim_n > 0 && (int64_t)ops->size() != dim_n &&
                this_dim == 0 && !range_tail) {
              expr *folded =
                  reduceExpr(op, invalidValue, inst, pexpr, muteError);
              constant *fc = folded ? any_cast<constant *>(folded) : nullptr;
              constant *ec = fc ? reducePackedElemSelect(
                                      fc, (int64_t)index_val, this, s,
                                      invalidValue, inst, pexpr, muteError, tts)
                                : nullptr;
              if (ec) {
                object = ec;
                selection = true;
              } else {
                invalidValue = true;
              }
              continue;
            }
            int64_t pos = concatElementPosition(sel, this_dim, op, index_val,
                                                this, inst, pexpr, muteError);
            if (ops && pos >= 0) {
              object = ops->at(pos);
              selection = true;
            } else {
              invalidValue = true;
            }
          } else if (opType == vpiConditionOp) {
            expr *exp =
                reduceExpr(object, invalidValue, inst, pexpr, muteError);
            UHDM_OBJECT_TYPE otype = exp->UhdmType();
            if (otype == UHDM_OBJECT_TYPE::uhdmoperation) {
              operation *op = (operation *)exp;
              int32_t opType = op->VpiOpType();
              if (opType == vpiAssignmentPatternOp) {
                VectorOfany *ops = op->Operands();
                if (ops && (index_val < ops->size())) {
                  object = ops->at(index_val);
                  selection = true;
                } else {
                  invalidValue = true;
                }
              } else if (opType == vpiConcatOp) {
                VectorOfany *ops = op->Operands();
                int64_t pos = concatElementPosition(
                    sel, this_dim, op, index_val, this, inst, pexpr, muteError);
                if (ops && pos >= 0) {
                  object = ops->at(pos);
                  selection = true;
                } else {
                  invalidValue = true;
                }
              }
            }
          }
        }
      }
    }
    if (object && selection) result = object;
  }
  if (result && result->UhdmType() == UHDM_OBJECT_TYPE::uhdmref_obj) {
    bool invalidValueTmp = false;
    expr *tmp = reduceExpr(result, invalidValue, inst, pexpr, muteError);
    if (tmp && !invalidValueTmp) result = tmp;
  }
  return (expr *)result;
}

// Splice a member write's constant bits into the whole-value constant stored
// for the base variable (param_assigns keyed by base name): keeps `return
// res` and later whole-var reads in sync with `res.member = ...` writes —
// without this fpnew_pkg::super_format's accumulated members never reached
// the returned value and the paramod stamped 0.
static bool spliceMemberIntoWhole(ExprEval *ev, Serializer &s, const any *inst,
                                  hier_path *path, expr *rhsexp,
                                  bool muteError) {
  if (rhsexp == nullptr || rhsexp->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant)
    return false;
  if (path->Path_elems() == nullptr || path->Path_elems()->size() < 2)
    return false;
  const std::string_view base = path->Path_elems()->at(0)->VpiName();
  VectorOfparam_assign *param_assigns = nullptr;
  if (const scope *spe = any_cast<const scope *>(inst))
    param_assigns = spe->Param_assigns();
  if (param_assigns == nullptr) return false;
  param_assign *base_pa = nullptr;
  for (param_assign *pa : *param_assigns)
    if (pa->Lhs() && pa->Lhs()->VpiName() == base) {
      base_pa = pa;
      break;
    }
  if (base_pa == nullptr) return false;
  constant *whole = any_cast<constant *>(base_pa->Rhs());
  if (whole == nullptr) return false;
  const struct_typespec *stps = nullptr;
  if (const ref_typespec *rt = whole->Typespec())
    stps = rt->Actual_typespec<struct_typespec>();
  if (stps == nullptr || stps->Members() == nullptr) return false;
  // Only single-level member paths are spliced here (res.exp_bits).
  if (path->Path_elems()->size() != 2) return false;
  const std::string_view mname = path->Path_elems()->at(1)->VpiName();
  uint64_t total = 0, off = 0, mw = 0;
  bool found = false;
  for (typespec_member *member : *stps->Members()) {
    const typespec *mts =
        member->Typespec() ? member->Typespec()->Actual_typespec() : nullptr;
    bool iv = false;
    uint64_t w = ev->size(mts, iv, inst, nullptr, true, true);
    if (iv || w == 0) return false;
    if (!found && member->VpiName() == mname) {
      found = true;
      mw = w;
    } else if (!found) {
      off += w;
    }
    total += w;
  }
  if (!found || mw == 0) return false;
  std::string bin = ev->toBinary(whole);
  if (bin.size() < total)
    bin.insert(bin.begin(), total - bin.size(), '0');
  else if (bin.size() > total)
    bin = bin.substr(bin.size() - total);
  std::string mbits = ev->toBinary(any_cast<constant *>(rhsexp));
  if (mbits.size() < mw)
    mbits.insert(mbits.begin(), mw - mbits.size(), '0');
  else if (mbits.size() > mw)
    mbits = mbits.substr(mbits.size() - mw);
  bin.replace(off, mw, mbits);
  constant *nc = s.MakeConstant();
  nc->VpiValue("BIN:" + bin);
  nc->VpiDecompile(bin);
  nc->VpiSize(static_cast<int32_t>(bin.size()));
  nc->VpiConstType(vpiBinaryConst);
  ref_typespec *rtc = s.MakeRef_typespec();
  rtc->Actual_typespec(const_cast<struct_typespec *>(stps));
  rtc->VpiParent(nc);
  nc->Typespec(rtc);
  base_pa->Rhs(nc);
  return true;
}

bool ExprEval::setValueInInstance(
    std::string_view lhs, any *lhsexp, expr *rhsexp, bool &invalidValue,
    Serializer &s, const any *inst, const any *scope_exp,
    std::map<std::string, const typespec *> &local_vars, int opType,
    bool muteError) {
  bool invalidValueI = false;
  bool invalidValueUI = false;
  bool invalidValueD = false;
  bool invalidValueB = false;
  bool opRhs = false;
  std::string_view lhsname = lhs;
  if (lhsname.empty()) lhsname = lhsexp->VpiName();
  rhsexp = reduceExpr(rhsexp, invalidValue, inst, nullptr, muteError);
  int64_t valI = get_value(invalidValueI, rhsexp);
  uint64_t valUI = get_uvalue(invalidValueUI, rhsexp);
  if (rhsexp && (rhsexp->UhdmType() == uhdmconstant)) {
    constant *t = (constant *)rhsexp;
    if (t->VpiConstType() != vpiBinaryConst) {
      invalidValueB = true;
    }
  }
  long double valD = 0;
  if (invalidValueI) {
    valD = get_double(invalidValueD, rhsexp);
  }
  uint64_t wordSize = 1;
  const std::string_view name = lhsexp->VpiName();
  if (any *object = getObject(name, inst, scope_exp, muteError)) {
    wordSize = getWordSize(any_cast<const expr *>(object), inst, scope_exp);
  }
  VectorOfparam_assign *param_assigns = nullptr;
  if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
  } else if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
    param_assigns = ((design *)inst)->Param_assigns();
    if (param_assigns == nullptr) {
      ((design *)inst)->Param_assigns(s.MakeParam_assignVec());
      param_assigns = ((design *)inst)->Param_assigns();
    }
  } else if (const scope *spe = any_cast<const scope *>(inst)) {
    param_assigns = spe->Param_assigns();
    if (param_assigns == nullptr) {
      const_cast<scope *>(spe)->Param_assigns(s.MakeParam_assignVec());
      param_assigns = spe->Param_assigns();
    }
  }
  if (invalidValueI && invalidValueD) {
    if (lhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmhier_path) {
      hier_path *path = (hier_path *)lhsexp;
      expr *object = (expr *)decodeHierPath(path, invalidValue, inst, lhsexp,
                                            ReturnType::MEMBER);
      if (object) {
        if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmtypespec_member) {
          typespec_member *tmp = (typespec_member *)object;
          tmp->Actual_value(rhsexp);
          spliceMemberIntoWhole(this, s, inst, path, rhsexp, muteError);
          return false;
        }
      }
    }
    if (param_assigns) {
      for (VectorOfparam_assign::iterator itr = param_assigns->begin();
           itr != param_assigns->end(); itr++) {
        if ((*itr)->Lhs()->VpiName() == lhsname) {
          param_assigns->erase(itr);
          break;
        }
      }
      param_assign *pa = s.MakeParam_assign();
      pa->Rhs(rhsexp);
      parameter *param = s.MakeParameter();
      param->VpiName(lhsname);
      pa->Lhs(param);
      param_assigns->push_back(pa);
      if (rhsexp &&
          ((rhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) ||
           (rhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_expr))) {
        opRhs = true;
      }
    }
  } else if (invalidValueI) {
    if (param_assigns) {
      for (VectorOfparam_assign::iterator itr = param_assigns->begin();
           itr != param_assigns->end(); itr++) {
        if ((*itr)->Lhs()->VpiName() == lhsname) {
          param_assigns->erase(itr);
          break;
        }
      }
      constant *c = s.MakeConstant();
      c->VpiValue("REAL:" + std::to_string((double)valD));
      c->VpiDecompile(std::to_string(valD));
      c->VpiSize(64);
      c->VpiConstType(vpiRealConst);
      param_assign *pa = s.MakeParam_assign();
      pa->Rhs(c);
      parameter *param = s.MakeParameter();
      param->VpiName(lhsname);
      pa->Lhs(param);
      param_assigns->push_back(pa);
    }
  } else {
    if (param_assigns) {
      const any *prevRhs = nullptr;
      constant *c = any_cast<constant *>(rhsexp);
      // A COMPOUND assignment (`a += b`) computes its result by MUTATING `c`
      // further down.  When the RHS reduced to a constant, `c` ALIASES that
      // very object -- and reduceExpr hands back the constant stored as b's
      // value in param_assigns, not a copy -- so writing a's new value into
      // it silently changes b too:
      //     int a,b; a=1; b=2; a+=b; return b;   // returned 3, not 2
      // A constant function built on that then picked the wrong generate arm
      // (chipsalliance/Surelog#4214).  `*=` and `/=` carry the same alias; it
      // merely stays invisible for `a*=b` with a==1, which writes back exactly
      // b's own value.  Copy before mutating, preserving size, const type and
      // source location so nothing downstream sees a different constant.
      if (c != nullptr && ((opType == vpiAddOp) || (opType == vpiSubOp) ||
                           (opType == vpiMultOp) || (opType == vpiDivOp))) {
        constant *copy = s.MakeConstant();
        copy->VpiValue(c->VpiValue());
        copy->VpiDecompile(c->VpiDecompile());
        copy->VpiSize(c->VpiSize());
        copy->VpiConstType(c->VpiConstType());
        if (const ref_typespec *rt = c->Typespec()) {
          ref_typespec *crt = s.MakeRef_typespec();
          crt->Actual_typespec((typespec *)rt->Actual_typespec());
          crt->VpiParent(copy);
          copy->Typespec(crt);
        }
        copy->VpiFile(c->VpiFile());
        copy->VpiLineNo(c->VpiLineNo());
        copy->VpiColumnNo(c->VpiColumnNo());
        copy->VpiEndLineNo(c->VpiEndLineNo());
        copy->VpiEndColumnNo(c->VpiEndColumnNo());
        c = copy;
      }
      if (c == nullptr) {
        c = s.MakeConstant();
        c->VpiValue("INT:" + std::to_string(valI));
        c->VpiDecompile(std::to_string(valI));
        c->VpiSize(64);
        c->VpiConstType(vpiIntConst);
      }
      if (lhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation) {
        for (VectorOfparam_assign::iterator itr = param_assigns->begin();
             itr != param_assigns->end(); itr++) {
          if ((*itr)->Lhs()->VpiName() == lhsname) {
            prevRhs = (*itr)->Rhs();
            param_assigns->erase(itr);
            break;
          }
        }
        operation *op = (operation *)lhsexp;
        if (op->VpiOpType() == vpiConcatOp) {
          std::string rhsbinary = toBinary(c);
          std::reverse(rhsbinary.begin(), rhsbinary.end());
          VectorOfany *operands = op->Operands();
          uint64_t accumul = 0;
          for (any *oper : *operands) {
            const std::string_view name = oper->VpiName();
            uint64_t si =
                size(oper, invalidValue, inst, lhsexp, true, muteError);
            std::string part;
            for (uint64_t i = accumul; i < accumul + si; i++) {
              part += rhsbinary[i];
            }
            std::reverse(part.begin(), part.end());
            constant *c = s.MakeConstant();
            c->VpiValue("BIN:" + part);
            c->VpiDecompile(part);
            c->VpiSize(static_cast<int32_t>(part.size()));
            c->VpiConstType(vpiBinaryConst);
            setValueInInstance(name, oper, c, invalidValue, s, inst, lhsexp,
                               local_vars, vpiConcatOp, muteError);
            accumul = accumul + si;
          }
        }
      } else if (lhsexp->UhdmType() ==
                 UHDM_OBJECT_TYPE::uhdmindexed_part_select) {
        for (VectorOfparam_assign::iterator itr = param_assigns->begin();
             itr != param_assigns->end(); itr++) {
          if ((*itr)->Lhs()->VpiName() == lhsname) {
            prevRhs = (*itr)->Rhs();
            param_assigns->erase(itr);
            break;
          }
        }
        indexed_part_select *sel = (indexed_part_select *)lhsexp;
        const std::string_view name = lhsexp->VpiName();
        if (any *object = getObject(name, inst, scope_exp, muteError)) {
          std::string lhsbinary;
          const typespec *tps = nullptr;
          if (const expr *elhs = any_cast<const expr *>(object)) {
            if (const ref_typespec *rt = elhs->Typespec()) {
              tps = rt->Actual_typespec();
            }
          }
          uint64_t si = size(tps, invalidValue, inst, lhsexp, true, muteError);
          if (prevRhs &&
              prevRhs->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
            const constant *prev = (constant *)prevRhs;
            lhsbinary = toBinary(prev);
            std::reverse(lhsbinary.begin(), lhsbinary.end());
          } else {
            for (uint32_t i = 0; i < si; i++) {
              lhsbinary += "x";
            }
          }
          // Pad an undersized previous value to the declared width — a
          // caller-frame local with the same name (get_conv_lane_int_formats'
          // 4-bit `res` shadowing get_conv_lane_formats' 5-bit `res`) loads a
          // short string, the top windex write lands outside it and drops
          // silently (fpnew: the FP32 term of every CONV lane's int-format
          // mask, CONV_INT_FORMATS 1101 instead of 1111).
          while (lhsbinary.size() < si) lhsbinary += 'x';

          uint64_t base = get_uvalue(
              invalidValue, reduceExpr(sel->Base_expr(), invalidValue, inst,
                                       lhsexp, muteError));
          uint64_t offset = get_uvalue(
              invalidValue, reduceExpr(sel->Width_expr(), invalidValue, inst,
                                       lhsexp, muteError));
          std::string rhsbinary = toBinary(c);
          std::reverse(rhsbinary.begin(), rhsbinary.end());
          if (sel->VpiIndexedPartSelectType() == vpiPosIndexed) {
            int32_t index = 0;
            for (uint64_t i = base; i < base + offset; i++) {
              if (i < lhsbinary.size()) lhsbinary[i] = rhsbinary[index];
              index++;
            }
          } else {
            int32_t index = 0;
            for (uint64_t i = base; i > base - offset; i--) {
              if (i < lhsbinary.size()) lhsbinary[i] = rhsbinary[index];
              index++;
            }
          }
          std::reverse(lhsbinary.begin(), lhsbinary.end());
          c = s.MakeConstant();
          c->VpiValue("BIN:" + lhsbinary);
          c->VpiDecompile(lhsbinary);
          c->VpiSize(static_cast<int32_t>(lhsbinary.size()));
          c->VpiConstType(vpiBinaryConst);
        }
      } else if (lhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmpart_select) {
        for (VectorOfparam_assign::iterator itr = param_assigns->begin();
             itr != param_assigns->end(); itr++) {
          if ((*itr)->Lhs()->VpiName() == lhsname) {
            prevRhs = (*itr)->Rhs();
            param_assigns->erase(itr);
            break;
          }
        }
        part_select *sel = (part_select *)lhsexp;
        const std::string_view name = lhsexp->VpiName();
        if (any *object = getObject(name, inst, scope_exp, muteError)) {
          std::string lhsbinary;
          const typespec *tps = nullptr;
          if (const expr *elhs = any_cast<const expr *>(object)) {
            if (const ref_typespec *rt = elhs->Typespec()) {
              tps = rt->Actual_typespec();
            }
          }
          uint64_t si = size(tps, invalidValue, inst, lhsexp, true, muteError);
          if (prevRhs &&
              prevRhs->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
            const constant *prev = (constant *)prevRhs;
            lhsbinary = toBinary(prev);
            std::reverse(lhsbinary.begin(), lhsbinary.end());
          } else {
            for (uint32_t i = 0; i < si; i++) {
              lhsbinary += "x";
            }
          }
          // Pad an undersized previous value to the declared width — a
          // caller-frame local with the same name (get_conv_lane_int_formats'
          // 4-bit `res` shadowing get_conv_lane_formats' 5-bit `res`) loads a
          // short string, the top windex write lands outside it and drops
          // silently (fpnew: the FP32 term of every CONV lane's int-format
          // mask, CONV_INT_FORMATS 1101 instead of 1111).
          while (lhsbinary.size() < si) lhsbinary += 'x';

          uint64_t left = get_uvalue(
              invalidValue, reduceExpr(sel->Left_range(), invalidValue, inst,
                                       lhsexp, muteError));
          uint64_t right = get_uvalue(
              invalidValue, reduceExpr(sel->Right_range(), invalidValue, inst,
                                       lhsexp, muteError));
          std::string rhsbinary = toBinary(c);
          std::reverse(rhsbinary.begin(), rhsbinary.end());
          if (left > right) {
            int32_t index = 0;
            for (uint64_t i = right; i <= left; i++) {
              if (i < lhsbinary.size()) lhsbinary[i] = rhsbinary[index];
              index++;
            }
          } else {
            int32_t index = 0;
            for (uint64_t i = left; i <= right; i++) {
              if (i < lhsbinary.size()) lhsbinary[i] = rhsbinary[index];
              index++;
            }
          }
          std::reverse(lhsbinary.begin(), lhsbinary.end());
          c = s.MakeConstant();
          c->VpiValue("BIN:" + lhsbinary);
          c->VpiDecompile(lhsbinary);
          c->VpiSize(static_cast<int32_t>(lhsbinary.size()));
          c->VpiConstType(vpiBinaryConst);
        }
      } else if (lhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmbit_select) {
        bit_select *sel = (bit_select *)lhsexp;
        uint64_t index = get_uvalue(
            invalidValue,
            reduceExpr(sel->VpiIndex(), invalidValue, inst, lhsexp, muteError));
        const std::string_view name = lhsexp->VpiName();
        if (any *object = getObject(name, inst, scope_exp, muteError)) {
          if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmparam_assign) {
            param_assign *param = (param_assign *)object;
            if (param->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_expr) {
              array_expr *array = (array_expr *)param->Rhs();
              VectorOfexpr *values = array->Exprs();
              values->resize(index + 1);
              (*values)[index] = rhsexp;
              return false;
            }
          }
          // An UNPACKED array variable (`reg [57:0] st [0:1];` local to the
          // function being evaluated): one value per ELEMENT, kept in an
          // array_expr exactly like the local_vars branch below creates for a
          // declared-but-unbound local, and read back by reduceExpr's
          // bit_select case.  The flat path below took the variable's
          // typespec -- the ELEMENT's `[57:0]` -- for the whole array, wrote
          // one bit at position `index` per element assignment and read the
          // element back as that one bit, so `st[0] ^ st[1]` folded to 1
          // (verilog-ethernet's lfsr_mask and every constant function that
          // stages a table in a local array).
          if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_var &&
              param_assigns) {
            param_assign *pa = nullptr;
            for (param_assign *p : *param_assigns) {
              if (p->Lhs() && p->Lhs()->VpiName() == lhsname && p->Rhs() &&
                  p->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_expr) {
                pa = p;
                break;
              }
            }
            if (pa == nullptr) {
              pa = s.MakeParam_assign();
              array_expr *array = s.MakeArray_expr();
              array->Exprs(s.MakeExprVec());
              pa->Rhs(array);
              parameter *param = s.MakeParameter();
              param->VpiName(lhsname);
              pa->Lhs(param);
              param_assigns->push_back(pa);
            }
            VectorOfexpr *values = ((array_expr *)pa->Rhs())->Exprs();
            uint64_t slot = index;
            int64_t alo = 0, ahi = 0;
            if (unpackedArrayBounds(*this, object, inst, lhsexp, muteError, alo,
                                    ahi)) {
              bool sinv = false;
              int64_t sidx = get_value(
                  sinv,
                  reduceExpr(sel->VpiIndex(), sinv, inst, lhsexp, muteError));
              if (sinv) return false;
              int64_t sl = unpackedSlot(sidx, alo, ahi);
              // LRM 7.4.6: a write to an out-of-range element is ignored.
              if (sl < 0) return false;
              slot = (uint64_t)sl;
            }
            if (values->size() <= slot) values->resize(slot + 1);
            (*values)[slot] = rhsexp;
            return false;
          }

          for (VectorOfparam_assign::iterator itr = param_assigns->begin();
               itr != param_assigns->end(); itr++) {
            if ((*itr)->Lhs()->VpiName() == lhsname) {
              prevRhs = (*itr)->Rhs();
              param_assigns->erase(itr);
              break;
            }
          }
          std::string lhsbinary;
          const typespec *tps = nullptr;
          if (const expr *elhs = any_cast<const expr *>(object)) {
            if (const ref_typespec *rt = elhs->Typespec()) {
              tps = rt->Actual_typespec();
            }
          }
          uint64_t si = size(tps, invalidValue, inst, lhsexp, true, muteError);
          if (prevRhs &&
              prevRhs->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
            const constant *prev = (constant *)prevRhs;
            if (prev->VpiConstType() == vpiBinaryConst) {
              std::string_view val = prev->VpiValue();
              val.remove_prefix(std::string_view("BIN:").length());
              lhsbinary = val;
            } else {
              lhsbinary = NumUtils::toBinary(static_cast<int32_t>(si),
                                             get_uvalue(invalidValue, prev));
            }
            std::reverse(lhsbinary.begin(), lhsbinary.end());
          } else {
            for (uint32_t i = 0; i < si; i++) {
              lhsbinary += "x";
            }
          }

          // Pad an undersized previous value to the declared width — a
          // caller-frame local with the same name (get_conv_lane_int_formats'
          // 4-bit `res` shadowing get_conv_lane_formats' 5-bit `res`) loads a
          // short string, the top windex write lands outside it and drops
          // silently (fpnew: the FP32 term of every CONV lane's int-format
          // mask, CONV_INT_FORMATS 1101 instead of 1111).
          while (lhsbinary.size() < si) lhsbinary += 'x';

          int64_t size_rhs = ((constant *)rhsexp)->VpiSize();
          if ((wordSize != 1) && (((int64_t)wordSize) < size_rhs))
            size_rhs = wordSize;
          // Plain 1-D vector target: each bit-select writes exactly ONE
          // bit, positioned per the declared range (an ascending [0:N]
          // range puts index 0 at the MSB).  Without this, a folded RHS
          // (a UINT from `&&`/compare, VpiSize 64) landed only index 0
          // and spilled past the vector for every other index, and
          // ascending vectors wrote mirrored bit positions (fpnew's
          // `res[fmt] = cfg[fmt] && ...` in get_conv_lane_formats).
          uint64_t windex = index;
          {
            VectorOfrange *wrgs = nullptr;
            if (tps) {
              if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
                auto *lt = (const logic_typespec *)tps;
                if (!lt->Elem_typespec()) wrgs = lt->Ranges();
              } else if (tps->UhdmType() ==
                         UHDM_OBJECT_TYPE::uhdmbit_typespec) {
                wrgs = ((const bit_typespec *)tps)->Ranges();
              } else if (tps->UhdmType() ==
                         UHDM_OBJECT_TYPE::uhdmint_typespec) {
                wrgs = ((const int_typespec *)tps)->Ranges();
              }
            }
            if (wrgs && wrgs->size() == 1) {
              bool rinv = false;
              int64_t wl =
                  get_value(rinv, reduceExpr(wrgs->at(0)->Left_expr(), rinv,
                                             inst, lhsexp, muteError));
              int64_t wr =
                  get_value(rinv, reduceExpr(wrgs->at(0)->Right_expr(), rinv,
                                             inst, lhsexp, muteError));
              if (!rinv) {
                size_rhs = 1;
                int64_t wi =
                    (wl < wr) ? (wr - (int64_t)index) : ((int64_t)index - wr);
                windex = (wi < 0) ? (uint64_t)si : (uint64_t)wi;
              }
            }
          }
          std::string tobinary = NumUtils::toBinary(size_rhs, valUI);
          std::reverse(tobinary.begin(), tobinary.end());
          for (int32_t i = 0; i < size_rhs; i++) {
            if ((((windex * size_rhs) + i) < si) &&
                (((windex * size_rhs) + i) < lhsbinary.size())) {
              char newc = tobinary[i];
              // Compound assignment (`res[i] |= term`): fold the previous
              // bit in — the plain overwrite made each accumulate-loop
              // iteration clobber the earlier ones (fpnew_pkg::
              // get_conv_lane_int_formats kept only its last iteration).
              char oldc = lhsbinary[(windex * size_rhs) + i];
              if (oldc == '0' || oldc == '1') {
                int ob = (oldc == '1');
                int nb = (newc == '1');
                switch (opType) {
                  case vpiBitOrOp:
                    newc = (ob | nb) ? '1' : '0';
                    break;
                  case vpiBitAndOp:
                    newc = (ob & nb) ? '1' : '0';
                    break;
                  case vpiBitXorOp:
                    newc = (ob ^ nb) ? '1' : '0';
                    break;
                  default:
                    break;
                }
              }
              lhsbinary[(windex * size_rhs) + i] = newc;
            }
          }
          std::reverse(lhsbinary.begin(), lhsbinary.end());
          c = s.MakeConstant();
          c->VpiValue("BIN:" + lhsbinary);
          c->VpiDecompile(lhsbinary);
          c->VpiSize(static_cast<int32_t>(lhsbinary.size()));
          c->VpiConstType(vpiBinaryConst);

          ref_typespec *rt = s.MakeRef_typespec();
          rt->Actual_typespec(const_cast<typespec *>(tps));
          rt->VpiParent(c);
          c->Typespec(rt);
        } else {
          std::map<std::string, const typespec *>::iterator itr =
              local_vars.find(std::string(lhs));
          if (itr != local_vars.end()) {
            if (const typespec *tps = itr->second) {
              if (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmarray_typespec) {
                param_assign *pa = s.MakeParam_assign();
                param_assigns->push_back(pa);
                array_expr *array = s.MakeArray_expr();
                VectorOfexpr *values = s.MakeExprVec();
                values->resize(index + 1);
                (*values)[index] = rhsexp;
                array->Exprs(values);
                pa->Rhs(array);
                parameter *param = s.MakeParameter();
                param->VpiName(lhsname);
                pa->Lhs(param);
                return false;
              }
            }
          }
        }
      } else if (lhsexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmhier_path) {
        hier_path *path = (hier_path *)lhsexp;
        expr *object = (expr *)decodeHierPath(path, invalidValue, inst, lhsexp,
                                              ReturnType::MEMBER);
        if (object) {
          if (object->UhdmType() == UHDM_OBJECT_TYPE::uhdmtypespec_member) {
            typespec_member *tmp = (typespec_member *)object;
            tmp->Actual_value(rhsexp);
            spliceMemberIntoWhole(this, s, inst, path, rhsexp, muteError);
            return false;
          }
        }
      } else {
        for (VectorOfparam_assign::iterator itr = param_assigns->begin();
             itr != param_assigns->end(); itr++) {
          if ((*itr)->Lhs()->VpiName() == lhsname) {
            prevRhs = (*itr)->Rhs();
            param_assigns->erase(itr);
            break;
          }
        }
      }
      if (opType == vpiAddOp) {
        uint64_t prevVal = get_uvalue(invalidValue, (expr *)prevRhs);
        uint64_t newVal = valUI + prevVal;
        c->VpiValue("UINT:" + std::to_string(newVal));
        c->VpiDecompile(std::to_string(newVal));
        c->VpiConstType(vpiUIntConst);
      } else if (opType == vpiSubOp) {
        int64_t prevVal = get_value(invalidValue, (expr *)prevRhs);
        int64_t newVal = prevVal - valI;
        c->VpiValue("INT:" + std::to_string(newVal));
        c->VpiDecompile(std::to_string(newVal));
        c->VpiConstType(vpiIntConst);
      } else if (opType == vpiMultOp) {
        int64_t prevVal = get_value(invalidValue, (expr *)prevRhs);
        int64_t newVal = prevVal * valI;
        c->VpiValue("INT:" + std::to_string(newVal));
        c->VpiDecompile(std::to_string(newVal));
        c->VpiConstType(vpiIntConst);
      } else if (opType == vpiDivOp) {
        int64_t prevVal = get_value(invalidValue, (expr *)prevRhs);
        int64_t newVal = valI ? wrapSDiv(prevVal, valI) : 0;
        c->VpiValue("INT:" + std::to_string(newVal));
        c->VpiDecompile(std::to_string(newVal));
        c->VpiConstType(vpiIntConst);
      }
      if ((c->VpiSize() == -1) && (c->VpiConstType() == vpiBinaryConst)) {
        bool tmpInvalidValue = false;
        uint64_t size = ExprEval::size(lhsexp, tmpInvalidValue, inst, scope_exp,
                                       true, true);
        if (tmpInvalidValue) {
          std::map<std::string, const typespec *>::iterator itr =
              local_vars.find(std::string(lhs));
          if (itr != local_vars.end()) {
            if (const typespec *tps = itr->second) {
              tmpInvalidValue = false;
              size = ExprEval::size(tps, tmpInvalidValue, inst, scope_exp, true,
                                    true);
            }
          }
        }
        if (!tmpInvalidValue) {
          std::string bval;
          if (valUI) {
            for (uint32_t i = 0; i < size; i++) bval += "1";
          } else {
            bval = NumUtils::toBinary(size, valUI);
          }
          c->VpiValue("BIN:" + bval);
          c->VpiDecompile(bval);
          c->VpiSize(size);
        }
      }
      // Attach the variable's declared typespec to the stored constant: a
      // later member select on the whole-value (`res.exp_bits` after
      // `res = '0` in fpnew_pkg::super_format) reaches
      // hierarchicalSelector's constant branch, which needs the struct
      // typespec to slice the member — without it the read returned null,
      // the RHS reduce went invalid, and the function's result stamped 0.
      if (c->Typespec() == nullptr) {
        const typespec *lts = nullptr;
        auto lv_it2 = local_vars.find(std::string(lhsname));
        if (lv_it2 != local_vars.end()) lts = lv_it2->second;
        if (lts == nullptr) {
          if (const expr *le = any_cast<const expr *>(lhsexp)) {
            if (le->Typespec()) lts = le->Typespec()->Actual_typespec();
          }
        }
        if (lts) {
          ref_typespec *rtc = s.MakeRef_typespec();
          rtc->Actual_typespec(const_cast<typespec *>(lts));
          rtc->VpiParent(c);
          c->Typespec(rtc);
        }
      }
      param_assign *pa = s.MakeParam_assign();
      pa->Rhs(c);
      parameter *param = s.MakeParameter();
      param->VpiName(lhsname);
      pa->Lhs(param);
      param_assigns->push_back(pa);
    }
  }
  if (invalidValueI && invalidValueD && invalidValueB && (!opRhs)) {
    invalidValue = true;
  }
  return invalidValue;
}

void ExprEval::evalBlock_(std::string_view funcName, Scopes &scopes,
                          bool &invalidValue, bool &continue_flag,
                          bool &break_flag, bool &return_flag,
                          VectorOfvariables *variables, VectorOfany *stmts,
                          std::map<std::string, const typespec *> &local_vars,
                          bool muteError) {
  // Variables declared in this block must shadow any same-named
  // outer variable.  `param_assigns` (where setValueInInstance stores
  // values) is keyed by name only — without explicit save/restore the
  // inner block's write would overwrite the outer scope's binding.
  VectorOfparam_assign *param_assigns = nullptr;
  if (const scope *spe = any_cast<const scope *>(scopes.back()))
    param_assigns = spe->Param_assigns();

  std::vector<param_assign *> saved_outer;
  std::vector<std::pair<std::string, const typespec *>> saved_local;
  if (variables && param_assigns) {
    for (auto var : *variables) {
      std::string_view vn = var->VpiName();
      // Save and remove any outer param_assign with the same name.
      for (auto itr = param_assigns->begin(); itr != param_assigns->end();
           ++itr) {
        if ((*itr)->Lhs() && (*itr)->Lhs()->VpiName() == vn) {
          saved_outer.push_back(*itr);
          param_assigns->erase(itr);
          break;
        }
      }
      // Save and remove any outer local_vars entry.
      auto lv_it = local_vars.find(std::string(vn));
      if (lv_it != local_vars.end()) {
        saved_local.emplace_back(lv_it->first, lv_it->second);
        local_vars.erase(lv_it);
      }
      if (const ref_typespec *rt = var->Typespec())
        local_vars.emplace(vn, rt->Actual_typespec());
    }
  }

  if (stmts) {
    for (auto bst : *stmts) {
      evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
               return_flag, scopes.back(), bst, local_vars, muteError);
      if (continue_flag || break_flag || return_flag ||
          !m_disableTarget.empty())
        break;
    }
  }

  // Restore outer-scope param_assigns and local_vars.
  if (variables && param_assigns) {
    for (auto var : *variables) {
      std::string_view vn = var->VpiName();
      for (auto itr = param_assigns->begin(); itr != param_assigns->end();
           ++itr) {
        if ((*itr)->Lhs() && (*itr)->Lhs()->VpiName() == vn) {
          param_assigns->erase(itr);
          break;
        }
      }
      local_vars.erase(std::string(vn));
    }
    for (auto pa : saved_outer) param_assigns->push_back(pa);
    for (auto &kv : saved_local) local_vars.emplace(kv.first, kv.second);
  }
}

// Does `e` contain a HIERARCHICAL PATH (`cfg.size_x`) anywhere?  This is the
// only shape that the parent-statement lookup in reduceStmtExpr can help --
// decodeHierPath is what needs to walk UP from the statement to find a struct
// formal -- so everything else must keep the cheap lookup and never pay for a
// retry.  rggen's constant functions (rggen_or_reducer's `while` loop over
// `list[list_index]`, rggen_mux) contain no hier_path at all and return a
// whole packed array, so an unconditional retry fired on every iteration of
// every call: that is what took #1163 from 4.7 s / 396 MB to a bad_alloc at
// 30-40 GB and got it reverted in #1165.
static bool exprHasHierPath(const any *e, int depth = 0) {
  if (!e || depth > 16) return false;
  switch (e->UhdmType()) {
    case UHDM_OBJECT_TYPE::uhdmhier_path:
      return true;
    case UHDM_OBJECT_TYPE::uhdmbit_select:
      return exprHasHierPath(((const bit_select *)e)->VpiIndex(), depth + 1);
    case UHDM_OBJECT_TYPE::uhdmpart_select: {
      const part_select *ps = (const part_select *)e;
      return exprHasHierPath(ps->Left_range(), depth + 1) ||
             exprHasHierPath(ps->Right_range(), depth + 1);
    }
    case UHDM_OBJECT_TYPE::uhdmindexed_part_select: {
      const indexed_part_select *ps = (const indexed_part_select *)e;
      return exprHasHierPath(ps->Base_expr(), depth + 1) ||
             exprHasHierPath(ps->Width_expr(), depth + 1);
    }
    case UHDM_OBJECT_TYPE::uhdmvar_select: {
      const var_select *vs = (const var_select *)e;
      if (vs->Exprs())
        for (auto x : *vs->Exprs())
          if (exprHasHierPath(x, depth + 1)) return true;
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      const operation *op = (const operation *)e;
      if (op->Operands())
        for (auto x : *op->Operands())
          if (exprHasHierPath(x, depth + 1)) return true;
      return false;
    }
    case UHDM_OBJECT_TYPE::uhdmfunc_call:
    case UHDM_OBJECT_TYPE::uhdmsys_func_call: {
      const tf_call *c = (const tf_call *)e;
      if (c->Tf_call_args())
        for (auto x : *c->Tf_call_args())
          if (exprHasHierPath(x, depth + 1)) return true;
      return false;
    }
    default:
      return false;
  }
}

expr *ExprEval::reduceStmtExpr(const any *object, bool &invalidValue,
                               const any *inst, const any *stmt,
                               bool muteErrors) {
  // A constant function's condition and return expressions have always been
  // reduced with NO parent statement, while the assignment cases pass the
  // statement itself.  The parent expression is what decodeHierPath's
  // getObject walks UP from -- through the begin blocks to the function,
  // whose Io_decls hold the formal -- so a hierarchical path over a struct
  // FORMAL (`return cfg.size_x`, `if (cfg.size_x >= 2)`) resolved in an
  // assignment's RHS and nowhere else.  taichi-ishitani/tnoc's width helpers
  // are written exactly that way, so `HEADER_FLITS == 1` saw no value and the
  // packet serializer elaborated the wrong generate branch.
  //
  // Passing the statement UNCONDITIONALLY is what #1163 did, and it was
  // reverted in #1165: the evaluator then re-walks the enclosing scopes on
  // every reduction, which took Surelog's rggen test (constant functions with
  // while loops in rggen_or_reducer / rggen_mux) from 4.7 s and 396 MB to a
  // std::bad_alloc at 30-40 GB.  So keep the cheap lookup as the FIRST try
  // and pay for the walk only when it yields no constant -- every expression
  // that folds today takes the fast path and nothing re-walks per iteration.
  if (!exprHasHierPath(object)) {
    return reduceExpr(object, invalidValue, inst, nullptr, muteErrors);
  }
  bool firstInvalid = invalidValue;
  expr *res = reduceExpr(object, firstInvalid, inst, nullptr, muteErrors);
  if (!firstInvalid && res &&
      res->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
    invalidValue = firstInvalid;
    return res;
  }
  bool retryInvalid = invalidValue;
  if (expr *retry = reduceExpr(object, retryInvalid, inst, stmt, muteErrors)) {
    if (!retryInvalid && retry->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant) {
      invalidValue = retryInvalid;
      return retry;
    }
  }
  invalidValue = firstInvalid;
  return res;
}

void ExprEval::evalStmt(std::string_view funcName, Scopes &scopes,
                        bool &invalidValue, bool &continue_flag,
                        bool &break_flag, bool &return_flag, const any *inst,
                        const any *stmt,
                        std::map<std::string, const typespec *> &local_vars,
                        bool muteError) {
  if (invalidValue) {
    return;
  }
  Serializer &s = *inst->GetSerializer();
  UHDM_OBJECT_TYPE stt = stmt->UhdmType();
  switch (stt) {
    case UHDM_OBJECT_TYPE::uhdmcase_stmt: {
      case_stmt *st = (case_stmt *)stmt;
      expr *cond = (expr *)st->VpiCondition();
      int64_t val = get_value(
          invalidValue,
          reduceExpr(cond, invalidValue, scopes.back(), nullptr, muteError));
      for (case_item *item : *st->Case_items()) {
        if (VectorOfany *exprs = item->VpiExprs()) {
          bool done = false;
          for (any *exp : *exprs) {
            int64_t vexp = get_value(
                invalidValue, reduceExpr(exp, invalidValue, scopes.back(),
                                         nullptr, muteError));
            if (val == vexp) {
              evalStmt(funcName, scopes, invalidValue, continue_flag,
                       break_flag, return_flag, scopes.back(), item->Stmt(),
                       local_vars, muteError);
              done = true;
              break;
            }
          }
          if (done) break;
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmif_else: {
      if_else *st = (if_else *)stmt;
      expr *cond = (expr *)st->VpiCondition();
      int64_t val = get_value(
          invalidValue,
          reduceStmtExpr(cond, invalidValue, scopes.back(), stmt, muteError));
      if (val > 0) {
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), st->VpiStmt(), local_vars,
                 muteError);
      } else {
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), st->VpiElseStmt(), local_vars,
                 muteError);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmif_stmt: {
      if_stmt *st = (if_stmt *)stmt;
      expr *cond = (expr *)st->VpiCondition();
      int64_t val = get_value(
          invalidValue,
          reduceStmtExpr(cond, invalidValue, scopes.back(), stmt, muteError));
      if (val > 0) {
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), st->VpiStmt(), local_vars,
                 muteError);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbegin: {
      begin *st = (begin *)stmt;
      evalBlock_(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, st->Variables(), st->Stmts(), local_vars,
                 muteError);
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmnamed_begin: {
      named_begin *st = (named_begin *)stmt;
      evalBlock_(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, st->Variables(), st->Stmts(), local_vars,
                 muteError);
      // `disable <this block>` ends here: execution resumes after the block
      // (for a loop's body block that is the next iteration).
      if (!m_disableTarget.empty() && m_disableTarget == st->VpiName())
        m_disableTarget.clear();
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmassignment: {
      assignment *st = (assignment *)stmt;
      const std::string_view lhs = st->Lhs()->VpiName();
      expr *lhsexp = st->Lhs();
      const expr *rhs = st->Rhs<expr>();
      expr *rhsexp =
          reduceExpr(rhs, invalidValue, scopes.back(), st, muteError);
      invalidValue =
          setValueInInstance(lhs, lhsexp, rhsexp, invalidValue, s, inst, stmt,
                             local_vars, st->VpiOpType(), muteError);
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmassign_stmt: {
      assign_stmt *st = (assign_stmt *)stmt;
      const std::string_view lhs = st->Lhs()->VpiName();
      expr *lhsexp = st->Lhs();
      const expr *rhs = st->Rhs();
      expr *rhsexp =
          reduceExpr(rhs, invalidValue, scopes.back(), nullptr, muteError);
      invalidValue = setValueInInstance(lhs, lhsexp, rhsexp, invalidValue, s,
                                        inst, stmt, local_vars, 0, muteError);
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmrepeat: {
      repeat *st = (repeat *)stmt;
      const expr *cond = st->VpiCondition();
      expr *rcond =
          reduceExpr((expr *)cond, invalidValue, scopes.back(), nullptr);
      int64_t val = get_value(
          invalidValue,
          reduceExpr(rcond, invalidValue, scopes.back(), nullptr, muteError));
      if (invalidValue == false) {
        for (int32_t i = 0; i < val; i++) {
          evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                   return_flag, scopes.back(), st->VpiStmt(), local_vars,
                   muteError);
          if (invalidValue || return_flag || !m_disableTarget.empty()) break;
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmfor_stmt: {
      for_stmt *st = (for_stmt *)stmt;
      if (const any *stmt = st->VpiForInitStmt()) {
        if (stmt->UhdmType() == UHDM_OBJECT_TYPE::uhdmassignment) {
          assignment *assign = (assignment *)stmt;
          if (const ref_typespec *rt = assign->Lhs()->Typespec()) {
            local_vars.emplace(assign->Lhs()->VpiName(), rt->Actual_typespec());
          }
        }
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), st->VpiForInitStmt(), local_vars,
                 muteError);
      }
      if (st->VpiForInitStmts()) {
        for (auto s : *st->VpiForInitStmts()) {
          if (s->UhdmType() == UHDM_OBJECT_TYPE::uhdmassignment) {
            assignment *assign = (assignment *)s;
            if (const ref_typespec *rt = assign->Lhs()->Typespec()) {
              local_vars.emplace(assign->Lhs()->VpiName(),
                                 rt->Actual_typespec());
            }
          }
          evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                   return_flag, scopes.back(), s, local_vars, muteError);
        }
      }
      while (1) {
        expr *cond = (expr *)st->VpiCondition();
        if (cond) {
          int64_t val = get_value(invalidValue,
                                  reduceExpr(cond, invalidValue, scopes.back(),
                                             nullptr, muteError));
          if (val == 0) {
            break;
          }
          if (invalidValue) break;
        }
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), st->VpiStmt(), local_vars,
                 muteError);
        if (invalidValue) break;
        if (continue_flag) {
          continue_flag = false;
          continue;
        }
        if (break_flag) {
          break_flag = false;
          break;
        }
        if (return_flag || !m_disableTarget.empty()) {
          break;
        }
        if (st->VpiForIncStmt()) {
          evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                   return_flag, scopes.back(), st->VpiForIncStmt(), local_vars,
                   muteError);
        }
        if (invalidValue) break;
        if (st->VpiForIncStmts()) {
          for (auto s : *st->VpiForIncStmts()) {
            evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                     return_flag, scopes.back(), s, local_vars, muteError);
          }
        }
        if (invalidValue) break;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmreturn_stmt: {
      return_stmt *st = (return_stmt *)stmt;
      if (const expr *cond = st->VpiCondition()) {
        expr *rhsexp =
            reduceStmtExpr(cond, invalidValue, scopes.back(), stmt, muteError);
        ref_obj *lhsexp = s.MakeRef_obj();
        lhsexp->VpiName(funcName);
        invalidValue =
            setValueInInstance(funcName, lhsexp, rhsexp, invalidValue, s, inst,
                               stmt, local_vars, 0, muteError);
        return_flag = true;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmwhile_stmt: {
      while_stmt *st = (while_stmt *)stmt;
      if (const expr *cond = st->VpiCondition()) {
        while (1) {
          int64_t val = get_value(invalidValue,
                                  reduceExpr(cond, invalidValue, scopes.back(),
                                             nullptr, muteError));
          if (invalidValue) break;
          if (val == 0) {
            break;
          }
          evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                   return_flag, scopes.back(), st->VpiStmt(), local_vars,
                   muteError);
          if (invalidValue) break;
          if (continue_flag) {
            continue_flag = false;
            continue;
          }
          if (break_flag) {
            break_flag = false;
            break;
          }
          if (return_flag || !m_disableTarget.empty()) {
            break;
          }
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmdo_while: {
      do_while *st = (do_while *)stmt;
      if (const expr *cond = st->VpiCondition()) {
        while (1) {
          evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                   return_flag, scopes.back(), st->VpiStmt(), local_vars,
                   muteError);
          if (invalidValue) break;
          if (continue_flag) {
            continue_flag = false;
            continue;
          }
          if (break_flag) {
            break_flag = false;
            break;
          }
          if (return_flag || !m_disableTarget.empty()) {
            break;
          }
          int64_t val = get_value(invalidValue,
                                  reduceExpr(cond, invalidValue, scopes.back(),
                                             nullptr, muteError));
          if (invalidValue) break;
          if (val == 0) {
            break;
          }
        }
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmforever_stmt: {
      // `forever` in a constant function: left by `disable`, `break` or
      // `return` (ivtest constfunc10).  A body that never leaves it would
      // hang elaboration, so it is bounded like any runaway loop.
      forever_stmt *st = (forever_stmt *)stmt;
      const any *body = st->VpiStmt();
      if (body == nullptr) {
        invalidValue = true;
        break;
      }
      for (uint64_t iter = 0;; ++iter) {
        if (iter >= (1u << 20)) {
          invalidValue = true;
          break;
        }
        evalStmt(funcName, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, scopes.back(), body, local_vars, muteError);
        if (invalidValue) break;
        if (continue_flag) {
          continue_flag = false;
          continue;
        }
        if (break_flag) {
          break_flag = false;
          break;
        }
        if (return_flag || !m_disableTarget.empty()) break;
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmsys_func_call: {
      // A display / message system task in a constant function has no
      // effect on its value and is ignored at elaboration (LRM 13.4.3;
      // ivtest constfunc13's `$display("case = %d", lookup1)`).  Anything
      // else stays unevaluable.
      const std::string_view n = stmt->VpiName();
      static constexpr std::string_view kIgnored[] = {
          "$display", "$displayb", "$displayo", "$displayh",
          "$write",   "$writeb",   "$writeo",   "$writeh",
          "$strobe",  "$monitor",  "$info",     "$warning"};
      bool ignored = false;
      for (std::string_view k : kIgnored) ignored = ignored || (n == k);
      if (!ignored) invalidValue = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmcontinue_stmt: {
      continue_flag = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmbreak_stmt: {
      break_flag = true;
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmdisable: {
      // `disable <block>` (LRM 9.6.2) in a constant function: unwind to the
      // end of the named block -- or out of the function, for
      // `disable <function>` (ivtest constfunc9 / constfunc10 / constfunc13).
      // Every block and loop stops while m_disableTarget is set.
      const disable *d = (const disable *)stmt;
      std::string_view target;
      if (const any *e = d->VpiExpr()) target = e->VpiName();
      if (target.empty()) {
        invalidValue = true;
        break;
      }
      if (target == funcName) {
        return_flag = true;
      } else {
        m_disableTarget = std::string(target);
      }
      break;
    }
    case UHDM_OBJECT_TYPE::uhdmoperation: {
      operation *op = (operation *)stmt;
      // ++, -- ops
      reduceExpr(op, invalidValue, scopes.back(), nullptr, muteError);
      break;
    }
    default: {
      invalidValue = true;
      if (muteError == false && m_muteError == false) {
        const std::string errMsg(inst->VpiName());
        s.GetErrorHandler()(ErrorType::UHDM_UNSUPPORTED_STMT, errMsg, stmt,
                            nullptr);
      }
      break;
    }
  }
}

expr *ExprEval::evalFunc(function *func, std::vector<any *> *args,
                         bool &invalidValue, const any *inst, any *pexpr,
                         bool muteError) {
  if (func == nullptr) {
    invalidValue = true;
    return nullptr;
  }
  Serializer &s = *func->GetSerializer();
  const std::string_view name = func->VpiName();
  // set internal scope stack
  Scopes scopes;
  module_inst *modinst = s.MakeModule_inst();
  modinst->VpiParent((any *)inst);
  // The locals and formals of `func` have their values in `modinst`.
  const FuncFrameGuard frame(modinst);
  if (const instance *pack = func->Instance()) {
    modinst->Task_funcs(pack->Task_funcs());
    modinst->Parameters(pack->Parameters());
  }
  VectorOfparam_assign *param_assigns = nullptr;
  if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmgen_scope_array) {
  } else if (inst && inst->UhdmType() == UHDM_OBJECT_TYPE::uhdmdesign) {
    param_assigns = ((design *)inst)->Param_assigns();
  } else if (const scope *spe = any_cast<const scope *>(inst)) {
    param_assigns = spe->Param_assigns();
  }
  std::map<std::string, const typespec *> vars;
  if (param_assigns) {
    modinst->Param_assigns(s.MakeParam_assignVec());
    for (auto p : *param_assigns) {
      // Scope setup only: this clone exists to populate the name->typespec
      // map below (from p->Lhs()); the cloned Rhs is never read here.  Cloning
      // a struct-typed param whose Rhs is a const-function call (e.g.
      // `CVA6Cfg = build_config(cva6_cfg)`) can re-enter the function's result
      // typespec whose members carry not-yet-evaluated struct-arg field refs
      // (`CVA6Cfg.NrNonIdempotentRules`), which are unreachable in this
      // detached clone.  Those are internal artifacts, not user errors, so
      // always mute this scope-setup clone (real param errors are reported by
      // the actual parameter elaboration).
      ElaboratorContext elaboratorContext(&s, false, /*muteErrors=*/true);
      any *pp = clone_tree(p, &elaboratorContext);
      modinst->Param_assigns()->push_back((param_assign *)pp);
      const typespec *tps = nullptr;
      if (const expr *lhs = any_cast<const expr *>(p->Lhs())) {
        if (const ref_typespec *rt = lhs->Typespec()) {
          tps = rt->Actual_typespec();
        }
      }
      vars.emplace(std::string(p->Lhs()->VpiName()), tps);
    }
  }
  // Omitted trailing arguments take their DEFAULT value (IEEE 1800-2023
  // 13.5.3): `function int g(int p, int q = 3)` called as `g(1)`.  Without
  // this `q` stayed unbound and a constant call folded to the body's
  // expression over the formals (`p + q`), which no reader can evaluate.  A
  // default is evaluated in the scope that CONTAINS the subroutine, so it is
  // reduced in `inst`, where a name it shares with an earlier formal still
  // means the outer declaration.
  std::vector<any *> argsWithDefaults;
  if (func->Io_decls() &&
      (args == nullptr || args->size() < func->Io_decls()->size())) {
    if (args) argsWithDefaults = *args;
    for (size_t k = argsWithDefaults.size(); k < func->Io_decls()->size();
         k++) {
      io_decl *io = func->Io_decls()->at(k);
      if (io->Expr() == nullptr) break;
      bool defInvalid = false;
      expr *def = reduceExpr((any *)io->Expr(), defInvalid, inst, pexpr, true);
      argsWithDefaults.push_back((def && !defInvalid) ? (any *)def
                                                      : (any *)io->Expr());
    }
    args = &argsWithDefaults;
  }
  // The values of the arguments, while each is a constant or a reference.
  std::string callKey;
  bool callKeyed = true;
  // set args
  if (func->Io_decls()) {
    uint32_t index = 0;
    for (auto io : *func->Io_decls()) {
      if (args && (index < args->size())) {
        const std::string_view ioname = io->VpiName();
        if (io->Typespec() == nullptr) {
          ref_typespec *rt = s.MakeRef_typespec();
          rt->VpiParent(io);
          io->Typespec(rt);
        }
        if (io->Typespec()->Actual_typespec() == nullptr) {
          io->Typespec()->Actual_typespec(s.MakeLogic_typespec());
        }
        typespec *tps = io->Typespec()->Actual_typespec();
        vars.emplace(ioname, tps);
        expr *ioexp = (expr *)args->at(index);
        if (expr *exparg =
                reduceExpr(ioexp, invalidValue, modinst, pexpr, muteError)) {
          // A NON-constant argument that still mentions one of this
          // function's formals (`outer(inner(x))`, both formals `g`: inner
          // reduces to `{g[0], g[1]}`) cannot be bound by name — the body's
          // `g` would resolve to an expression containing `g`.  Not a
          // compile-time value: stop here.
          // (A BARE ref_obj to a same-named formal is fine: getValue returns
          // the param_assign Rhs without re-reducing it, so no loop — and
          // the historical behaviour, incl. the typespec annotations evalFunc
          // leaves on the body, is kept for that common `f(value)` shape.)
          // Only when the argument IS a nested function call: the leaked
          // names are the nested callee's formals, which have no meaning in
          // this scope.  A select / operation over this caller's own
          // variables (`sbox4_8bit(state_in[0 +: 8])` with state_in bound in
          // the caller) resolves through the scope chain as before.
          if (exparg->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant &&
              ioexp->UhdmType() == UHDM_OBJECT_TYPE::uhdmfunc_call) {
            const func_call *nested = (const func_call *)ioexp;
            const function *nfunc = nullptr;
            if (task_func *tf = getTaskFunc(nested->VpiName(), inst))
              nfunc = any_cast<const function *>(tf);
            bool selfRef = false;
            if (nfunc && nfunc->Io_decls()) {
              for (auto io2 : *nfunc->Io_decls())
                if (exprRefsName(exparg, io2->VpiName())) {
                  selfRef = true;
                  break;
                }
            } else {
              for (auto io2 : *func->Io_decls())
                if (exprRefsName(exparg, io2->VpiName())) {
                  selfRef = true;
                  break;
                }
            }
            if (selfRef) {
              invalidValue = true;
              return nullptr;
            }
          }
          // The argument itself, when it does not reduce (a VHDL object:
          // `rs(s, l, r)`), is the caller's: it keeps its own type, which
          // the formal's unconstrained one would replace.
          const bool callersOwn =
              exparg == ioexp && inVhdlUnit(func, inst) &&
              exparg->UhdmType() != UHDM_OBJECT_TYPE::uhdmconstant;
          if (!callersOwn && exparg->Typespec() == nullptr) {
            ref_typespec *crt = s.MakeRef_typespec();
            crt->VpiParent(exparg);
            exparg->Typespec(crt);
          }
          if (!callersOwn && exparg->Typespec())
            exparg->Typespec()->Actual_typespec(tps);
          // Truncate the constant argument to the formal parameter's
          // declared width so the in-function value reflects the
          // truncated (1-bit / 5-bit / etc.) view of the argument.
          // Without this, `function f; input reg signed inp; ...
          // f = inp;` reads `inp` as the full-width argument constant
          // (e.g. 64-bit `1`) instead of the 1-bit signed value
          // (`1` → -1), and a subsequent assignment to a wider return
          // type fails to sign-extend correctly
          // (yosys/tests/verilog/func_typename_ret.sv gold module).
          if (exparg->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant && tps &&
              tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_typespec) {
            bool sz_invalid = false;
            uint64_t formal_w =
                size(tps, sz_invalid, modinst, pexpr, true, true);
            constant *cexp = (constant *)exparg;
            if (!sz_invalid && formal_w > 0 &&
                cexp->VpiConstType() != vpiBinaryConst &&
                static_cast<uint64_t>(cexp->VpiSize()) > formal_w) {
              bool gv_invalid = false;
              int64_t v = get_value(gv_invalid, cexp);
              if (!gv_invalid) {
                uint64_t mask = NumUtils::getMask(formal_w);
                int64_t truncated = v & mask;
                logic_typespec *ltps2 = (logic_typespec *)tps;
                if (ltps2->VpiSigned() && formal_w < 64) {
                  int64_t msb = (truncated >> (formal_w - 1)) & 1;
                  if (msb) {
                    // Sign-extend so subsequent assignment to a wider
                    // LHS uses the negative value.
                    truncated |= ~mask;
                  }
                }
                if (ltps2->VpiSigned()) {
                  cexp->VpiValue("INT:" + std::to_string(truncated));
                  cexp->VpiConstType(vpiIntConst);
                } else {
                  cexp->VpiValue("UINT:" + std::to_string(static_cast<uint64_t>(
                                               truncated)));
                  cexp->VpiConstType(vpiUIntConst);
                }
                cexp->VpiDecompile(std::to_string(truncated));
                cexp->VpiSize(static_cast<int32_t>(formal_w));
              }
            }
          }
          if (callKeyed) {
            if (const constant *ck = any_cast<const constant *>(exparg)) {
              callKey.append("c:").append(ck->VpiValue()).append(":");
              callKey.append(std::to_string(ck->VpiSize()));
            } else if (const ref_obj *rk = any_cast<const ref_obj *>(exparg)) {
              // VpiName, not VpiFullName: that one is computed and kept on
              // first read, from wherever the reference hangs at that time.
              callKey.append("r:").append(rk->VpiName());
              callKey.append(":").append(std::to_string(
                  reinterpret_cast<uintptr_t>(rk->Actual_group())));
            } else {
              callKeyed = false;
            }
            callKey.push_back(';');
          }
          std::map<std::string, const typespec *> local_vars;
          invalidValue =
              setValueInInstance(ioname, io, exparg, invalidValue, s, modinst,
                                 func, local_vars, 0, muteError);
        } else {
          callKeyed = false;
        }
      }
      index++;
    }
  }
  // A call of a function with the arguments of a call of it still being
  // evaluated recurses without end: its evaluation is that call's again.
  // `if L /= R` inside `function "/=" (L, R : std_logic) return std_logic`,
  // bound to the function itself, went ~1000 levels deep for each use of
  // the operator, 3 GB for GHDL's perf02 (Surelog#4717).  Arguments are
  // compared when each is a constant or a reference to an object.
  struct ActiveCall {
    const function *func;
    std::string key;
  };
  static thread_local std::vector<ActiveCall> activeCalls;
  if (callKeyed) {
    for (const ActiveCall &ac : activeCalls) {
      if (ac.func == func && ac.key == callKey) {
        invalidValue = true;
        return nullptr;
      }
    }
  }
  struct ActiveCallGuard {
    bool pushed;
    explicit ActiveCallGuard(bool p) : pushed(p) {}
    ~ActiveCallGuard() {
      if (pushed) activeCalls.pop_back();
    }
  } activeCallGuard(callKeyed);
  if (callKeyed) activeCalls.push_back({func, callKey});
  if (func->Variables()) {
    for (auto var : *func->Variables()) {
      if (const ref_typespec *rt = var->Typespec()) {
        vars.emplace(var->VpiName(), rt->Actual_typespec());
      }
    }
  }
  typespec *funcReturnTypespec = nullptr;
  if (variables *r = func->Return()) {
    if (ref_typespec *rt = r->Typespec()) {
      funcReturnTypespec = rt->Actual_typespec();
    }
  }
  if (funcReturnTypespec == nullptr) {
    funcReturnTypespec = s.MakeLogic_typespec();
  }
  modinst->Variables(s.MakeVariablesVec());
  logic_var *var = s.MakeLogic_var();
  var->VpiName(name);
  ref_typespec *frtrt = s.MakeRef_typespec();
  frtrt->VpiParent(var);
  frtrt->Actual_typespec(funcReturnTypespec);
  var->Typespec(frtrt);
  modinst->Variables()->push_back(var);
  vars.emplace(name, funcReturnTypespec);
  scopes.push_back(modinst);
  if (const any *the_stmt = func->Stmt()) {
    UHDM_OBJECT_TYPE stt = the_stmt->UhdmType();
    bool return_flag = false;
    switch (stt) {
      case UHDM_OBJECT_TYPE::uhdmbegin: {
        begin *st = (begin *)the_stmt;
        bool continue_flag = false;
        bool break_flag = false;
        // An empty body (VHDL `begin end`) has no statement list.
        if (st->Stmts())
          for (auto stmt : *st->Stmts()) {
            evalStmt(name, scopes, invalidValue, continue_flag, break_flag,
                     return_flag, modinst, stmt, vars, muteError);
            if (return_flag || !m_disableTarget.empty()) break;
            if (continue_flag || break_flag) {
              if (muteError == false && m_muteError == false) {
                const std::string errMsg(inst->VpiName());
                s.GetErrorHandler()(ErrorType::UHDM_UNSUPPORTED_STMT, errMsg,
                                    stmt, nullptr);
              }
            }
          }
        break;
      }
      case UHDM_OBJECT_TYPE::uhdmnamed_begin: {
        named_begin *st = (named_begin *)the_stmt;
        bool continue_flag = false;
        bool break_flag = false;
        // An empty body (VHDL `begin end`) has no statement list.
        if (st->Stmts())
          for (auto stmt : *st->Stmts()) {
            evalStmt(name, scopes, invalidValue, continue_flag, break_flag,
                     return_flag, modinst, stmt, vars, muteError);
            if (return_flag) break;
            // `disable <the function's outer block>` (constfunc9's `begin:body
            // ... disable body;`) ends the body.
            if (!m_disableTarget.empty()) {
              if (m_disableTarget == st->VpiName()) m_disableTarget.clear();
              break;
            }
            if (continue_flag || break_flag) {
              if (muteError == false && m_muteError == false) {
                const std::string errMsg(inst->VpiName());
                s.GetErrorHandler()(ErrorType::UHDM_UNSUPPORTED_STMT, errMsg,
                                    stmt, nullptr);
              }
            }
          }
        break;
      }
      default: {
        bool continue_flag = false;
        bool break_flag = false;
        evalStmt(name, scopes, invalidValue, continue_flag, break_flag,
                 return_flag, modinst, the_stmt, vars, muteError);
        if (continue_flag || break_flag) {
          if (muteError == false && m_muteError == false) {
            const std::string errMsg(inst->VpiName());
            s.GetErrorHandler()(ErrorType::UHDM_UNSUPPORTED_STMT, errMsg,
                                the_stmt, nullptr);
          }
        }
        break;
      }
    }
  }
  // A `disable` that no enclosing block of the function matched targets a
  // scope outside it: not a constant-evaluable control transfer.
  if (!m_disableTarget.empty()) {
    m_disableTarget.clear();
    invalidValue = true;
    return nullptr;
  }
  // return value
  if (modinst->Param_assigns()) {
    for (auto p : *modinst->Param_assigns()) {
      const std::string n(p->Lhs()->VpiName());
      if ((!n.empty()) && (vars.find(n) == vars.end())) {
        invalidValue = true;
        return nullptr;
      }
    }
    for (auto p : *modinst->Param_assigns()) {
      if (p->Lhs()->VpiName() == name) {
        if (p->Rhs() &&
            (p->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)) {
          constant *c = (constant *)p->Rhs();
          std::string_view val = c->VpiValue();
          if ((val.find("X") != std::string::npos) ||
              (val.find("x") != std::string::npos)) {
            invalidValue = true;
            return nullptr;
          }
        }
        if (p->Rhs() &&
            (p->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmref_obj)) {
          ref_obj *ref = (ref_obj *)p->Rhs();
          std::string_view refname = ref->VpiName();
          std::map<std::string, const typespec *>::iterator vitr =
              vars.find(std::string(refname));
          if (vitr != vars.end()) {
            UHDM::struct_var *structv = s.MakeStruct_var();
            UHDM::ref_typespec *rtps = s.MakeRef_typespec();
            structv->Typespec(rtps);
            rtps->Actual_typespec((typespec *)(*vitr).second);
            return structv;
          }
          for (auto p1 : *modinst->Param_assigns()) {
            if (p1->Lhs()->VpiName() == refname) {
              return (expr *)p1->Rhs();
            }
          }
        }
        const typespec *tps = nullptr;
        if (const variables *r = func->Return()) {
          if (const ref_typespec *rt = r->Typespec()) {
            tps = rt->Actual_typespec();
          }
        }
        if (tps && (tps->UhdmType() == UHDM_OBJECT_TYPE::uhdmlogic_typespec)) {
          logic_typespec *ltps = (logic_typespec *)tps;
          uint64_t si = size(tps, invalidValue, inst, pexpr, true, true);
          if (p->Rhs() &&
              (p->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmconstant)) {
            constant *c = (constant *)p->Rhs();
            ElaboratorContext elaboratorContext(&s, false, muteError);
            c = (constant *)clone_tree(c, &elaboratorContext);
            // An unconstrained vector result (VHDL `return unsigned`) is
            // as wide as the value returned: its typespec, rangeless,
            // measures one bit and cut "0011" down to "1" (Surelog #4794).
            if (ltps->VpiVector() &&
                (ltps->Ranges() == nullptr || ltps->Ranges()->empty()) &&
                c->VpiSize() > 0)
              return c;
            if (c->VpiConstType() == vpiBinaryConst) {
              std::string_view val = c->VpiValue();
              val.remove_prefix(std::string_view("BIN:").length());
              if (val.size() > si) {
                val.remove_prefix(val.size() - si);
                c->VpiValue(std::string("BIN:").append(val));
                c->VpiDecompile(val);
              } else if (ltps->VpiSigned()) {
                if (val == "1") {
                  c->VpiValue("INT:-1");
                  c->VpiDecompile("-1");
                  c->VpiConstType(vpiIntConst);
                }
              }
            } else {
              uint64_t mask = NumUtils::getMask(si);
              int64_t v = get_value(invalidValue, c);
              v = v & mask;
              c->VpiValue("UINT:" + std::to_string(v));
              c->VpiDecompile(std::to_string(v));
              c->VpiConstType(vpiUIntConst);
            }
            c->VpiSize(static_cast<int32_t>(si));
            return c;
          }
        }
        // A struct-returning function whose body builds the result with an
        // ASSIGNMENT PATTERN over its formals (`obi_default_cfg(32, 32, 1,
        // ...) = '{AddrWidth: AddrWidth, DataWidth: DataWidth, ...}`, PULP
        // obi_pkg's ObiDefaultConfig): the pattern came back as the value
        // verbatim, with refs to the formals that are bound only in THIS
        // scope.  Every parameter that took the call then carried the
        // pattern with `AddrWidth` / `DataWidth` unresolvable, and each
        // `ObiCfg.DataWidth` downstream measured 1 bit.  Fold it here, while
        // the formals are still in scope, into the BIN constant the pattern
        // denotes.
        if (p->Rhs() && tps &&
            p->Rhs()->UhdmType() == UHDM_OBJECT_TYPE::uhdmoperation &&
            ((operation *)p->Rhs())->VpiOpType() == vpiAssignmentPatternOp) {
          if (constant *fc = foldPatternToConstant(p->Rhs(), tps, this, s,
                                                   modinst, pexpr, muteError))
            return fc;
        }
        return (expr *)p->Rhs();
      }
    }
  }
  invalidValue = true;
  return nullptr;
}

std::string vPrint(any *handle) {
  if (handle == nullptr) {
    // std::cout << "NULL HANDLE\n";
    return "NULL HANDLE";
  }
  ExprEval eval;
  Serializer *s = handle->GetSerializer();
  std::stringstream out;
  eval.prettyPrint(*s, handle, 0, out);
  std::cout << out.str() << "\n";
  return out.str();
}

std::string ExprEval::prettyPrint(const any *handle) {
  if (handle == nullptr) {
    // std::cout << "NULL HANDLE\n";
    return "NULL HANDLE";
  }
  ExprEval eval;
  Serializer *s = handle->GetSerializer();
  std::stringstream out;
  eval.prettyPrint(*s, handle, 0, out);
  return out.str();
}
}  // namespace UHDM
