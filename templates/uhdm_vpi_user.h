/*

 Copyright 2019-2021 Alain Dargelas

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
#ifndef UHDM_VPI_USER_H
#define UHDM_VPI_USER_H

// Missing defines from vpi_user.h, sv_vpi_user.h
#define vpiDesign            3000
#define vpiInterfaceTypespec 3001
#define vpiNets              3002
#define vpiSimpleExpr        3003
#define vpiParameters        3004
#define vpiSequenceExpr      3005
#define vpiSoftDisable       3006
#define vpiIsModPort         3007

// These define where orinally aliased in sv_vpi_user.h
// Aliasing makes it hard to distinguish in automatically generated code, assigning unique values.
#define vpiVarBit            3008
#define vpiLogicVar          3009
#define vpiArrayVar          3010

#define vpiWaits             3011
#define vpiDisables          3012
#define vpiStructMember      3013

// Used to mark imported parameters
#define  vpiImported         3014

// Extra location information 
#define  vpiColumnNo         3015
#define  vpiEndLineNo        3016
#define  vpiEndColumnNo      3017

#define  vpiRefFile          3018
#define  vpiRefLineNo        3019
#define  vpiRefColumnNo      3020
#define  vpiRefEndLineNo     3021
#define  vpiRefEndColumnNo   3022

// Include file details
#define vpiIncludeFileInfo   3023
#define vpiIncludedFile      3024

// Tags used to model unsupported nodes
#define vpiUnsupportedStmt   4000
#define vpiUnsupportedExpr   4001
#define vpiUnsupportedTypespec 4002

// Objects/properties not in the Standard
#define vpiHierPath         5000 // Represents a hierarchical path
#define vpiReordered        5001 // Boolean for operations (pattern assign, concat) that has been reordered
#define vpiElaborated       5002 // Boolean indicating UHDM has been elaborated/uniquified
#define vpiRefVar           5003 // "variables" type reference object required for late binding during elaboration
#define vpiOverriden        5004 // Boolean indicating a param_assign is overriden (not default value)
#define vpiFlattened        5005 // Boolean indicating an operation (pattern assign) has already been flattened
#define vpiCheckerDecl      5006 // Handle to checker_def
#define vpiCheckerInst      5007 // Handle to checker_inst
#define vpiCheckerPort      5008 // Handle to checker_port
#define vpiCheckerInstPort  5009 // Handle to checker_inst_port
#define vpiArrayExpr        5010 // Handle to array_expr
#define vpiRefModule        5011 // Handle to module ref for folded (Non-elaborated) model
#define vpiGenStmt          5012 // Handle to generate stmt for folded (Non-elaborated) model
#define vpiGenIf            5013 // Handle to if-generate for folded (Non-elaborated) model
#define vpiGenIfElse        5014 // Handle to if-else-generate for folded (Non-elaborated) model
#define vpiGenFor           5015 // Handle to for-generate for folded (Non-elaborated) model
#define vpiGenCase          5016 // Handle to case-generate for folded (Non-elaborated) model
#define vpiGenRegion        5017 // Handle to generate region for folded (Non-elaborated) model
#define vpiImplements       5018 // Handles to the interface classes a class implements (or an interface class extends)

// VHDL (IEEE 1076-2019), see docs/vhdl.md.  A VHDL object reuses the VPI
// constant of the UHDM class it maps to, or the VHPI constant of vhpi_user.h
// (vhpiIsPostponedP, vhpiModeP, ...).  Only what neither defines is here.

// Properties
#define vpiLanguage          6000 // int: language of a design unit or instance (values below)
#define vpiArchitectureName  6001 // string: architecture of a VHDL design entity
#define vpiObjectClass       6002 // int: class of a VHDL subprogram parameter (values below)
#define vpiExternalName      6003 // bool: a hier_path that is a VHDL external name (2008)

// Object types of the VHDL classes, also the relations to them.  Where VHPI
// has the class, the value is its VHPI class kind (vhpi_user.h).
#define vpiAccessTypespec    1001 // = vhpiAccessTypeDeclK: an access type
#define vpiCompDecl          1023 // = vhpiCompDeclK: a component declaration
#define vpiFileTypespec      1045 // = vhpiFileTypeDeclK: a file type
#define vpiPhysicalTypespec  1078 // = vhpiPhysTypeDeclK: a physical type
#define vpiAttributeName     1096 // = vhpiSimpAttrNameK: a predefined attribute name
#define vpiWaveformElem      1113 // = vhpiWaveformElemK: a waveform element
#define vpiModeView          6020 // a mode view declaration (2019; no VHPI class)

// Relations
#define vpiGenericSubprogram 6022 // a design unit's or subprogram's generic subprograms (2008)
#define vpiGenericPackage    6023 // a design unit's or subprogram's generic packages (2008)
#define vpiIndexTypespecs    6024 // the index type of each dimension of an array type
#define vpiRejectTime        6026 // the pulse rejection limit of an inertial signal assignment
#define vpiSensitivity       6027 // the signals a wait statement is sensitive to (`on`)
#define vpiTimeout           6028 // the timeout of a wait statement (`for`)
#define vpiChoice            6030 // the choices of an aggregate element (`a | b | c to d =>`)
#define vpiPhysicalUnit      6031 // the units of a physical type

// vpiLanguage values (0, the default, is SystemVerilog)
#define vpiSystemVerilogLanguage 0
#define vpiVhdlLanguage          1

// vpiObjectClass values
#define vpiConstantClass     1
#define vpiSignalClass       2
#define vpiVariableClass     3
#define vpiFileClass         4

// vpiCaseType value: VHDL matching case `case?` (2008), '-' matches anything
#define vpiCaseMatching      6100

// vpiOpType values for the VHDL operators that have no VPI operation type
#define vpiVhdlModOp         6200 // mod: the sign of the divisor (rem is vpiModOp)
#define vpiRolOp             6201 // rol
#define vpiRorOp             6202 // ror
#define vpiVhdlSlaOp         6203 // sla: fills with the rightmost bit
#define vpiVhdlSraOp         6204 // sra: fills with the leftmost bit
#define vpiBitNandOp         6205 // binary nand
#define vpiBitNorOp          6206 // binary nor
#define vpiAbsOp             6207 // abs
#define vpiConditionOperatorOp 6208 // ?? (2008)
#define vpiMatchEqOp         6209 // ?= (2008)
#define vpiMatchNeqOp        6210 // ?/= (2008)
#define vpiMatchLtOp         6211 // ?< (2008)
#define vpiMatchLeOp         6212 // ?<= (2008)
#define vpiMatchGtOp         6213 // ?> (2008)
#define vpiMatchGeOp         6214 // ?>= (2008)
#define vpiVhdlNewOp         6215 // new: an allocator; the operand is the initial value, the typespec the designated subtype
#define vpiVhdlDerefOp       6216 // .all: the object an access value designates
#endif  // UHDM_VPI_USER_H
