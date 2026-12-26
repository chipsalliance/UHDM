---
name: uhdm-usage
description: How to use UHDM from C++. Use it when you read or write a .uhdm file (Serializer Restore/Save, surelog.uhdm from Surelog -parse / -elabuhdm), walk a UHDM design (allModules vs topModules, folded vs elaborated, C++ accessors vs vpi_iterate/vpi_scan, UhdmListener/VpiListener, visit_designs), cast UHDM objects (any_cast, Cast<>, UhdmType() and the uhdm<class> enum), or need to know which class has a member such as VpiName() or Typespec(). Also use it to fold constants with ExprEval, clone with clone_tree, elaborate with ElaboratorContext, run the uhdm-dump / uhdm-hier / uhdm-cmp / uhdm-lint / uhdm-source-emit tools, or regenerate the code and docs after you edit model/*.yaml.
---

# Using UHDM

UHDM is a C++ object model of SystemVerilog and VHDL designs, with a VPI API
on top of it. A design is stored in a `.uhdm` file, which is a Cap'n Proto
message. Every class is generated from `model/*.yaml`.

Before you guess a class or member name, look it up:
- **`docs/class_hierarchy.md`** has one `## <class>` section per class. Each
  section gives the C++ type, the header, the `uhdm<class>` enum value, whether
  the class is abstract, its ancestors and subclasses, and *every* member
  (inherited ones included) with the class that defines it. Its "Member index"
  answers "what is the highest class with `Typespec()`?".
- **`docs/class_hierarchy.json`** holds the same data. Query it with `jq`, e.g.
  `jq '.classes.ref_obj.members | keys' docs/class_hierarchy.json`.
- Headers are in `build/generated/uhdm/<class>.h`, or `include/uhdm/` after
  install.

For working code, start from **`examples/`** (`examples/README.md`): small
programs with a `main()` that build against an install with
`pkg-config --cflags --libs UHDM` (`make -C examples PREFIX=...`). They load
and walk a design, build one in memory and save it, write the hierarchy as
HTML, use both listeners, trace a signal through `High_conn()` /
`Low_conn()` / `Actual_group()`, and walk in Python. For a full front end
that walks the whole elaborated design, see
[uhdm2rtlil](https://github.com/chipsalliance/uhdm2rtlil) (the Yosys
frontend, `src/frontends/uhdm/`: module, port, expression, process and
generate handling).

## 1. Load and save

```cpp
#include <uhdm/uhdm.h>          // every class, Serializer, vpi_uhdm.h
using namespace UHDM;

Serializer serializer;          // owns every object it restores or makes
std::vector<vpiHandle> designs = serializer.Restore(std::string("slpp_all/surelog.uhdm"));
if (designs.empty()) { /* missing file, or written by another UHDM version */ }
const design* d = UhdmDesignFromVpiHandle(designs[0]);
...
serializer.Save(std::string("out.uhdm"));  // writes what is reachable from the designs
```
- Pass a `std::string` or a `std::filesystem::path`. A bare string literal
  does not compile: the call is ambiguous between the two overloads.

- `Restore()` purges the Serializer first. `RestoreAppend()` keeps the
  objects already there, which is how precompiled libraries are linked in.
  Both have `std::istream` overloads, and so does `Save()`.
- Build from scratch with `serializer.MakeDesign()`, `MakeModule_inst()`,
  `MakeModule_instVec()`, ... (one `Make<Class>()` and one `Make<Class>Vec()`
  per concrete class). Get a handle for the VPI and the listeners with
  `vpiHandle h = serializer.MakeUhdmHandle(uhdmdesign, d);`.
- Surelog writes `slpp_all/surelog.uhdm`, under `-o <dir>` if one is given:
  - `surelog -parse top.sv` writes the folded model.
  - `surelog -parse -elabuhdm top.sv` also runs UHDM's full elaboration.
  - Add `-nocache` for one-off runs, and `-top <module>` to pick the top.

## 2. Navigate

`design` has two trees:
- `AllModules()` (also `AllPackages()`, `AllClasses()`, `AllInterfaces()`,
  `AllPrograms()`, `AllUdps()`) holds the **definitions**, one per module.
  Parameters there are unresolved: `P = 2+3` is still an `operation`.
- `TopModules()` holds the **instance tree**: `top->Modules()`, then
  `Modules()` again below that, and so on. Its objects are per instance.
  `vpi_get(vpiElaborated, designHandle)` is 1 once the full elaboration has
  run (Surelog `-elabuhdm`, or §4).

Use the C++ accessors (null when empty; a `VectorOf<x>*` is a `std::vector<x*>*`):
```cpp
if (d->TopModules())
  for (const module_inst* top : *d->TopModules())
    if (top->Modules())
      for (const module_inst* sub : *top->Modules())
        std::cout << sub->VpiName() << " of " << sub->VpiDefName() << "\n";
