/*
 Copyright 2026 Alain Dargelas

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

// Where `uhdm-source-emit --out DIR` writes a source file.

#ifndef UHDM_SOURCE_EMIT_PATH_H
#define UHDM_SOURCE_EMIT_PATH_H

#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>

namespace UHDM {

// The file named `name` (a source_file's VpiName) goes to DIR/<name without
// its root>: `/abs/a.sv`, `C:\abs\a.sv` and `\\server\share\a.sv` become
// `DIR/abs/a.sv` (`DIR/server/share/a.sv`), never the file itself. The root
// is removed lexically, the same on every platform: a database built on
// Windows carries `C:\...` names wherever it is read, and a POSIX runtime
// (Linux, but also MSYS2 and Cygwin) sees no root in them. Empty when the
// name has no file part or would leave DIR (`../a.sv`, `a/../../b.sv`): the
// caller must not write it.
inline std::filesystem::path sourceEmitPath(const std::filesystem::path& dir,
                                            std::string_view name) {
  std::string rest(name);
  for (char& c : rest)
    if (c == '\\') c = '/';
  if (rest.size() >= 2 && rest[1] == ':' &&
      std::isalpha(static_cast<unsigned char>(rest[0])))
    rest.erase(0, 2);
  const size_t start = rest.find_first_not_of('/');
  rest.erase(0, start == std::string::npos ? rest.size() : start);
  const std::filesystem::path rel =
      std::filesystem::path(rest).lexically_normal();
  if (rel.empty() || rel == ".") return {};
  const std::filesystem::path first = *rel.begin();
  if (first == ".." || first.has_root_name()) return {};
  return dir / rel;
}

}  // namespace UHDM

#endif  // UHDM_SOURCE_EMIT_PATH_H
