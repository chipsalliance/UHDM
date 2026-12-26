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
/// \file uhdm_vpi_user.h
/// The VPI constants UHDM adds to those of IEEE 1800 (vpi_user.h,
/// sv_vpi_user.h): object types, relations and properties for what the
/// standard does not define (3000s, 4000s, 5000s), for VHDL (6000s, see
/// docs/vhdl.md) and for the source view (7000s, see docs/source_view.md),
/// and the values of the new properties. Use them with vpi_get(),
/// vpi_handle() and vpi_iterate(), and compare them with VpiType().
/// Included by `uhdm/uhdm.h` and by every generated class header.
#ifndef UHDM_VPI_USER_H
#define UHDM_VPI_USER_H

// Missing defines from vpi_user.h, sv_vpi_user.h
/// \name Object types, relations and properties missing from the standard headers
/// @{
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
/// @}

// Tags used to model unsupported nodes
/// \name Object types of the constructs UHDM does not model (unsupported_stmt, unsupported_expr, unsupported_typespec)
/// @{
#define vpiUnsupportedStmt   4000
#define vpiUnsupportedExpr   4001
#define vpiUnsupportedTypespec 4002
/// @}

// Objects/properties not in the Standard
/// \name UHDM objects, relations and properties not in the standard
/// @{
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
/// @}

// VHDL (IEEE 1076-2019), see docs/vhdl.md.  A VHDL object reuses the VPI
// constant of the UHDM class it maps to, or the VHPI constant of vhpi_user.h
// (vhpiIsPostponedP, vhpiModeP, ...).  Only what neither defines is here.

// Properties
/// \name VHDL properties
/// @{
#define vpiLanguage          6000 // int: language of a design unit or instance (values below)
#define vpiArchitectureName  6001 // string: architecture of a VHDL design entity
#define vpiObjectClass       6002 // int: class of a VHDL subprogram parameter (values below)
#define vpiExternalName      6003 // bool: a hier_path that is a VHDL external name (2008)
/// @}

// Object types of the VHDL classes, also the relations to them.  Where VHPI
// has the class, the value is its VHPI class kind (vhpi_user.h).
/// \name VHDL object types, also the relations to them
/// @{
#define vpiAccessTypespec    1001 // = vhpiAccessTypeDeclK: an access type
#define vpiCompDecl          1023 // = vhpiCompDeclK: a component declaration
#define vpiFileTypespec      1045 // = vhpiFileTypeDeclK: a file type
#define vpiPhysicalTypespec  1078 // = vhpiPhysTypeDeclK: a physical type
#define vpiAttributeName     1096 // = vhpiSimpAttrNameK: a predefined attribute name
#define vpiWaveformElem      1113 // = vhpiWaveformElemK: a waveform element
#define vpiModeView          6020 // a mode view declaration (2019; no VHPI class)
/// @}

// Relations
/// \name VHDL relations
/// @{
#define vpiGenericSubprogram 6022 // a design unit's or subprogram's generic subprograms (2008)
#define vpiGenericPackage    6023 // a design unit's or subprogram's generic packages (2008)
#define vpiIndexTypespecs    6024 // the index type of each dimension of an array type
#define vpiRejectTime        6026 // the pulse rejection limit of an inertial signal assignment
#define vpiSensitivity       6027 // the signals a wait statement is sensitive to (`on`)
#define vpiTimeout           6028 // the timeout of a wait statement (`for`)
#define vpiChoice            6030 // the choices of an aggregate element (`a | b | c to d =>`)
#define vpiPhysicalUnit      6031 // the units of a physical type
/// @}

// vpiLanguage values (0, the default, is SystemVerilog)
/// \name Values of vpiLanguage
/// @{
#define vpiSystemVerilogLanguage 0
#define vpiVhdlLanguage          1
/// @}

// vpiObjectClass values
/// \name Values of vpiObjectClass
/// @{
#define vpiConstantClass     1
#define vpiSignalClass       2
#define vpiVariableClass     3
#define vpiFileClass         4
/// @}

// vpiCaseType value: VHDL matching case `case?` (2008), '-' matches anything
#define vpiCaseMatching      6100

// vpiOpType values for the VHDL operators that have no VPI operation type
/// \name Values of vpiOpType for the VHDL operators
/// @{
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
/// @}