```
Or use the VPI (IEEE 1800 ch. 38 routines, plus the `uhdm<relation>` constants):
```cpp
vpiHandle it = vpi_iterate(uhdmtopModules, designs[0]);
while (vpiHandle h = vpi_scan(it)) {
  std::cout << vpi_get_str(vpiName, h) << " " << vpi_get(vpiType, h) << "\n";
  vpi_release_handle(h);
}
vpi_release_handle(it);
```
To get from a handle to its object, use
`(const BaseClass*)((const uhdm_handle*)h)->object` (`UhdmDesignFromVpiHandle(h)`
for a design).
To get from an object to a handle, use `NewVpiHandle(obj)`. Release every
handle you get, and do not use a handle after releasing it.

To find an object by name, `vpi_handle_by_name(name, scope)`:
- a direct member of `scope` (`"clk"`), as `GetByVpiName()` finds it;
- a hierarchical name relative to `scope` (`"u_core.u_alu.acc"`, through
  generate blocks: `"g[2].u"`), or an absolute one (`"top.u_core"`; Surelog's
  `"work@top..."` full names work too);
- with a NULL scope, from the top of "the design": the designs of every
  live Serializer (`Serializer::LiveDesigns()`). Pass a design handle as the
  scope when several Serializers are alive.
An escaped identifier (`\foo.bar `) is not split on its dot. For many
lookups, walk once and keep a map from `VpiFullName()` to the object: the
objects live as long as the Serializer.

To walk the whole design:
- **`UhdmListener`** (`<uhdm/UhdmListener.h>`) walks objects. Override
  `enter<Class>` / `leave<Class>` and call `listenAny(d)`:
  ```cpp
  class CountNets final : public UhdmListener {
   public:
    int count = 0;
    void enterLogic_net(const logic_net* object) final { ++count; }
  };
  ```
- **`VpiListener`** (`<uhdm/VpiListener.h>`) walks handles:
  `enter<Class>(const <class>*, vpiHandle)`, started with
  `listenDesigns(designs)`. `ElaboratorListener` and uhdm-lint use it.
- **`visit_designs(designs, std::cout)`** (`<uhdm/vpi_visitor.h>`) prints the
  text dump that uhdm-dump prints.

## 3. Cast

`UHDM::any` is `UHDM::BaseClass`. Relations to a group return `any*`, or
`VectorOfany*` for many.
```cpp
const any* rhs = pa->Rhs();
if (const expr* e = any_cast<const expr*>(rhs)) { ... }   // nullptr if not an expr (or subclass)
if (rhs->UhdmType() == uhdmoperation) { ... }               // exact class test
const expr* e2 = rhs->Cast<const expr*>();                  // member form, same result
const net* n = ref->Actual_group<net>();                    // typed getter on a group relation
```
- `any_cast` is a global function from `RTTI.h`. Use it, not `dynamic_cast`.
- To find the class to cast to, look the member up in the docs "Member
  index". For example, `Typespec()` is first declared in `expr`, so cast to
  `expr`, not to every leaf. `VpiName()` and `VpiDefName()` are virtual on
  `BaseClass` and return "" unless the class stores them.
- `VpiType()` is the VPI constant (e.g. `vpiRefObj`). `UhdmType()` is the
  UHDM enum (`uhdmref_obj`, from `<uhdm/uhdm_object_type.h>`).

## 4. Constants, elaboration, cloning

```cpp
#include <uhdm/ExprEval.h>
ExprEval eval;
bool invalid = false;
expr* folded = eval.reduceExpr(rhs, invalid, /*inst=*/m, /*pexpr=*/pa, /*muteErrors=*/true);
if (!invalid && folded->UhdmType() == uhdmconstant) { ... }   // P = 2+3 -> constant 5
int64_t v = eval.get_value(invalid, folded);                   // the value as an integer
```
`reduceExpr` returns the original object when it cannot fold. `inst` is the
scope used to look up names.

```cpp
#include <uhdm/ElaboratorListener.h>
ElaboratorContext context(&serializer, /*debug=*/false);
context.m_elaborator.listenDesigns(designs);   // vpiElaborated is now 1

