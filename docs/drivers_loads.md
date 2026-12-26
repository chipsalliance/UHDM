# Drivers and loads (vpiDriver, vpiLoad)

IEEE 1800-2017 37.17 and 37.18 give every net and variable a `vpiDriver`
and a `vpiLoad` iteration: the objects that write it and the objects that
read it.  A UHDM model leaves them empty until the `DriversLoads` pass
([`templates/DriversLoads.h`](https://github.com/chipsalliance/UHDM/blob/master/templates/DriversLoads.h)) fills them in
(chipsalliance/UHDM#1101).  Surelog runs the pass when it is given
`-driversloads`.

```c++
#include <uhdm/DriversLoads.h>

UHDM::DriversLoads pass(&serializer);
pass.listenDesigns(designs);  // collect
pass.fill();                  // write nets::Drivers() / Loads(),
                              // variables::Variable_drivers() / _loads()
```

Then, from VPI:

```c++
vpiHandle it = vpi_iterate(vpiDriver, net_h);   // or vpiLoad
while (vpiHandle d = vpi_scan(it)) { /* vpi_get(vpiType, d) ... */ }
```

## What is recorded

| Construct | Drivers | Loads |
|---|---|---|
| `assign b = a;` (`cont_assign`, also `wire b = a;`) | b: the `cont_assign` | a: the `cont_assign` |
| input port | its low conn (inside the instance): the `port` | its high conn (in the parent): the `port` |
| output port | its high conn: the `port` | its low conn: the `port` |
| inout, ref port, port without a direction | both conns: the `port` | both conns: the `port` |
| primitive terminal (`and g(o, a, b)`) | output terminal: the `prim_term` | input terminal: the `prim_term` |
| inout terminal | the `prim_term` | the `prim_term` |
| `x = y;`, `x <= y;` (`assignment`), `assign x = y;` in a procedure (`assign_stmt`), `force` | x: the statement | y: the statement |
| `if`, `case` (and case item expressions), `while`, `do while`, `repeat`, `for`, `wait`, `return`, `@(posedge clk)` (`event_control`), immediate assertions, `foreach` (the array) | | the signals read: the statement |
| a task or function call made as a statement (`$display(x)`, `t(x)`) | | its arguments: the call |

* An index is read: `a[i] = b;` loads i (and b) and drives a.
* A call inside an expression (`x = f(y);`) is part of the expression: y is
  a load of the assignment.
* The arguments of a call made as a statement are loads, also an output or
  inout argument (the direction belongs to the callee, not to the call).
* The initial value of a variable (`logic v = 1;`) is not a driver.

## Choices

* **Per object, not per bit.**  `assign b[0] = a;` records the `cont_assign`
  as a driver of `b`.  The driver itself (its left-hand side) says which bits.
* **Structure members and interface signals.**  `s.f = x;` is recorded on
  `s`, `intf.sig = x;` on `sig`: the first net or variable of the path.
* **Local to the scope of the net, the port is the boundary.**  The nets on
  the two sides of a port are not collapsed: an input port of a child
  instance is a load of the parent's net it connects to, and the driver of
  the child's net.  Follow the port's `vpiLowConn` / `vpiHighConn` to cross
  the hierarchy.  An input port of the top module drives its net (from the
  outside world).
* **`vpiLocalDriver` / `vpiLocalLoad` are not filled.**
* **Statements.**  A statement records what it writes and reads itself
  (`if (c)` loads c), not the statements nested in it.
* Everything the listener walks is filled: the elaborated instance tree and,
  when the model has them, the module definitions (`uhdmallModules`).

## The model

`nets` `vpiDriver` / `vpiLoad` (and `vpiLocalDriver` / `vpiLocalLoad`) are
typed by the groups `net_drivers` / `net_loads`: ports, `force`,
`cont_assign`, `cont_assign_bit`, `prim_term`, `assign_stmt`, and, because
Surelog represents a module-level `logic` / `reg` as a net, the procedural
statements (`atomic_stmt`, `for_stmt`, `foreach_stmt`) and the calls
(`tf_call`, which extends `expr` rather than `atomic_stmt` here).  Before #1101
`net_drivers` and `net_loads` were empty classes no class extended, so
nothing could be stored there.  The `.uhdm` encoding of the relations is
unchanged (a list of object references), and so are the object type
numbers.  `variable_drivers_group` and `variable_loads_group` (#1102) also
accept a `prim_term` and a `tf_call` (a task call such as `t(x)` was
rejected before), and `variable_loads_group` a port.

Without the pass nothing changes: the relations stay empty.
