# VHDL in UHDM

Target language: **VHDL-2019** (IEEE Std 1076-2019).  Reference information
model: the VHPI of the same standard, whose header (`include/vhpi_user.h`) and
UML model are the machine-readable files IEEE publishes with it
(opensource.ieee.org/vasg/Packages, Apache-2.0).

## Principle: reuse first

UHDM models SystemVerilog after VPI (IEEE 1800).  VHDL is added the same way
after VHPI (IEEE 1076), with one rule: **a VHDL construct whose meaning matches
an existing UHDM class IS that class.**  An elaborated entity is a
`module_inst`, a signal is a net, a process is a `process_stmt`, a record is a
`struct_typespec`.  Consumers that walk UHDM today (uhdm2rtlil, uhdm-lint, the
listeners) then read most of a VHDL design with no change, and mixed-language
designs share one hierarchy.

A new class or property is added only when VHDL carries meaning that no UHDM
class can hold, and then:

* its `vpiType` constant is `vpi<ClassName>` like every UHDM class (the
  visitor dispatches on that name), and its VALUE is the VHPI class kind when
  VHPI has one: `vpiPhysicalTypespec` = `vhpiPhysTypeDeclK`, `vpiCompDecl` =
  `vhpiCompDeclK`, ... so the object identifies itself in VHPI terms;
* a property reuses the VHPI property constant when VHPI has one
  (`vhpiIsPostponedP`, `vhpiModeP`, `vhpiLibLogicalNameP`, ...), and its
  accessor is named after it (`VhpiIsPostponedP()`), as for every UHDM
  property;
* only what neither VPI nor VHPI defines gets a UHDM constant, in
  `templates/uhdm_vpi_user.h` next to UHDM's other ones (6000 and up).

A VHDL declaration that objects point at (a mode view, a component
declaration) is shared by a deep clone, not copied, the way typespecs are.

Tests: `tests/vhdl_test.cpp` builds a design with every VHDL class, property
and relation, and checks it through VPI, the visitor, the listener, the
pretty-printer, a deep clone and a save / restore round trip.

The LRM itself defines several VHDL statements by an equivalent one: every
concurrent statement is an equivalent process (LRM 11.1), a conditional or
selected assignment is an `if` / `case` (10.5.3, 10.5.4), a `report` is an
`assert false`.  Those are lowered by the compiler (Surelog) and need nothing
in the model.

## Mapping

### Design units and hierarchy