#include <uhdm/clone_tree.h>
ElaboratorContext ctx(&serializer, /*debug=*/false, /*muteErrors=*/true);
BaseClass* copy = clone_tree(obj, &ctx);       // deep copy, owned by the same Serializer
```
Clone with an `ElaboratorContext`. A plain `CloneContext` crashes on
instances: `module_inst::DeepClone` calls the elaborator.

## 5. Pitfalls

- **Abstract classes** (`class_def` in the model; "Abstract: yes" in the
  docs, e.g. `expr`, `typespec`, `scope`, `nets`) have no `Make<Class>()`.
  Make a concrete subclass instead. No object's `UhdmType()` is ever an
  abstract class's enum.
- **Ownership**: the Serializer owns everything. Never `delete` an object.
  Objects live until the Serializer is destroyed, `Purge()`d or `Restore()`d
  again, and a Serializer must outlive every pointer into it.
  `Erase(obj)` drops one object. `GarbageCollect()` drops whatever no design
  reaches.
- **Sharing**: the elaborated tree shares objects across instances, e.g.
  typespecs, and package tasks and functions bound to one elaborated copy.
  Editing an object in place changes every instance that points at it, so
  clone it first. `VpiParent()` names one owner only.
- **Two trees**: a question about values or instances belongs on
  `TopModules()`; a question about the code as written belongs on
  `AllModules()`. Folded objects can hold unresolved expressions, so fold
  them with `ExprEval` or use the elaborated tree.
- **Versions**: a .uhdm file can be read only by the UHDM version (schema
  and enum values) that wrote it. `Restore` returns no designs when the
  version differs.

## 6. Tools (`build/bin`, installed to `bin/`)

| Tool | Use |
|---|---|
| `uhdm-dump [--elab] [--stats] [--verbose] f.uhdm [golden]` | text dump (`visit_designs`); `--elab` elaborates first; with a golden file, the exit code says whether they match |
| `uhdm-hier f.uhdm [--line]` | the instance hierarchy, with line info under `--line` |
| `uhdm-cmp a.uhdm b.uhdm` | structural compare: 0 equal, <0 different (255 in a shell), >0 error |
| `uhdm-lint f.uhdm` | reports unsupported constructs and model problems |
| `uhdm-source-emit [--out DIR] [--check] [--list] [--stats] f.uhdm` | rebuilds the sources from the database's source view (`docs/source_view.md`; Surelog `-sourceview`) |

All of them accept `--version`. Python counterparts are in `util/*.py`, for a
build with `UHDM_WITH_PYTHON=ON` (see the README, "Python API").

## 7. Building, and changing the model

```sh
make release && make test                 # build/, tests through ctest
make install PREFIX=$HOME/uhdm            # include/uhdm, lib, lib/pkgconfig/UHDM.pc, share/uhdm/UHDM.capnp
make -C examples PREFIX=$HOME/uhdm run    # build and run the examples against that install
make doc-hierarchy                        # regenerate docs/class_hierarchy.* and llms.txt
```
After an edit to `model/*.yaml` (a new member or class; add a new file to
`model/models.lst`):
1. `make release` regenerates `build/generated/` (scripts/generate.py) and
   rebuilds.
2. `make doc-hierarchy`, then commit the docs. CI's
   `make doc-hierarchy-check` fails on stale docs.
3. A model change changes the .uhdm schema: Surelog and readers must be
   rebuilt against it.

The C++ code of a class comes from `scripts/classes.py` and
`templates/class_header.h`. Hand-written code (ExprEval, the elaborator,
the Serializer) lives in `templates/*.cpp|h`.
