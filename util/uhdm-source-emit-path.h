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

#include <filesystem>
#include <string_view>

namespace UHDM {

// The file named `name` (a source_file's VpiName) goes to DIR/<name without
// its root>: `/abs/a.sv` and, on Windows, `C:\abs\a.sv` both become
// `DIR/abs/a.sv`, never the file itself. Empty when the name has no file
// part or would leave DIR (`../a.sv`, `a/../../b.sv`): the caller must not
// write it.
inline std::filesystem::path sourceEmitPath(const std::filesystem::path& dir,
                                            std::string_view name) {
  const std::filesystem::path rel =
      std::filesystem::path(name).relative_path().lexically_normal();
  if (rel.empty() || rel == ".") return {};
  const std::filesystem::path first = *rel.begin();
  if (first == "..") return {};
  return dir / rel;
}

}  // namespace UHDM

#endif  // UHDM_SOURCE_EMIT_PATH_H
