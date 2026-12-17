# The source view

A design may carry a **source view** (`design::Source_view()`, `vpiSourceView`).
The view holds:

- the exact bytes of every file the front end read;
- the source records found in those bytes: syntax nodes, preprocessor regions, include and macro occurrences;
- links from those records to the design's objects.

With the view, a tool can edit a design's sources by rewriting byte ranges of the original text: rename an instance, change a connection, add a port. Every other byte (comments, white space, line endings, encoding) stays as it was.

The view is optional. A front end writes it only when asked (Surelog: `-sourceview`, see Surelog's `docs/source_view.md`). A design without a view is unchanged, and a reader that does not know about views ignores it.

This page covers:

- [Data model](#data-model): the objects, offsets, node / region / occurrence kinds, links.
- [The UHDM extension](#the-uhdm-extension): the model files, the constants, save / restore, `kVersion`.
- [Tools](#tools): `uhdm-source-emit`.

The use models (open a view, find a span, rename, preprocessor-aware edits, VHDL) with compiled C++ are in Surelog's `docs/source_view.md`.

## Data model

```
design
 └─ source_view                 vpiSourceFormatVersion
     ├─ source_file *           the bytes of one file
     │   ├─ source_node *       a syntax construct, nested
     │   ├─ source_region *     preprocessor / directive text
     │   └─ source_occurrence * an include or a macro expansion
     ├─ build_setting *         -D, +incdir, -vhdlcond, libraries, ...
     └─ source_link *           design object -> source_node
```

### source_file

| property | meaning |
|---|---|
| `vpiName` | the path as the build gave it |
| `vpiPhysicalPath` | the absolute path that was read |
| `vpiLanguage` | `vpiSystemVerilogLanguage` (0) or `vpiVhdlLanguage` (1). `vpiSystemVerilogHeader` (2) is defined for an only-included SV file; Surelog writes 0 for it |
| `vhpiLibLogicalNameP` | the library a VHDL file is analyzed into (`work`, or a `-map` library) |
| `vpiSourceContent` | the bytes (a `blob`, see [Bytes](#bytes)) |
| `vpiContentHash` | `algorithm:hex` of the bytes; Surelog writes `fnv1a64:<16 hex digits>` |
| `vpiEncoding` | `vpiEncodingUtf8` (0, ASCII included), `vpiEncodingUtf8Bom` (1), `vpiEncodingLatin1` (2) |
| `vpiFileOrder` | the file's position in the build, from 0 |
| `vpiSynthetic` | a file the front end generated, e.g. Surelog's `vhdl_sv_bind.sv`. It is not on disk |

A file holds its `source_node`s (the roots: the design units), its `source_region`s and its `source_occurrence`s.

### Bytes

`vpiSourceContent` holds the file as read: BOM, CR / CRLF / mixed line endings, tabs, NUL, Latin-1 and invalid UTF-8 bytes included. It is a `blob`:

- the C++ member is a `std::string`;
- the getter returns a `std::string_view`;
- the Cap'n Proto field is `Data`, not `Text`, so nothing is validated or re-encoded.

Every offset in the view counts **bytes** of that blob: half-open `[vpiStartOffset, vpiEndOffset)`, from 0. Offsets are not lines and columns, because a line/column pair cannot say which CR, BOM or Latin-1 byte an edit must keep. The design objects' own locations (`VpiLineNo`, `VpiColumnNo`, ...) are unchanged; the link is what ties the two together.

### source_node

A syntax construct, with these properties:

- `vpiSourceKind`;
- `vpiName`: the name as written, empty for an unnamed construct;
- its byte range;
- its child nodes;
- `Source_occurrence()`: the macro expansion it comes from, if any.

Nodes nest: a child lies inside its parent, and siblings do not overlap. A node's `VpiParent()` is its parent node (or its file), and `Source_file()` is always its file.

| range | kinds |
|---|---|
| 100-130 | SystemVerilog: `vpiSrcSvModule` ... `vpiSrcSvTypedef`, e.g. `Instantiation` (`m #(..) u1 (..), u2 (..);`), `Instance` (`u1 (..)`), `NamedConn` / `OrderedConn` / `DotNameConn` / `WildcardConn`, `NamedParam` / `OrderedParam`, `PortDecl`, `ParamDecl`, `NetDecl`, `VarDecl`, `ContAssign`, `Always`, `Initial`, `Generate`, `Range`, `Function`, `Task`, `Import`, `Typedef` |
| 200-229 | VHDL: `vpiSrcVhdlEntity` ... `vpiSrcVhdlTypeDecl`, e.g. `Architecture`, `Package(Body)`, `Configuration`, `Instance`, `GenericMap` / `PortMap`, `NamedAssoc` / `PositionalAssoc`, `GenericDecl`, `PortDecl`, `SignalDecl`, `ConstantDecl`, `VariableDecl`, `Process`, `ConcurrentAssign`, `Generate`, `Range` (`l downto r`), `Subprogram`, `Block`, `ConfigSpec` |
| 300-303 | both languages: `vpiSrcFormal` / `vpiSrcActual` (the two parts of an association), `vpiSrcName`, `vpiSrcReference` |

The full list, with the text each kind covers, is in `uhdm_vpi_user.h`.

#### Names and references

Every identifier is a node, spelled as written: an escaped SystemVerilog identifier keeps its backslash, and a VHDL name keeps its own case.

- `vpiSrcName` is an identifier that declares or names a construct: a module, a port, a net, a parameter, an enum literal, an instance, a generate label, a VHDL label.
- `vpiSrcReference` is every other identifier: a use.

A declaration of several names (`logic a, b;`, `signal x, y : bit;`) has one name node per name. The node's `vpiName` equals its text.

A use located exactly at its identifier links to its reference node: a `ref_obj`, the base of a select, a function or task call, an import. A constant the front end folded from a parameter or generic links to the reference nodes it was folded from. So the links to the objects that refer to a declaration give every span a rename edits.

### source_region

Text that is not syntax:

| `vpiSourceKind` | the text |
|---|---|
| `vpiSrcDirective` (400) | a compiler directive (`` `include ``, `` `timescale ``, ...), or the pragma comment that opens or closes a filtered region (`translate_off`, `translate_on`) |
| `vpiSrcCondDirective` (401) | one arm's directive: `` `ifdef `` / `` `ifndef `` / `` `elsif `` / `` `else `` / `` `endif ``, VHDL `` `if `` / `` `elsif `` / `` `else `` / `` `end ``. `vpiName` is the keyword, `vpiPredicate` its condition (the macro name; VHDL: `MODE = "fast"`), `vpiSelected` whether the arm was read |
| `vpiSrcInactive` (402) | the text of an arm that was not read. It is not parsed, so it holds no nodes |
| `vpiSrcMacroDefinition` (403) | a `` `define ``, named after the macro; `vpiSelected` is false for a definition in an inactive arm |
| `vpiSrcFiltered` (404) | text the front end dropped: `translate_off` / `synthesis_off` and protected regions |

The arms of one conditional share a `vpiRegionGroup` (0 means no group). Their `vpiSelected` values say which arm the `-D` / `-vhdlcond` settings chose.

### source_occurrence

| `vpiSourceKind` | |
|---|---|
| `vpiSrcInclude` (500) | an `` `include `` at `[start, end)`. `Target_file()` is the included file, which has its own `source_file` |
| `vpiSrcMacroExpansion` (501) | a macro call at `[start, end)`. `Definition()` is the `vpiSrcMacroDefinition` region it used |

`Parent_occurrence()` nests them: the include a file was reached through, or the outer call of a macro passed as an argument (`` `A(`B(x)) ``).

### build_setting

`vpiSourceKind` 600-607 (`Define`, `Incdir`, `VhdlCond`, `Library`, `Top`, `Param`, `LibFile`, `CommandLine`), with `vpiName`, `vpiSettingValue` and `vpiSettingOrigin` (where the setting came from: the command line, a `-f` file, ...). A `Library` setting also names its `source_file`. The `CommandLine` setting holds the whole command, which is enough to rebuild the design after an edit.

### source_link

| property | meaning |
|---|---|
| `Linked_object()` (`vpiLinkedObject`) | a design object: any member of `source_linked_group` |
| `Source_node()` | its text |
| `vpiOriginKind` | how exactly the node is the object's text (below) |
| `vpiLinkRole` | what the text is for the object: `DesignUnit` 1, `Declaration` 2, `Instance` 3, `Connection` 4, `ParamOverride` 5, `Range` 6, `Statement` 7, `Expression` 8 |
| `vpiInstancePath` | for an elaborated object, the instance it belongs to (`work@top.u_a`; a package's object: the package name) |

| `vpiOriginKind` | the linked node is |
|---|---|
| `vpiOriginExact` (1) | the object's own text. A declaration links to its name node, an instance to its instance node, a use to its reference node |
| `vpiOriginShared` (2) | the text of a definition that every elaborated copy shares. `vpiInstancePath` names the copy, so one definition with three instances has three Shared links per object |
| `vpiOriginContaining` (3) | the smallest node containing the object, which has no node of its own (a statement inside a process, a port seen from an instance's port map) |
| `vpiOriginMacro` (4) | text a macro produced. The node is the call (`` `REG(q) ``), or the definition's body for a multi-line macro; one body serves every expansion |
| `vpiOriginSynthetic` (5) | text in a `vpiSynthetic` file |

An object may have several links: a definition object and each elaborated copy, or a VHDL subprogram's package declaration and its body. An object with no link has no text a tool may edit.

The objects that can be linked are listed in `model/source_linked_group.yaml`:

- scopes (modules, interfaces, packages, generate scopes, ...);
- ports, nets, variables;
- expressions (references, selects, constants, calls, operations);
- typespecs;
- processes and statements, tasks and functions;
- generate statements;
- `param_assign`, `range`, `ref_module`, `cont_assign`, `io_decl`, `gen_scope_array`, `attribute`, `def_param`, `enum_const`, `typespec_member`, `modport` and `design`.

## The UHDM extension

The view is plain UHDM model: the generator builds it like every other class.

| file | adds |
|---|---|
| `model/source_view.yaml` | `source_view`: `vpiSourceFormatVersion`, `Source_files()`, `Build_settings()`, `Source_links()` |
| `model/source_file.yaml` | `source_file`, with the `blob` property `vpiSourceContent` |
| `model/source_node.yaml`, `source_region.yaml`, `source_occurrence.yaml`, `build_setting.yaml`, `source_link.yaml` | the records above |
| `model/source_linked_group.yaml` | the group a link's object belongs to |
| `model/design.yaml` | `design::Source_view()` |
| `templates/uhdm_vpi_user.h` | the constants: object types 7000-7013, properties 7020-7037, then the kind values (encodings, origins, roles, node / region / occurrence / setting kinds) |

**`blob`.** This is the model type for raw bytes, added for `vpiSourceContent`. `scripts/classes.py` maps it to a `std::string` member with a `std::string_view` getter, and `scripts/capnp.py` to Cap'n Proto `Data`. The serializer copies it unchanged; `vpi_visitor` (and so `uhdm-dump`) does not print it.

**Saving and restoring.** `Serializer::Save` writes the view with the design, and `Serializer::Restore` reads it back. There is no separate file and no separate API: a restored `design` has `Source_view()` exactly as the front end built it. A reader gets every byte back from the `.uhdm` alone, so the original files need not exist any more.

**Versions.** There are two of them:

- `Serializer::kVersion` (templates/Serializer.cpp) is the version of the `.uhdm` *encoding*. `Restore` refuses a file of another version and returns no design. Bump it whenever a change makes an older file unreadable or misread: a field's width or type changes, a field is reordered or removed, an object type is renumbered. Version 2 widened `vpiColumnNo` / `vpiEndColumnNo` to 32 bits.
- `vpiSourceFormatVersion` is the version of the view's *records*: what the front end puts in them. It changes when a node kind or link rule changes meaning. Surelog writes 1.

Adding an object type renumbers the object types after it, because they are numbered in alphabetical order, as with every model addition. A `.uhdm` written by an older UHDM must then be written again, precompiled libraries included.

## Tools

`uhdm-source-emit FILE.uhdm` reads the view back from the database alone:

| option | does |
|---|---|
| `--out DIR` | writes every file under `DIR`, at its `vpiName` without a leading `/`, byte for byte |
| `--check` | the view is consistent; exit 1 otherwise (below) |
| `--list` | prints every file, node, region, occurrence and link, with the text it covers |
| `--stats` | counts the links by origin and role |

`--check` verifies that:

- each non-synthetic file's bytes equal the file on disk at its physical path;
- every node lies inside its parent and file, and siblings do not overlap;
- a name or reference node's text is its `vpiName`;
- the text no node, region or occurrence covers is white space and comments only, so nothing the design depends on is unrecorded.

A missing input or a `.uhdm` with no view is an error.

`uhdm-dump` prints the view like any other object, without the bytes.