// Source view (docs/source_view.md): the original files of a design, their
// language-specific source records, and links from them to the semantic
// objects.  Only present when the compiler retains it.

// Object types, also the relations to them
/// \name Source view object types, also the relations to them
/// @{
#define vpiSourceView        7000 // the design's source view
#define vpiSourceFile        7001 // an original file, with its bytes
#define vpiSourceNode        7002 // a syntax construct: a byte range of a file
#define vpiSourceRegion      7003 // text that is not syntax: a directive, an inactive arm
#define vpiSourceOccurrence  7004 // one include or macro expansion
#define vpiSourceLink        7005 // a link between a source node and a semantic object
#define vpiBuildSetting      7006 // one setting of the build that produced the design
#define vpiTargetFile        7010 // the file an include occurrence brings in
#define vpiSourceDefinition  7011 // the macro definition an expansion uses
#define vpiParentOccurrence  7012 // the occurrence an occurrence is nested in
#define vpiLinkedObject      7013 // the semantic object of a source link
/// @}

// Properties
/// \name Source view properties
/// @{
#define vpiSourceFormatVersion 7020 // int: version of the source view records
#define vpiPhysicalPath      7021 // string: absolute path of a source file
#define vpiSourceContent     7022 // blob: the bytes of a source file
#define vpiContentHash       7023 // string: hash of a source file's bytes (algorithm:hex)
#define vpiEncoding          7024 // int: encoding of a source file (values below)
#define vpiFileOrder         7025 // int: position of a file in the build
#define vpiSynthetic         7026 // bool: a file the compiler generated
#define vpiSourceKind        7027 // int: kind of a node, region, occurrence or setting (values below)
#define vpiStartOffset       7028 // int: first byte of a range, from 0
#define vpiEndOffset         7029 // int: one past the last byte of a range
#define vpiPredicate         7030 // string: the condition of a conditional directive
#define vpiSelected          7031 // bool: a conditional arm the compiler read
#define vpiRegionGroup       7032 // int: the conditional group a region belongs to (0: none)
#define vpiOriginKind        7033 // int: how exactly a link's node is the object's origin (values below)
#define vpiLinkRole          7034 // int: what the node is for the object (values below)
#define vpiInstancePath      7035 // string: the instance an elaborated object belongs to
#define vpiSettingValue      7036 // string: the value of a build setting
#define vpiSettingOrigin     7037 // string: where a build setting came from
/// @}

// vpiLanguage value of a file: an SV file only included
#define vpiSystemVerilogHeader 2

// vpiEncoding values
/// \name Values of vpiEncoding
/// @{
#define vpiEncodingUtf8      0 // UTF-8, or ASCII
#define vpiEncodingUtf8Bom   1 // UTF-8 with a byte order mark
#define vpiEncodingLatin1    2 // ISO 8859-1 (read as Latin-1 by the VHDL front end)
/// @}

// vpiOriginKind values
/// \name Values of vpiOriginKind
/// @{
#define vpiOriginExact       1 // the node is the object's own source
#define vpiOriginShared      2 // the node is the definition an elaborated object came from
#define vpiOriginContaining  3 // the node encloses the object, which has no node of its own
#define vpiOriginMacro       4 // the object comes from a macro expansion at the node
#define vpiOriginSynthetic   5 // the object is in a file the compiler generated
/// @}


