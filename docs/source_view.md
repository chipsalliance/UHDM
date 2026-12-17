# The source view

A design may carry a **source view** (`design::Source_view()`, `vpiSourceView`):
the exact bytes of every file the front end read, the source records found in
them, and links from those records to the design's objects.  A tool can then
edit the design's sources -- rename an instance, change a connection, add a
port -- by rewriting byte ranges of the original text, and leave every other
byte (comments, whitespace, line endings, encoding) as it was.

The view is optional.  A front end writes it only when asked (Surelog:
`-sourceview`); a design without it is unchanged, and a reader that does not
know it ignores it.

## Objects

| object | holds |
|---|---|
| `source_view` | `vpiSourceFormatVersion`, the `source_file`s in reading order, the `build_setting`s, the `source_link`s |
| `source_file` | `vpiName` (as given), `vpiPhysicalPath`, `vpiLanguage`, `vhpiLibLogicalNameP`, `vpiSourceContent` (the bytes), `vpiContentHash`, `vpiEncoding`, `vpiFileOrder`, `vpiSynthetic`; its `source_node`s, `source_region`s and `source_occurrence`s |
| `source_node` | a syntax construct: `vpiSourceKind`, `vpiName` as written, `[vpiStartOffset, vpiEndOffset)`, child nodes, the macro expansion it comes from |
| `source_region` | preprocessor / tool-directive text: a directive, a conditional directive with its `vpiPredicate` and `vpiSelected`, inactive text, a macro definition, filtered text.  The arms of one conditional share `vpiRegionGroup` |
| `source_occurrence` | an include (`vpiTargetFile`) or a macro expansion (`vpiSourceDefinition`), nested by `vpiParentOccurrence` |
| `source_link` | `vpiLinkedObject` (a design object) to `source_node`, with `vpiOriginKind`, `vpiLinkRole` and, for an elaborated object, `vpiInstancePath` |
| `build_setting` | a define, include directory, VHDL condition, library, top, parameter override, library file, or the command line |

The constants (object types 7000-7013, properties 7020-7037, the kind
values) are in `uhdm_vpi_user.h`.

## Offsets

Offsets are **bytes** of `vpiSourceContent`, half-open, 0-based.  They are not
lines and columns: a line/column pair cannot say which CR, BOM or Latin-1 byte
an edit must keep.  The UHDM locations of the design objects (`VpiLineNo`,
`VpiColumnNo`, ...) are unchanged; the link is what ties the two together.

`vpiSourceContent` is a `blob`: raw bytes, NUL and non-UTF-8 bytes included,
stored as Cap'n Proto `Data`.  The getter returns a `std::string_view`.

## Origins

| `vpiOriginKind` | the linked node is |
|---|---|
| Exact | the object's own text |
| Shared | the text of a definition shared by every elaborated copy; `vpiInstancePath` names the copy |
| Containing | the smallest text that contains the object (no node of its own) |
| Macro | text produced by a macro expansion |
| Synthetic | text the front end generated (a `vpiSynthetic` file) |

An object with no link has no text a tool may edit.

## Names

Every identifier is a node, spelled as written (an escaped SystemVerilog
identifier with its backslash, a VHDL name in its own case): `vpiSrcName`
where it declares or names a construct, `vpiSrcReference` everywhere it is
used.  A reference located exactly at its identifier (a `ref_obj`, the base of
a select) links to that node, so the links to the objects that refer to a
declaration give every span a rename edits.

## Tools

`uhdm-source-emit FILE.uhdm` reads the view back from the database alone:
`--out DIR` writes every file (byte for byte), `--check` compares each
non-synthetic file with the file on disk at its physical path, checks that the
nodes nest inside their file and that a name or reference node is its name
as written, and
that the text no node, region or occurrence covers is whitespace and comments
only; `--list` prints every record with the text it covers, `--stats` the
counts of links by origin and role.

## Compatibility

A design without a view is written and read as before.  Adding the new
object types renumbers the object types after them (they are numbered in
alphabetical order), as every model addition does: a `.uhdm` file written by
an older UHDM must be written again (precompiled libraries included).
