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

// uhdm-source-emit --out DIR: every file is written under DIR, never at its
// own (absolute) name, and never outside DIR.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm-source-emit-path.h"
#include "uhdm/uhdm.h"

using namespace UHDM;  // NOLINT

namespace fs = std::filesystem;

namespace {

// Whether `p` is below `dir`, lexically.
bool under(const fs::path& dir, const fs::path& p) {
  const fs::path rel =
      p.lexically_normal().lexically_relative(dir.lexically_normal());
  return !rel.empty() && *rel.begin() != ".." && rel != ".";
}

TEST(SourceEmitPath, DropsTheRoot) {
  const fs::path dir = fs::path("out");
  EXPECT_EQ(sourceEmitPath(dir, "rtl/m.sv"), dir / "rtl" / "m.sv");
  EXPECT_EQ(sourceEmitPath(dir, "/abs/rtl/m.sv"), dir / "abs" / "rtl" / "m.sv");
  EXPECT_EQ(sourceEmitPath(dir, "rtl/./x/../m.sv"), dir / "rtl" / "m.sv");
  // Windows names, on every platform (a database built on Windows is read
  // anywhere; MSYS2 and Cygwin see no root in them).
  EXPECT_EQ(sourceEmitPath(dir, "C:\\abs\\m.sv"), dir / "abs" / "m.sv");
  EXPECT_EQ(sourceEmitPath(dir, "C:/abs/m.sv"), dir / "abs" / "m.sv");
  EXPECT_EQ(sourceEmitPath(dir, "c:abs\\m.sv"), dir / "abs" / "m.sv");
  EXPECT_EQ(sourceEmitPath(dir, "\\\\server\\share\\m.sv"),
            dir / "server" / "share" / "m.sv");
}

TEST(SourceEmitPath, NeverLeavesDir) {
  const fs::path dir = fs::path("out");
  for (const char* name :
       {"../m.sv", "a/../../m.sv", "/../m.sv", "", "/", ".", "a/.."}) {
    SCOPED_TRACE(name);
    const fs::path p = sourceEmitPath(dir, name);
    if (!p.empty()) EXPECT_TRUE(under(dir, p)) << p;
  }
  EXPECT_TRUE(sourceEmitPath(dir, "../m.sv").empty());
  EXPECT_TRUE(sourceEmitPath(dir, "a/../../m.sv").empty());
  EXPECT_TRUE(sourceEmitPath(dir, "a/..").empty());
  EXPECT_TRUE(sourceEmitPath(dir, "C:\\..\\m.sv").empty());
  EXPECT_TRUE(sourceEmitPath(dir, "C:\\").empty());
}

#ifdef UHDM_SOURCE_EMIT_EXE

std::string readFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A view with one file named `name`, holding `bytes`, saved to `uhdm`.
void saveView(const fs::path& uhdm, const std::string& name,
              const std::string& bytes) {
  Serializer s;
  design* d = s.MakeDesign();
  d->VpiName("d");
  source_view* v = s.MakeSource_view();
  v->VpiParent(d);
  v->VpiSourceFormatVersion(1);
  d->Source_view(v);
  source_file* f = s.MakeSource_file();
  f->VpiParent(v);
  f->VpiName(name);
  f->VpiPhysicalPath(name);
  f->VpiLanguage(vpiSystemVerilogLanguage);
  f->VpiSourceContent(bytes);
  v->Source_files(s.MakeSource_fileVec());
  v->Source_files()->push_back(f);
  s.MakeUhdmHandle(uhdmdesign, d);
  s.Save(uhdm);
}

int runEmit(const fs::path& out, const fs::path& uhdm) {
  std::string cmd = std::string("\"") + UHDM_SOURCE_EMIT_EXE + "\" --out \"" +
                    out.string() + "\" \"" + uhdm.string() + "\"";
#ifdef _WIN32
  // cmd /c drops the first and last quote of a line with more than two.
  cmd = "\"" + cmd + " > NUL 2>&1\"";
#else
  cmd += " > /dev/null 2>&1";
#endif
  return std::system(cmd.c_str());
}

class SourceEmitOut : public ::testing::Test {
 protected:
  void SetUp() override {
    // The runtime's own temporary directory: under MSYS2 and Cygwin,
    // testing::TempDir() is the Windows %TEMP% (C:\temp\), which the POSIX
    // runtime takes for a relative name.
    m_dir = fs::temp_directory_path() /
            ("SourceEmitOut-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(m_dir / "src");
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(m_dir, ec);
  }
  fs::path m_dir;
};

// A file named by its absolute path (as Surelog names them) is written
// under DIR; the source file itself is left alone.
TEST_F(SourceEmitOut, AbsoluteNameStaysUnderDir) {
  const fs::path src = m_dir / "src" / "m.sv";
  std::ofstream(src, std::ios::binary) << "original";
  const fs::path uhdm = m_dir / "d.uhdm";
  saveView(uhdm, src.string(), "emitted");
  const fs::path out = m_dir / "out";
  EXPECT_EQ(runEmit(out, uhdm), 0);
  EXPECT_EQ(readFile(src), "original");
  const fs::path p = sourceEmitPath(out, src.string());
  ASSERT_FALSE(p.empty());
  EXPECT_TRUE(under(out, p)) << p;
  EXPECT_EQ(readFile(p), "emitted");
}

// A name that climbs out of DIR is an error, and nothing is written there.
TEST_F(SourceEmitOut, EscapingNameIsNotWritten) {
  const fs::path uhdm = m_dir / "d.uhdm";
  saveView(uhdm, "../escaped.sv", "emitted");
  const fs::path out = m_dir / "out";
  EXPECT_NE(runEmit(out, uhdm), 0);
  EXPECT_FALSE(fs::exists(m_dir / "escaped.sv"));
}

#endif

}  // namespace