// vpiSourceKind values of a source_node: SystemVerilog
/// \name Values of vpiSourceKind
/// @{
#define vpiSrcSvModule          100 // module ... endmodule
#define vpiSrcSvInterface       101
#define vpiSrcSvProgram         102
#define vpiSrcSvPackage         103
#define vpiSrcSvClass           104
#define vpiSrcSvPrimitive       105
#define vpiSrcSvChecker         106
#define vpiSrcSvConfig          107
#define vpiSrcSvInstantiation   110 // `m #(...) u1 (...), u2 (...);`
#define vpiSrcSvInstance        111 // `u1 (...)`
#define vpiSrcSvNamedConn       112 // `.p(e)`, `.p()`
#define vpiSrcSvOrderedConn     113 // `e` in an ordered list
#define vpiSrcSvDotNameConn     114 // `.p`
#define vpiSrcSvWildcardConn    115 // `.*`
#define vpiSrcSvNamedParam      116 // `.P(e)` in `#(...)`
#define vpiSrcSvOrderedParam    117 // `e` in `#(...)`
#define vpiSrcSvPortDecl        118
#define vpiSrcSvParamDecl       119 // parameter / localparam declaration
#define vpiSrcSvNetDecl         120
#define vpiSrcSvVarDecl         121
#define vpiSrcSvContAssign      122
#define vpiSrcSvAlways          123
#define vpiSrcSvInitial         124
#define vpiSrcSvGenerate        125
#define vpiSrcSvRange           126 // `[msb:lsb]`
#define vpiSrcSvFunction        127
#define vpiSrcSvTask            128
#define vpiSrcSvImport          129
#define vpiSrcSvTypedef         130
// vpiSourceKind values of a source_node: VHDL
#define vpiSrcVhdlEntity        200
#define vpiSrcVhdlArchitecture  201
#define vpiSrcVhdlPackage       202
#define vpiSrcVhdlPackageBody   203
#define vpiSrcVhdlConfiguration 204
#define vpiSrcVhdlContext       205 // context declaration
#define vpiSrcVhdlLibraryClause 206
#define vpiSrcVhdlUseClause     207
#define vpiSrcVhdlContextRef    208
#define vpiSrcVhdlComponent     209 // component declaration
#define vpiSrcVhdlInstance      210 // component / entity / configuration instantiation
#define vpiSrcVhdlGenericMap    211
#define vpiSrcVhdlPortMap       212
#define vpiSrcVhdlNamedAssoc    213 // `f => a`
#define vpiSrcVhdlPositionalAssoc 214 // `a`
#define vpiSrcVhdlGenericDecl   217
#define vpiSrcVhdlPortDecl      218
#define vpiSrcVhdlSignalDecl    219
#define vpiSrcVhdlConstantDecl  220
#define vpiSrcVhdlProcess       221
#define vpiSrcVhdlConcurrentAssign 222
#define vpiSrcVhdlGenerate      223
#define vpiSrcVhdlRange         224 // `l downto r`, `l to r`
#define vpiSrcVhdlSubprogram    225
#define vpiSrcVhdlBlock         226
#define vpiSrcVhdlConfigSpec    227 // `for u : c use ...`
#define vpiSrcVhdlVariableDecl  228
#define vpiSrcVhdlTypeDecl      229
// vpiSourceKind values of a source_node: both languages
#define vpiSrcFormal            300 // the formal part of an association
#define vpiSrcActual            301 // the actual part of an association (`open` included)
#define vpiSrcName              302 // the identifier a declaration or instance is named by
#define vpiSrcReference         303 // an identifier that refers to a declaration (a use, not the declaration)
// vpiSourceKind values of a source_region
#define vpiSrcDirective         400 // a compiler directive
#define vpiSrcCondDirective     401 // `ifdef / `elsif / `else / `endif, VHDL `if / `elsif / `else / `end
#define vpiSrcInactive          402 // text of a conditional arm that was not read
#define vpiSrcMacroDefinition   403 // `define
#define vpiSrcFiltered          404 // a translate_off / protected region the compiler dropped
// vpiSourceKind values of a source_occurrence
#define vpiSrcInclude           500
#define vpiSrcMacroExpansion    501
// vpiSourceKind values of a build_setting
#define vpiSrcSettingDefine     600 // +define+ / -D
#define vpiSrcSettingIncdir     601
#define vpiSrcSettingVhdlCond   602 // -vhdlcond
#define vpiSrcSettingLibrary    603 // the library a file is analyzed into
#define vpiSrcSettingTop        604
#define vpiSrcSettingParam      605 // -P
#define vpiSrcSettingLibFile    606 // -v / -y
#define vpiSrcSettingCommandLine 607 // the whole command line
/// @}

// vpiLinkRole values
/// \name Values of vpiLinkRole
/// @{
#define vpiRoleDesignUnit       1
#define vpiRoleDeclaration      2
#define vpiRoleInstance         3
#define vpiRoleConnection       4
#define vpiRoleParamOverride    5
#define vpiRoleRange            6
#define vpiRoleStatement        7
#define vpiRoleExpression       8
/// @}

#endif  // UHDM_VPI_USER_H
