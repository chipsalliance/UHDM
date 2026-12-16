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

// The source view (docs/source_view.md): a design with one file, its bytes,
// a syntax node, a conditional region, an include occurrence and a link to
// a module, saved and restored.  The bytes must come back exactly,
// including CR, NUL and bytes that are not UTF-8.

#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "test_util.h"
#include "uhdm/uhdm.h"
#include "uhdm/vpi_visitor.h"

using namespace UHDM;

namespace {

struct SourceDesign {
  vpiHandle design_h = nullptr;
  std::string bytes;
};

SourceDesign Build(Serializer* s) {
  SourceDesign r;
  // CRLF, a NUL, a Latin-1 byte, no final newline.
  r.bytes = "module m;\r\n`ifdef A\r\n  wire w;\r\n`endif\r\n";
  r.bytes += std::string("\0\xE9", 2);
  r.bytes += "endmodule";

  design* d = s->MakeDesign();
  d->VpiName("d");
  module_inst* m = s->MakeModule_inst();
  m->VpiName("work@m");
  m->VpiDefName("work@m");
  m->VpiParent(d);
  d->AllModules(s->MakeModule_instVec());
  d->AllModules()->push_back(m);

  source_view* v = s->MakeSource_view();
  v->VpiParent(d);
  v->VpiSourceFormatVersion(1);
  d->Source_view(v);

  source_file* f = s->MakeSource_file();
  f->VpiParent(v);
  f->VpiName("rtl/m.sv");
  f->VpiPhysicalPath("/abs/rtl/m.sv");
  f->VpiLanguage(vpiSystemVerilogLanguage);
  f->VpiSourceContent(r.bytes);
  f->VpiContentHash("fnv1a64:0123");
  f->VpiFileOrder(1);
  v->Source_files(s->MakeSource_fileVec());
  v->Source_files()->push_back(f);

  source_node* n = s->MakeSource_node();
  n->VpiParent(f);
  n->VpiSourceKind(vpiSrcSvModule);
  n->VpiName("m");
  n->VpiStartOffset(0);
  n->VpiEndOffset(static_cast<uint32_t>(r.bytes.size()));
  n->Source_file(f);
  f->Source_nodes(s->MakeSource_nodeVec());
  f->Source_nodes()->push_back(n);

  source_region* g = s->MakeSource_region();
  g->VpiParent(f);
  g->VpiSourceKind(vpiSrcCondDirective);
  g->VpiPredicate("`ifdef A");
  g->VpiSelected(false);
  g->VpiRegionGroup(1);
  g->VpiStartOffset(11);
  g->VpiEndOffset(19);
  g->Source_file(f);
  f->Source_regions(s->MakeSource_regionVec());
  f->Source_regions()->push_back(g);

  source_occurrence* o = s->MakeSource_occurrence();
  o->VpiParent(f);
  o->VpiSourceKind(vpiSrcInclude);
  o->Source_file(f);
  o->Target_file(f);
  f->Source_occurrences(s->MakeSource_occurrenceVec());
  f->Source_occurrences()->push_back(o);

  source_link* l = s->MakeSource_link();
  l->VpiParent(v);
  l->Linked_object(m);
  l->Source_node(n);
  l->VpiOriginKind(vpiOriginExact);
  l->VpiLinkRole(vpiRoleDesignUnit);
  v->Source_links(s->MakeSource_linkVec());
  v->Source_links()->push_back(l);

  build_setting* b = s->MakeBuild_setting();
  b->VpiParent(v);
  b->VpiSourceKind(vpiSrcSettingDefine);
  b->VpiName("A");
  b->VpiSettingValue("1");
  b->VpiSettingOrigin("command line");
  v->Build_settings(s->MakeBuild_settingVec());
  v->Build_settings()->push_back(b);

  r.design_h = s->MakeUhdmHandle(uhdmdesign, d);
  return r;
}

TEST(SourceView, SaveRestoreKeepsBytesAndLinks) {
  Serializer s;
  SourceDesign r = Build(&s);
  const std::string orig = designs_to_string({r.design_h});
  std::stringstream strm;
  s.Save(strm);
  Serializer s2;
  const std::vector<vpiHandle> restored = s2.Restore(strm);
  ASSERT_EQ(restored.size(), 1);
  EXPECT_EQ(orig, designs_to_string(restored));

  const design* d = UhdmDesignFromVpiHandle(restored[0]);
  ASSERT_NE(d, nullptr);
  const source_view* v = d->Source_view();
  ASSERT_NE(v, nullptr);
  EXPECT_EQ(v->VpiSourceFormatVersion(), 1);
  ASSERT_NE(v->Source_files(), nullptr);
  ASSERT_EQ(v->Source_files()->size(), 1);
  const source_file* f = v->Source_files()->at(0);
  EXPECT_EQ(f->VpiSourceContent(), r.bytes);  // byte for byte
  EXPECT_EQ(f->VpiName(), "rtl/m.sv");
  ASSERT_NE(v->Source_links(), nullptr);
  const source_link* l = v->Source_links()->at(0);
  ASSERT_NE(l->Linked_object(), nullptr);
  EXPECT_EQ(l->Linked_object()->UhdmType(), uhdmmodule_inst);
  ASSERT_NE(l->Source_node(), nullptr);
  EXPECT_EQ(l->Source_node()->Source_file(), f);
  EXPECT_EQ(l->Source_node()->VpiEndOffset(), r.bytes.size());
  ASSERT_NE(f->Source_regions(), nullptr);
  EXPECT_EQ(f->Source_regions()->at(0)->VpiPredicate(), "`ifdef A");
  EXPECT_FALSE(f->Source_regions()->at(0)->VpiSelected());
}

// A design without a source view is unchanged: no view, no extra objects.
TEST(SourceView, AbsentByDefault) {
  Serializer s;
  design* d = s.MakeDesign();
  d->VpiName("d");
  std::stringstream strm;
  s.Save(strm);
  Serializer s2;
  const std::vector<vpiHandle> restored = s2.Restore(strm);
  ASSERT_EQ(restored.size(), 1);
  EXPECT_EQ(UhdmDesignFromVpiHandle(restored[0])->Source_view(), nullptr);
}

}  // namespace