| VHDL (VHPI class) | UHDM |
|---|---|
| entity + architecture pair, definition (`entityDecl`, `archBody`) | `module_inst` in `allModules`; `vpiDefName` = entity, NEW `vpiArchitectureName` = architecture, `vhpiLibLogicalNameP` = library |
| elaborated design entity (`rootInst`, `compInstStmt`) | `module_inst`, NEW `vpiLanguage` = `vpiVhdlLanguage` on `instance` |
| component instantiation | `module_inst`; `vhpiCompInstKindP` (component / entity / configuration), `vhpiCompNameP` |
| generic map of an instance in a unit's folded definition | `ref_module` `param_assigns` (NEW): the formal as `lhs`, the actual as `rhs` -- a SystemVerilog `#(...)` override too |
| component declaration (`compDecl`) | NEW `comp_decl` (generics = `parameters`, `ports`) under its scope |
| configuration (`configDecl`) | resolved by elaboration: the chosen architecture is the instance's `vpiArchitectureName` |
| package / package body (`packDecl`, `packBody`) | `package` (the body's declarations join the package) |
| package generics, package instantiation (2008) | `package` with `parameters` / `param_assigns`, `vpiDefName` = the uninstantiated package |
| `use` clause (`useClause`) | `import_typespec` (name = `lib.pkg`, item = `all` or the name) |
| `library` clause, context declaration / reference (2008) | resolved during analysis, not modeled |
| block statement (`blockStmt`) | `gen_scope_array` of one `gen_scope` |
| for / if / case generate (`forGenerate`, `ifGenerate`) | `gen_scope_array` + `gen_scope`, as SystemVerilog generate |

### Interface objects

| VHDL | UHDM |
|---|---|
| port (`portDecl`) | `port`; `vpiDirection` in/out/inout; `vhpiModeP` keeps `buffer` and `linkage` |
| port with a mode view (2019) | `port` with NEW relation `mode_view` |
| mode view declaration (2019) | NEW `mode_view`: the record `typespec` and one `io_decl` per element (its mode, or a nested view) |
| generic constant (`genericDecl`) | `parameter` |
| generic type (2008) | `type_parameter` |
| generic subprogram / package (2008) | `function` / `task` / `package` listed in the unit's NEW `generic_subprograms` / `generic_packages` |
| subprogram parameter (`constParamDecl`, `sigParamDecl`, `varParamDecl`, `fileParamDecl`) | `io_decl`; NEW `vpiObjectClass` = constant / signal / variable / file |

### Objects

| VHDL | UHDM |
|---|---|
| signal (`sigDecl`) | a net by type: `logic_net`, `enum_net`, `struct_net`, `array_net`, `integer_net`, ...; `vhpiSigKindP` for `register` / `bus`; NEW `vpiExpr` = its initial value (`:= v`), also a port's default |
| variable (`varDecl`) | a variable by type (`logic_var`, `enum_var`, `int_var`, ...); `vhpiIsSharedP` for shared variables |
| constant (`constDecl`) | `parameter` with `vpiLocalParam`; `vhpiIsDeferredP` for a deferred constant |
| alias (`aliasDecl`) | resolved: references point at the aliased object |
| user attribute specification (`attrSpec`) | `attribute` (name, value) on the decorated object |

### Types

| VHDL | UHDM |
|---|---|
| enumeration type, including character types such as `std_ulogic` | `enum_typespec`, one `enum_const` per literal (`'U'`, `'X'`, ...) |
| integer type (`intTypeDecl`) | `int_typespec` with its range |
| floating type, and a subtype of one (`real range 20.0 downto 0.0`) | `real_typespec` with its range as `ranges` (NEW: a SystemVerilog real has none) |
| physical type (`physTypeDecl`) | NEW `physical_typespec`: range, and the units as `enum_const` (name, value in base units) |
| array type, constrained or not (`arrayTypeDecl`) | `array_typespec` (`ranges`, `elem_typespec`); `vhpiIsUnconstrainedP`; NEW `index_typespecs` for one index type per dimension |
| `string`, and a subtype of it (`string(1 to 5)`) | `string_typespec`; a constrained one has its index range as `ranges` (NEW for VHDL: a SystemVerilog string is dynamic and has none) |
| discrete or array range (`l to r`, `l downto r`) | `range` (left, right); `vhpiIsUpP` true for `to`, false for `downto` -- left and right alone cannot order a null range such as `0 downto 7` |
| `std_logic_vector(7 downto 0)` and other one-dimensional arrays of an enumeration | `array_typespec` over the element `enum_typespec` (the compiler may lower `std_ulogic` arrays to `logic_typespec`) |
| record (`recordTypeDecl`) | `struct_typespec`, `vpiPacked` false, members `typespec_member` |
| subtype (`subtypeDecl`) | a typespec of the base kind with its constraint, `typedef_alias` to the base type (the type T'BASE names: the type declaration's own typespec, or `integer` / `real`); `resolution_func` (NEW on `enum_typespec`) |
| access type (`accessTypeDecl`) | NEW `access_typespec`: `elem_typespec` is the designated subtype; an object of the type is a `chandle_var` |
| file type (`fileTypeDecl`) | NEW `file_typespec`: `elem_typespec` is the type of the values; a file object is a `chandle_var` |
| protected type (`protectedTypeDecl`) | `class_defn` (its variables and methods); a variable of the type is a `class_var`, a method call a `method_task_call` / `method_func_call` |

### Concurrent statements

| VHDL | UHDM |
|---|---|
| process (`processStmt`) | `always`; its `stmt` is an `event_control` on the sensitivity list around a `named_begin` (the process label and declarative region); `vhpiIsPostponedP`, `vhpiIsPassiveP` |
| `process (all)` (2008) | `always` with `vpiAlwaysType` = `vpiAlwaysComb` |
| simple / conditional / selected signal assignment, concurrent assert, concurrent procedure call | the equivalent process (LRM 11.1), or `cont_assign` for a simple assignment with no delay mechanism |

### Sequential statements

| VHDL | UHDM |
|---|---|
| signal assignment `<=` | `assignment`, `vpiBlocking` false; `vhpiIsTransportP`; NEW `reject_time`; NEW `waveform_elems` for a waveform of several elements |
| waveform element (`waveformElem`) | NEW `waveform_elem` (value, time) |
| variable assignment `:=` | `assignment`, `vpiBlocking` true |
| if / elsif / else | `if_else` chain |
| case, matching case `case?` (2008) | `case_stmt` / `case_item` (no expression = `others`); NEW `vpiCaseMatching` case type; a range choice is a `range` in the item |
| for loop (`forLoop`) | `for_stmt` with NEW `loop_var` and `loop_range` (the discrete range, or an `attribute_name` for `x'range`); `vpiName` = the loop label |
| while loop / plain loop | `while_stmt` / `forever_stmt`; `vpiName` = the loop label |
| exit / next | `break_stmt` / `continue_stmt`, NEW `vpiCondition` and `vhpiLoopLabelNameP` |
| wait | `wait_stmt` with its condition, NEW `sensitivities` and `timeout` |
| assert / report | `immediate_assert` whose fail statement is a `sys_task_call` `$info` / `$warning` / `$error` / `$fatal` with the report message |
| procedure call | `task_call` |
| return, null | `return_stmt`, `null_stmt` |
| force / release (2008) | `force` / `release` |
| sequential block (2019) | `named_begin` |

### Expressions

| VHDL | UHDM |
|---|---|
| simple name | `ref_obj` |
| indexed name, slice | `bit_select` / `var_select`, `part_select` |
| selected name (record element, package item) | `hier_path` / `ref_obj` |
| external name (2008) | `hier_path`, NEW `vpiExternalName` |
| predefined attribute name (`'length`, `'range`, `'event`, `'high`, ...) | NEW `attribute_name`: prefix, `vhpiPredefAttrP`, parameters |
| aggregate | `operation` `vpiAssignmentPatternOp`; a named element is a `tagged_pattern` with NEW `choices` (expressions, ranges; `others` is the name `others`) |
| qualified expression, type conversion | `operation` `vpiCastOp` with the typespec |
| function call, including an overloaded operator | `func_call`; `vhpiIsOperatorP` |
| conditional expression (2019) | `operation` `vpiConditionOp` chain |
| operators | VPI operation types; NEW for those SystemVerilog lacks: `mod` `rem`... see below |
| `and` `or` `nand` `nor` `xor` `xnor` `not` on `boolean` | logical operations: `vpiLogAndOp`, `vpiLogOrOp`, `vpiNotOp` (`nand` / `nor` as a `vpiNotOp` over them), `xor` = `vpiNeqOp`, `xnor` = `vpiEqOp`; on bits and arrays they are the bitwise operations |
| allocator `new t` / `new t'(v)` | `operation` NEW `vpiVhdlNewOp` with the designated subtype as its typespec; the operand, if any, is the initial value |
| dereference `p.all` | `operation` NEW `vpiVhdlDerefOp` on the access value |
| literals | `constant`: integer, real, based (hex, octal, binary), bit string, string, physical (`vpiTimeConst` and others); `null` is a `constant` of `vpiConstType` `vpiNullConst` |
| character / enumeration literal | `ref_obj` to the `enum_const` |

Operators SystemVerilog has no operation type for (all values in
`uhdm_vpi_user.h`): `mod` (`rem` is `vpiModOp`), `rol`, `ror`, `sla`, `sra`
(VHDL fills with the end bit, not with 0), binary `nand` and `nor`, `abs`,
the condition operator `??` and the matching relational operators `?=`
`?/=` `?<` `?<=` `?>` `?>=` (2008).

## Status

1. **UHDM model**: done -- the classes, properties and constants above, with
   `tests/vhdl_test.cpp`.
2. **Surelog: analysis**: done -- a VHDL-2019 grammar, design-unit libraries,
   the IEEE / std / Synopsys packages precompiled into `bin/pkg/ieee`.
3. **Surelog: elaboration** to this model: done for the language as the GHDL,
   nvc and VESTs corpora exercise it (about 11,400 cases, plus their `*Cob`
   variants).  What Surelog does not lower yet is listed in its
   [docs/VHDL.md](https://github.com/chipsalliance/Surelog/blob/master/docs/VHDL.md).
4. **uhdm2rtlil**: reads the VHDL hierarchy into Yosys and checks it against
   GHDL's synthesis; its `test/VHDL` sweep runs every Surelog VHDL case.

The source text behind a VHDL design (files, names as written, conditional
analysis regions) is in the source view: [source_view.md](source_view.md).
