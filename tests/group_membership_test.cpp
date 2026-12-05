/*

 Copyright 2021 Alain Dargelas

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
 * File:   group_membership_test
 * Author: alain
 *
 * Created on Dec 22, 2021, 10:03 PM
 */

#include <iostream>
#include <stack>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "uhdm/uhdm.h"

using namespace UHDM;

//-------------------------------------------

TEST(GroupTest, Membership) {
  Serializer s;
  sequence_inst* inst = s.MakeSequence_inst();
  VectorOfany* exprs = s.MakeAnyVec();
  constant* legal = s.MakeConstant();
  exprs->push_back(legal);
  module_inst* illegal = s.MakeModule_inst();
  inst->Named_event_sequence_expr_groups(exprs);
  VectorOfany* all_legal = inst->Named_event_sequence_expr_groups();
  EXPECT_EQ(all_legal->size(), 1);

  sequence_inst* inst2 = s.MakeSequence_inst();
  VectorOfany* exprs2 = s.MakeAnyVec();
  exprs2->push_back(illegal);
  inst2->Named_event_sequence_expr_groups(exprs2);
  VectorOfany* all_illegal = inst2->Named_event_sequence_expr_groups();
  EXPECT_EQ(all_illegal, nullptr);
}

// chipsalliance/UHDM#1102: a procedural statement can be a variable's driver
// or load (an `assignment` writing it, an `if` testing it, a `for` loop
// variable), not only a continuous assignment.
TEST(GroupTest, VariableDriversLoadsAcceptStatements) {
  Serializer s;
  logic_var* var = s.MakeLogic_var();

  VectorOfany* drivers = s.MakeAnyVec();
  drivers->push_back(s.MakeAssignment());
  drivers->push_back(s.MakeFor_stmt());
  drivers->push_back(s.MakeCont_assign());
  var->Variable_drivers(drivers);
  ASSERT_NE(var->Variable_drivers(), nullptr);
  EXPECT_EQ(var->Variable_drivers()->size(), 3);

  VectorOfany* loads = s.MakeAnyVec();
  loads->push_back(s.MakeAssignment());
  loads->push_back(s.MakeIf_stmt());
  loads->push_back(s.MakeCase_stmt());
  loads->push_back(s.MakeForeach_stmt());
  var->Variable_loads(loads);
  ASSERT_NE(var->Variable_loads(), nullptr);
  EXPECT_EQ(var->Variable_loads()->size(), 4);

  // Still a typed group: a module is neither.
  logic_var* var2 = s.MakeLogic_var();
  VectorOfany* bad = s.MakeAnyVec();
  bad->push_back(s.MakeModule_inst());
  var2->Variable_drivers(bad);
  EXPECT_EQ(var2->Variable_drivers(), nullptr);
}
