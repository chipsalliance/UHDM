# UHDM examples

Small, standalone programs that use an installed UHDM. Each one is a single
commented file with a `main()`, built with `pkg-config` the way your own tool
would be built.

| Example | What it shows | Needs Surelog |
| --- | --- | --- |
| [`load_and_walk.cpp`](load_and_walk.cpp) | `Serializer::Restore()` a `.uhdm` file; walk the top modules and print the instances, generate blocks and ports; look up instances and nets by full name with `vpi_handle_by_name()` | no |
| [`build_in_memory.cpp`](build_in_memory.cpp) | Make a small elaborated design with the factory API (`Make<Class>()`), `Save()` it, `Restore()` it, print it with `visit_designs()` and decompile an expression with `ExprEval::prettyPrint()` | no |
| [`hierarchy_html.cpp`](hierarchy_html.cpp) | Write the elaborated hierarchy (instances, generate scopes, parameter values, ports) as one static, foldable HTML page | no |
| [`listener.cpp`](listener.cpp) | A `UhdmListener` that counts the objects of each class, and a `VpiListener` that lists every always block with its sensitivity list | no |
| [`connectivity.cpp`](connectivity.cpp) | Follow one signal through the hierarchy, port by port, with `High_conn()`, `Low_conn()` and `Actual_group()` | no |
| [`python/walk.py`](python/walk.py) | `load_and_walk` through the Python bindings | no (needs the Python module) |

None of them needs Surelog: `build_in_memory` writes `out/design.uhdm`, a
small design built the way Surelog's elaboration lays it out, and the others
read it. With Surelog on the `PATH`, `make surelog` makes a real
`.uhdm` file from the sample design [`data/design.sv`](data/design.sv), and
`make run-surelog` runs the examples on it. No `.uhdm` file is committed: the
format changes between UHDM versions (the object type enum and the Cap'n
Proto schema), and a reader rejects a file of another version.

## Build and run

From the UHDM checkout:

```sh
make install PREFIX=$HOME/uhdm            # build UHDM and install it
make -C examples PREFIX=$HOME/uhdm        # build the examples into examples/out/
make -C examples PREFIX=$HOME/uhdm run    # build_in_memory, then the others on out/design.uhdm
```

The Makefile only needs `pkg-config` and a C++17 compiler; the
[`Makefile`](Makefile) is short. In your own build, the same is:

```sh
export PKG_CONFIG_PATH=$HOME/uhdm/lib/pkgconfig
c++ -std=c++17 my_tool.cpp $(pkg-config --cflags --libs UHDM) -pthread
```

and the sources include `<uhdm/uhdm.h>` (every class, the `Serializer` and
the VPI), plus `<uhdm/vpi_visitor.h>`, `<uhdm/ExprEval.h>`,
`<uhdm/UhdmListener.h>` or `<uhdm/VpiListener.h>` when they use them.

With [Surelog](https://github.com/chipsalliance/Surelog) installed:

```sh
make -C examples PREFIX=$HOME/uhdm surelog       # out/surelog/slpp_all/surelog.uhdm
make -C examples PREFIX=$HOME/uhdm run-surelog
```

`make surelog` runs

```sh
surelog -parse -elabuhdm -nocache data/design.sv -o out/surelog
```

`-elabuhdm` writes the elaborated design (`design::TopModules()`, the
instance tree) as well as the module definitions (`design::AllModules()`);
the examples walk the instance tree. Build Surelog against the same UHDM
version as the examples, or `Restore()` returns no design.

Each program takes its input on the command line:

```sh
out/load_and_walk out/design.uhdm 'top.g_sync[0].u_sync' top.u_wide.clk
out/build_in_memory out/design.uhdm
out/hierarchy_html out/surelog/slpp_all/surelog.uhdm out/hierarchy.html
out/listener out/surelog/slpp_all/surelog.uhdm
out/connectivity out/surelog/slpp_all/surelog.uhdm top.async_in
```

## Connectivity: what UHDM gives, and what it does not

UHDM is not a netlist. It does not give the drivers and loads of a signal,
or a graph of the logic between signals; a synthesis front end such as
[uhdm2rtlil](https://github.com/chipsalliance/uhdm2rtlil) builds that from
it. What the elaborated model does give, and what `connectivity.cpp` uses:

* each `port` of an instance has a `High_conn()`, the expression it is
  connected to in the parent (`clk`, `async_in[0]`, a constant, a
  concatenation, ...), and a `Low_conn()`, the reference to the net inside
  the instance;
* a reference (`ref_obj`, and its subclasses `bit_select`, `part_select`,
  ...) has an `Actual_group()`, the net or variable the name resolves to:
  the same object wherever it is referred to.

So a signal can be followed from a net to the ports it is connected to, and
from there to the nets inside the instances, across generate blocks. Bit and
part selects are reported as they are (`async_in[0]`), not split into bits,
and anything that is not a reference (an expression on a port) ends the
trace. Inside an instance, the statements that refer to a net are found by
walking the processes and comparing `Actual_group()`.

## Python

The Python module is a SWIG wrapper of the VPI. It is built with the shared
library only, and it is not installed by `make install`:

```sh
make release-shared UHDM_WITH_PYTHON=ON       # needs SWIG and the Python 3 headers
make -C examples PREFIX=$HOME/uhdm run         # makes out/design.uhdm (any UHDM install of the same version)
make -C examples PREFIX=$HOME/uhdm run-python UHDM_PYTHONPATH=$PWD/build/python
```

`UHDM_PYTHONPATH` is the directory that holds the `uhdm` package
(`build/python` of the build tree). By hand:

```sh
PYTHONPATH=$PWD/build/python python3 examples/python/walk.py examples/out/design.uhdm
```

`cmake --build build --target PyPackageBuild` installs the package in the
current Python environment instead (`pip install -e`). The Python interpreter
must have been built with shared libraries (for pyenv:
`env PYTHON_CONFIGURE_OPTS="--enable-shared" pyenv install <version>`).

## Real-world users of UHDM

* [uhdm2rtlil](https://github.com/chipsalliance/uhdm2rtlil) is a Yosys
  frontend that reads the UHDM that Surelog writes (SystemVerilog and VHDL)
  and builds RTLIL. It walks the whole elaborated design and refuses, by
  name, any construct it does not handle. Look in
  [`src/frontends/uhdm/`](https://github.com/chipsalliance/uhdm2rtlil/tree/main/src/frontends/uhdm):
  [`module.cpp`](https://github.com/chipsalliance/uhdm2rtlil/blob/main/src/frontends/uhdm/module.cpp)
  handles modules, ports and generate blocks,
  [`expression.cpp`](https://github.com/chipsalliance/uhdm2rtlil/blob/main/src/frontends/uhdm/expression.cpp)
  expressions and
  [`process.cpp`](https://github.com/chipsalliance/uhdm2rtlil/blob/main/src/frontends/uhdm/process.cpp)
  processes.
* The earlier Yosys UHDM plugin:
  [yosys-f4pga-plugins/systemverilog-plugin](https://github.com/chipsalliance/yosys-f4pga-plugins/tree/main/systemverilog-plugin).
* The Verilator UHDM frontend:
  [`UhdmAst.cpp`](https://github.com/antmicro/verilator/blob/uhdm-verilator/src/UhdmAst.cpp).

In this repository, [`util/uhdm-dump.cpp`](../util/uhdm-dump.cpp),
[`util/uhdm-hier.cpp`](../util/uhdm-hier.cpp) and the tests in
[`tests/`](../tests) are more examples; the class reference is
[`docs/class_hierarchy.md`](../docs/class_hierarchy.md).
