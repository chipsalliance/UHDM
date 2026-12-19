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

// uhdm-source-emit: writes the source files of a UHDM database's source view
// (docs/source_view.md) from the database alone, and checks the view.
//
//   uhdm-source-emit [--out DIR] [--check] [--list] [--stats] FILE.uhdm
//
// --out DIR  writes every file under DIR, at its name without its root
//            ('/', or a drive such as C:\ on Windows); a name that would
//            leave DIR (`../a.sv`) is an error, not written.
// --check    compares every non-synthetic file with the file on disk at its
//            physical path (byte for byte), checks that the nodes nest and
//            stay inside their file, and that the text no node, region or
//            occurrence covers is only whitespace and comments.
// --list     prints every node, region, occurrence and link, with the text
//            it covers (offsets in bytes, newlines shown as \n).
// --stats    prints the counts of files, nodes, regions, occurrences and
//            links (by origin and role).
// Exits with 1 on any difference or check failure.

#include <uhdm/uhdm.h>
#include <uhdm/uhdm_vpi_user.h>
#include <uhdm/vpi_uhdm.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "uhdm-source-emit-path.h"

using namespace UHDM;  // NOLINT

namespace {

struct Span {
  uint32_t start, end;
};

std::string readFile(const std::filesystem::path& p, bool& ok) {
  std::ifstream in(p, std::ios::binary);
  ok = in.good();
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

// At most 40 bytes of `text`, one line.
std::string excerpt(std::string_view text, uint32_t s, uint32_t e) {
  std::string out;
  for (uint32_t i = s; i < e && i < text.size(); ++i) {
    if (out.size() >= 40) {
      out += "...";
      break;
    }
    const char c = text[i];
    if (c == '\n')
      out += "\\n";
    else if (c == '\r')
      out += "\\r";
    else if (static_cast<unsigned char>(c) < 0x20 ||
             static_cast<unsigned char>(c) >= 0x80)
      out += '?';
    else
      out += c;
  }
  return out;
}

void listNodes(const VectorOfsource_node* nodes, std::string_view text,
               int depth) {
  if (nodes == nullptr) return;
  for (const source_node* n : *nodes) {
    std::cout << std::string(2 * depth + 2, ' ') << "node "
              << n->VpiSourceKind() << " '" << n->VpiName() << "' ["
              << n->VpiStartOffset() << "," << n->VpiEndOffset() << ") \""
              << excerpt(text, n->VpiStartOffset(), n->VpiEndOffset())
              << "\"\n";
    listNodes(n->Source_nodes(), text, depth + 1);
  }
}

int checkNodes(const VectorOfsource_node* nodes, Span parent,
               std::string_view text, std::string_view file) {
  const size_t size = text.size();
  if (nodes == nullptr) return 0;
  int errors = 0;
  uint32_t last = parent.start;
  for (const source_node* n : *nodes) {
    const uint32_t s = n->VpiStartOffset();
    const uint32_t e = n->VpiEndOffset();
    if (s > e || e > size || s < parent.start || e > parent.end) {
      std::cerr << file << ": node " << n->VpiSourceKind() << " '"
                << n->VpiName() << "' [" << s << "," << e
                << ") outside its parent [" << parent.start << ","
                << parent.end << ")\n";
      ++errors;
    }
    if (s < last) {
      std::cerr << file << ": node " << n->VpiSourceKind() << " '"
                << n->VpiName() << "' at " << s << " overlaps its sibling\n";
      ++errors;
    }
    last = e;
    // A name node is the name as written.
    if ((n->VpiSourceKind() == vpiSrcName ||
         n->VpiSourceKind() == vpiSrcReference) &&
        s <= e && e <= text.size() &&
        text.substr(s, e - s) != n->VpiName()) {
      std::cerr << file << ": name node '" << n->VpiName() << "' at " << s
                << " covers '" << text.substr(s, e - s) << "'\n";
      ++errors;
    }
    errors += checkNodes(n->Source_nodes(), {s, e}, text, file);
  }
  return errors;
}

// The text not covered by a root node, a region or an occurrence: only
// whitespace and comments.  In a file read through `include, also a list
// separator: a fragment such as `.a(x),` holds the comma of a list (ports,
// parameters, arguments) whose node lies in the including file.
int checkTiling(const source_file* f, bool included) {
  const std::string_view text = f->VpiSourceContent();
  std::vector<bool> covered(text.size(), false);
  auto cover = [&](uint32_t s, uint32_t e) {
    for (uint32_t i = s; i < e && i < text.size(); ++i) covered[i] = true;
  };
  if (f->Source_nodes())
    for (const source_node* n : *f->Source_nodes())
      cover(n->VpiStartOffset(), n->VpiEndOffset());
  if (f->Source_regions())
    for (const source_region* r : *f->Source_regions())
      cover(r->VpiStartOffset(), r->VpiEndOffset());
  if (f->Source_occurrences())
    for (const source_occurrence* o : *f->Source_occurrences())
      cover(o->VpiStartOffset(), o->VpiEndOffset());
  const bool vhdl = f->VpiLanguage() == vpiVhdlLanguage;
  size_t i = 0;
  // A UTF-8 byte order mark.
  if (text.substr(0, 3) == "\xEF\xBB\xBF") i = 3;
  while (i < text.size()) {
    if (covered[i] || isspace(static_cast<unsigned char>(text[i])) ||
        (included && text[i] == ',')) {
      ++i;
      continue;
    }
    const std::string_view rest = text.substr(i);
    if ((!vhdl && rest.substr(0, 2) == "//") ||
        (vhdl && rest.substr(0, 2) == "--")) {
      const size_t e = rest.find('\n');
      i = e == std::string_view::npos ? text.size() : i + e;
      continue;
    }
    if (rest.substr(0, 2) == "/*") {
      const size_t e = rest.find("*/", 2);
      i = e == std::string_view::npos ? text.size() : i + e + 2;
      continue;
    }
    size_t line = 1;
    for (size_t k = 0; k < i; ++k) line += text[k] == '\n';
    std::cerr << f->VpiName() << ":" << line << ": text at offset " << i
              << " is in no node or region: '"
              << rest.substr(0, std::min<size_t>(20, rest.find('\n')))
              << "'\n";
    return 1;
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string out;
  bool check = false;
  bool stats = false;
  bool list = false;
  std::string input;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--out" && i + 1 < argc) {
      out = argv[++i];
    } else if (a == "--check") {
      check = true;
    } else if (a == "--list") {
      list = true;
    } else if (a == "--stats") {
      stats = true;
    } else if (!a.empty() && a[0] != '-') {
      input = a;
    } else {
      std::cerr << "usage: uhdm-source-emit [--out DIR] [--check] [--list] "
                   "[--stats] FILE.uhdm\n";
      return 2;
    }
  }
  if (input.empty()) {
    std::cerr << "usage: uhdm-source-emit [--out DIR] [--check] [--list] "
                 "[--stats] FILE.uhdm\n";
    return 2;
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(input, ec)) {
    std::cerr << input << ": no such file\n";
    return 2;
  }
  Serializer serializer;
  const std::vector<vpiHandle> designs = serializer.Restore(input);
  int errors = 0;
  int views = 0;
  for (vpiHandle h : designs) {
    const design* d = static_cast<const design*>(
        reinterpret_cast<const uhdm_handle*>(h)->object);
    const source_view* v = d->Source_view();
    if (v == nullptr || v->Source_files() == nullptr) continue;
    ++views;
    size_t nodes = 0;
    size_t regions = 0;
    size_t occurrences = 0;
    std::set<const source_file*> included;
    for (const source_file* f : *v->Source_files())
      if (f->Source_occurrences())
        for (const source_occurrence* o : *f->Source_occurrences())
          if (o->VpiSourceKind() == vpiSrcInclude && o->Target_file())
            included.insert(o->Target_file());
    for (const source_file* f : *v->Source_files()) {
      const std::string_view text = f->VpiSourceContent();
      if (!out.empty()) {
        const std::filesystem::path p = sourceEmitPath(out, f->VpiName());
        if (p.empty()) {
          std::cerr << f->VpiName() << ": not written, the name leaves "
                    << out << "\n";
          ++errors;
        } else {
          std::filesystem::create_directories(p.parent_path());
          std::ofstream(p, std::ios::binary)
              .write(text.data(), static_cast<std::streamsize>(text.size()));
        }
      }
      if (list) {
        std::cout << "file " << f->VpiName() << " language "
                  << f->VpiLanguage() << " encoding " << f->VpiEncoding()
                  << " order " << f->VpiFileOrder() << " library '"
                  << f->VhpiLibLogicalNameP() << "' synthetic "
                  << f->VpiSynthetic() << " bytes " << text.size() << "\n";
        listNodes(f->Source_nodes(), text, 0);
        if (f->Source_regions())
          for (const source_region* r : *f->Source_regions())
            std::cout << "  region " << r->VpiSourceKind() << " '"
                      << r->VpiName() << "' [" << r->VpiStartOffset() << ","
                      << r->VpiEndOffset() << ") group " << r->VpiRegionGroup()
                      << " selected " << r->VpiSelected() << " predicate '"
                      << r->VpiPredicate() << "' \""
                      << excerpt(text, r->VpiStartOffset(), r->VpiEndOffset())
                      << "\"\n";
        if (f->Source_occurrences())
          for (const source_occurrence* o : *f->Source_occurrences())
            std::cout << "  occurrence " << o->VpiSourceKind() << " '"
                      << o->VpiName() << "' [" << o->VpiStartOffset() << ","
                      << o->VpiEndOffset() << ") target '"
                      << (o->Target_file() ? o->Target_file()->VpiName()
                                           : std::string_view())
                      << "' definition "
                      << (o->Definition() ? o->Definition()->VpiStartOffset()
                                          : 0)
                      << " parent "
                      << (o->Parent_occurrence()
                              ? o->Parent_occurrence()->VpiStartOffset()
                              : 0)
                      << "\n";
      }
      if (check) {
        if (!f->VpiSynthetic()) {
          bool ok = false;
          const std::string disk =
              readFile(std::string(f->VpiPhysicalPath()), ok);
          if (!ok || disk != text) {
            std::cerr << f->VpiName() << ": "
                      << (ok ? "differs from" : "cannot read") << " "
                      << f->VpiPhysicalPath() << "\n";
            ++errors;
          }
        }
        errors += checkNodes(f->Source_nodes(),
                             {0, static_cast<uint32_t>(text.size())},
                             text, f->VpiName());
        errors += checkTiling(f, included.count(f) != 0);
      }
      std::vector<const source_node*> stack;
      if (f->Source_nodes())
        stack.assign(f->Source_nodes()->begin(), f->Source_nodes()->end());
      while (!stack.empty()) {
        const source_node* n = stack.back();
        stack.pop_back();
        ++nodes;
        if (n->Source_nodes())
          stack.insert(stack.end(), n->Source_nodes()->begin(),
                       n->Source_nodes()->end());
      }
      if (f->Source_regions()) regions += f->Source_regions()->size();
      if (f->Source_occurrences())
        occurrences += f->Source_occurrences()->size();
    }
    if (list && v->Source_links()) {
      for (const source_link* l : *v->Source_links()) {
        const any* o = l->Linked_object();
        const source_node* n = l->Source_node();
        std::cout << "link " << UhdmName(o->UhdmType()) << " '"
                  << o->VpiName() << "' -> " << n->VpiSourceKind() << " '"
                  << n->VpiName() << "' [" << n->VpiStartOffset() << ","
                  << n->VpiEndOffset() << ") origin " << l->VpiOriginKind()
                  << " role " << l->VpiLinkRole() << " instance '"
                  << l->VpiInstancePath() << "'\n";
      }
    }
    if (stats) {
      std::map<int, size_t> byOrigin;
      std::map<int, size_t> byRole;
      size_t links = 0;
      if (v->Source_links()) {
        for (const source_link* l : *v->Source_links()) {
          ++links;
          ++byOrigin[l->VpiOriginKind()];
          ++byRole[l->VpiLinkRole()];
        }
      }
      std::cout << "files " << v->Source_files()->size() << " nodes " << nodes
                << " regions " << regions << " occurrences " << occurrences
                << " links " << links << "\n";
      static const char* const origins[] = {"?",          "exact", "shared",
                                            "containing", "macro", "synthetic"};
      static const char* const roles[] = {
          "?",          "design-unit",     "declaration", "instance",
          "connection", "param-override",  "range",       "statement",
          "expression"};
      for (const auto& [k, n] : byOrigin)
        std::cout << "  origin " << (k >= 0 && k <= 5 ? origins[k] : "?")
                  << " " << n << "\n";
      for (const auto& [k, n] : byRole)
        std::cout << "  role " << (k >= 0 && k <= 8 ? roles[k] : "?") << " "
                  << n << "\n";
    }
  }
  if (views == 0) {
    std::cerr << input << ": no source view (compile with -sourceview)\n";
    return 1;
  }
  return errors == 0 ? 0 : 1;
}
