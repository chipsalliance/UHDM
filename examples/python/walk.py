"""walk.py: load_and_walk.cpp through the Python bindings.

Reads a .uhdm file and prints its instance tree, with the ports of every
instance and what they are connected to in the parent.

    PYTHONPATH=<UHDM build>/python python3 python/walk.py out/design.uhdm [full name...]

The `uhdm` module is the SWIG wrapper of the C VPI (vpi_iterate, vpi_scan,
vpi_handle, vpi_get, vpi_get_str), so this walk goes through the VPI
relations (vpiModule, vpiPort, vpiHighConn, ...) where the C++ example uses
the class accessors.  examples/README.md says how to build the module.
"""

import os
import sys

from uhdm import uhdm, util

DIRECTIONS = {uhdm.vpiInput: "input", uhdm.vpiOutput: "output", uhdm.vpiInout: "inout"}


def conn_text(conn):
    """The text of a port connection: `clk`, `async_in[0]`, ..."""
    text = util.vpi_get_str_val(uhdm.vpiName, conn)
    if util.vpi_is_type(uhdm.vpiBitSelect, conn):
        index = uhdm.vpi_handle(uhdm.vpiIndex, conn)
        if index is not None:
            text += "[" + util.vpi_get_str_val(uhdm.vpiDecompile, index) + "]"
    return text or util.vpi_get_str_val(uhdm.vpiDecompile, conn)


def walk_instance(inst, depth):
    indent = "  " * depth
    name = util.vpi_get_str_val(uhdm.vpiName, inst)
    def_name = util.vpi_get_str_val(uhdm.vpiDefName, inst)
    print(f"{indent}{name} ({def_name})")
    for port in util.vpi_iterate_gen(uhdm.vpiPort, inst):
        direction = DIRECTIONS.get(uhdm.vpi_get(uhdm.vpiDirection, port), "?")
        line = f"{indent}  port {direction} {util.vpi_get_str_val(uhdm.vpiName, port)}"
        # vpiHighConn: the expression in the parent; none on a top module.
        high = uhdm.vpi_handle(uhdm.vpiHighConn, port)
        if high is not None:
            line += " <- " + conn_text(high)
        print(line)
    walk_scope(inst, depth + 1)


def walk_scope(scope, depth):
    """The instances and generate blocks of a module instance or gen scope."""
    for sub in util.vpi_iterate_gen(uhdm.vpiModule, scope):
        walk_instance(sub, depth)
    for gen_array in util.vpi_iterate_gen(uhdm.vpiGenScopeArray, scope):
        name = util.vpi_get_str_val(uhdm.vpiName, gen_array)
        print(f"{'  ' * depth}{name} (generate block)")
        for gen_scope in util.vpi_iterate_gen(uhdm.vpiGenScope, gen_array):
            walk_scope(gen_scope, depth + 1)


def main(path, names):
    if not os.path.isfile(path):
        print(f"{path}: no such file", file=sys.stderr)
        return 1
    # Keep the Serializer alive while the handles are in use: it owns the
    # objects.
    serializer = uhdm.Serializer()
    designs = serializer.Restore(path)
    if not designs:
        print(f"{path}: no design", file=sys.stderr)
        return 1
    for design in designs:
        print(f"design {util.vpi_get_str_val(uhdm.vpiName, design)}")
        tops = list(util.vpi_iterate_gen(uhdm.uhdmtopModules, design))
        if not tops:
            print("no instance tree (the file was written without elaboration)")
            continue
        print("instance tree:")
        for top in tops:
            walk_instance(top, 1)
    # Look up full names, as load_and_walk.cpp does: a None scope searches
    # from the top of the design.  Python releases the handles.
    for name in names:
        h = uhdm.vpi_handle_by_name(name, None)
        if h is None:
            print(f"{name}: not found")
        else:
            print(f"{name}: {util.vpi_get_str_val(uhdm.vpiFullName, h)}")
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(f"usage: {sys.argv[0]} <file.uhdm> [full name...]", file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1], sys.argv[2:]))
