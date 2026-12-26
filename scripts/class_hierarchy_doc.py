"""Writes the class reference of the UHDM object model (#207).

  docs/class_hierarchy.md    one section per class, for people and LLMs
  docs/class_hierarchy.json  the same data, machine-readable
  docs/class_hierarchy.puml  the inheritance as a PlantUML class diagram
  docs/class_hierarchy.dot   the inheritance as a Graphviz graph (#73)
  llms.txt                   index of the documentation (llmstxt.org)

The data comes from model/*.yaml through loader.py, the loader the code
generator uses, and the member names and types follow what classes.py
generates.  The output is sorted and has no timestamps: it changes only when
the model does.  `make doc-hierarchy` writes the files, and CI fails when the
committed ones differ from a regeneration.

  python3 scripts/class_hierarchy_doc.py [--output-dirpath DIR] [--check]
"""

import argparse
import json
import os
import sys
from collections import OrderedDict

import config
import loader

ROOT = 'BaseClass'
RELATION_KEYS = ['class', 'obj_ref', 'class_ref', 'group_ref']

# The members BaseClass (alias `any`) declares in templates/BaseClass.h.
BASE_MEMBERS = [
    ('UhdmId', 'uint32_t', 'unique id of the object in its Serializer'),
    ('UhdmType', 'UHDM_OBJECT_TYPE', 'the class of the object (uhdm<class>, uhdm_object_type.h)'),
    ('VpiColumnNo', 'uint32_t', 'start column in the source'),
    ('VpiDefName', 'std::string_view', 'virtual; empty unless the class stores a definition name'),
    ('VpiEndColumnNo', 'uint32_t', 'end column in the source'),
    ('VpiEndLineNo', 'uint32_t', 'end line in the source'),
    ('VpiFile', 'std::string_view', 'source file'),
    ('VpiLineNo', 'uint32_t', 'start line in the source'),
    ('VpiName', 'std::string_view', 'virtual; empty unless the class stores a name'),
    ('VpiParent', 'const BaseClass*', 'the parent object'),
    ('VpiType', 'uint32_t', 'the VPI object type (vpi<Class> constant)'),
]

_PROPERTY_TYPES = {
    'string': 'std::string_view',
    'value': 'std::string_view',
    'delay': 'std::string_view',
    'blob': 'std::string_view',
}


def _upper_first(text):
    return text[:1].upper() + text[1:]


def _own_members(model, models):
    """The members a class declares itself, as classes.py generates them."""
    members = OrderedDict()
    for key, value in model.allitems():
        if key == 'property':
            if value.get('name') == 'type':
                continue  # VpiType(), declared by BaseClass.
            vpi = value.get('vpi')
            member = OrderedDict([
                ('kind', 'property'),
                ('type', _PROPERTY_TYPES.get(value.get('type'), value.get('type'))),
                ('vpi', vpi),
            ])
            members[_upper_first(vpi)] = member
        elif key in RELATION_KEYS:
            name = value.get('name')
            target = value.get('type')
            card = value.get('card')
            if card == 'any' and not name.endswith('s'):
                name += 's'
            cxx_target = 'any' if key == 'group_ref' else target
            if card == 'any':
                cxx_type = f'VectorOf{cxx_target}*'
            else:
                cxx_type = f'const {cxx_target}*'
            member = OrderedDict([
                ('kind', 'relation'),
                ('type', cxx_type),
                ('vpi', value.get('vpi')),
                ('card', card),
                ('target', target),
            ])
            if key == 'group_ref':
                member['group'] = target
            members[_upper_first(name)] = member
    return members


def _vpi_type(model):
    for key, value in model.allitems():
        if key == 'property' and value.get('name') == 'type':
            return value.get('vpiname')
    if model['type'] == 'obj_def':
        return config.make_vpi_name(model['name'])
    return None


def _group_members(models):
    """group name -> the classes a member of that group can be."""
    groups = {}
    for name, model in models.items():
        if model['type'] != 'group_def':
            continue
        allowed = set()
        for key, value in model.allitems():
            if key in ['obj_ref', 'class_ref', 'group_ref', 'class']:
                allowed.add(value.get('name'))
        groups[name] = sorted(allowed)
    return groups


def build(models):
    classes = OrderedDict()
    names = sorted(n for n, m in models.items() if m['type'] != 'group_def')

    base = OrderedDict()
    base['abstract'] = True
    base['ancestors'] = []
    base['children'] = sorted(n for n in names if not models[n].get('extends'))
    base['cxx_type'] = 'UHDM::BaseClass'
    base['header'] = 'uhdm/BaseClass.h'
    base['members'] = OrderedDict()
    for member, cxx_type, note in BASE_MEMBERS:
        base['members'][member] = OrderedDict([
            ('defined_in', ROOT), ('kind', 'base'), ('note', note), ('type', cxx_type)])
    base['parent'] = None
    base['uhdm_type'] = None
    base['vpi_type'] = None
    classes[ROOT] = base

    for name in names:
        model = models[name]
        ancestors = []
        parent = model.get('extends')
        while parent:
            ancestors.append(parent)
            parent = models[parent].get('extends')
        ancestors.append(ROOT)

        # Flatten from the root down: a redeclaration in a subclass wins.
        flat = OrderedDict((m, OrderedDict(v)) for m, v in base['members'].items())
        for owner in list(reversed(ancestors[:-1])) + [name]:
            for member, info in _own_members(models[owner], models).items():
                entry = OrderedDict(info)
                entry['defined_in'] = owner
                previous = flat.get(member)
                if previous is not None:
                    overrides = list(previous.get('overrides', []))
                    overrides.append(previous['defined_in'])
                    entry['overrides'] = overrides
                flat[member] = entry

        info = OrderedDict()
        info['abstract'] = model['type'] == 'class_def'
        info['ancestors'] = ancestors
        info['children'] = sorted(n for n in names if models[n].get('extends') == name)
        info['cxx_type'] = f'UHDM::{name}'
        info['header'] = f'uhdm/{name}.h'
        info['members'] = OrderedDict(
            (m, OrderedDict(sorted(v.items()))) for m, v in sorted(flat.items()))
        info['parent'] = ancestors[0]
        info['uhdm_type'] = f'uhdm{name}'
        info['vpi_type'] = _vpi_type(model)
        classes[name] = info

    for name, info in classes.items():
        info['descendants'] = sorted(n for n, i in classes.items() if name in i['ancestors'])

    # Member -> the highest classes that declare it: a class declares it and
    # none of its ancestors does.
    index = {}
    for name, info in classes.items():
        for member, entry in info['members'].items():
            if entry['defined_in'] != name:
                continue
            declared_above = any(
                member in classes[a]['members'] and classes[a]['members'][member]['defined_in'] == a
                for a in info['ancestors'])
            item = index.setdefault(member, {'highest': [], 'declared_in': []})
            item['declared_in'].append(name)
            if not declared_above:
                item['highest'].append(name)
    for item in index.values():
        item['highest'].sort()
        item['declared_in'].sort()

    return OrderedDict([
        ('classes', classes),
        ('groups', _group_members(models)),
        ('members', OrderedDict(sorted(index.items()))),
    ])


def _anchor(name):
    return name.lower()


def _link(name):
    return f'[{name}](#{_anchor(name)})'


def _tree_lines(data):
    lines = []
    classes = data['classes']

    def walk(name, depth):
        info = classes[name]
        label = f'*{name}* (abstract)' if info['abstract'] else name
        lines.append(f'{"  " * depth}- {label}')
        for child in info['children']:
            walk(child, depth + 1)

    walk(ROOT, 0)
    return lines


def _member_line(member, entry, groups):
    text = f'- `{member}()`: `{entry["type"]}`, defined in {entry["defined_in"]}'
    details = []
    if entry['kind'] == 'relation':
        if 'group' in entry:
            details.append(f'one of group {entry["group"]}: ' + ', '.join(groups.get(entry['group'], [])))
        else:
            details.append(f'to {entry["target"]}')
        details.append('many' if entry.get('card') == 'any' else 'one')
    if entry.get('vpi'):
        details.append(f'VPI `{entry["vpi"]}`')
    if entry.get('note'):
        details.append(entry['note'])
    if entry.get('overrides'):
        details.append('redeclares the one of ' + ', '.join(entry['overrides']))
    if details:
        text += ' (' + '; '.join(details) + ')'
    return text


def write_markdown(data):
    classes = data['classes']
    groups = data['groups']
    concrete = sum(1 for i in classes.values() if not i['abstract'])
    out = []
    out.append('# UHDM class hierarchy')
    out.append('')
    out.append('Generated by `scripts/class_hierarchy_doc.py` from `model/*.yaml` (`make doc-hierarchy`). '
               'Do not edit: CI regenerates this file and fails when it differs. '
               f'{len(classes)} classes: {concrete} concrete, {len(classes) - concrete} abstract. '
               'The same data is in [class_hierarchy.json](class_hierarchy.json).')
    out.append('')
    out.append('## How to use this')
    out.append('')
    out.append('Every class has a section `## <class>` below with its C++ type, header, '
               'object-type enum, whether it is abstract, its ancestors, its direct subclasses, '
               'and ALL its member functions, inherited ones included, each with the class that defines it.')
    out.append('')
    out.append('- Q: Can I call `VpiName()` on a `ref_obj`? '
               'A: look up `VpiName()` in the members of [ref_obj](#ref_obj). '
               'Each member is listed with the class that defines it, so the list answers this without following the inheritance.')
    out.append('- Q: What is the nearest class I can cast to and still call `Typespec()`? '
               'A: look up `Typespec()` in the [member index](#member-index). '
               'It lists the highest classes that declare the member, such as `expr`; every descendant of those classes has it too.')
    out.append('- Q: How do I cast? '
               'A: `UHDM::any` is `UHDM::BaseClass`. Use `any_cast<const UHDM::expr*>(obj)`, or `obj->Cast<const UHDM::expr*>()`. '
               'Either returns `nullptr` when the object is not an `expr` or a subclass of it. '
               'To test the exact class, compare `obj->UhdmType()` with `UHDM::uhdmexpr`. '
               'Relations to a group (type `any`) take the target class as a template argument: `obj->Actual_group<UHDM::net>()`.')
    out.append('- Q: Is a class abstract? '
               'A: its section says "Abstract: yes". An abstract class (a `class_def` in the model) is never instantiated: '
               'it has no factory in the Serializer, and an object\'s `UhdmType()` is never its enum value. '
               'Concrete classes (`obj_def`) are the ones a database contains.')
    out.append('')
    out.append('## Inheritance tree')
    out.append('')
    out.append('Abstract classes are in italics and marked "(abstract)".')
    out.append('')
    out.extend(_tree_lines(data))
    out.append('')
    out.append('## Member index')
    out.append('')
    out.append('Each member function, the highest classes that declare it '
               '(every descendant has it), and every class that declares it.')
    out.append('')
    for member, item in data['members'].items():
        line = f'- `{member}()`: highest: {", ".join(item["highest"])}'
        others = [c for c in item['declared_in'] if c not in item['highest']]
        if others:
            line += f'; also redeclared in: {", ".join(others)}'
        out.append(line)
    out.append('')
    out.append('## Groups')
    out.append('')
    out.append('A relation to a group returns `any*` (or `VectorOfany*`): its object is of one of the classes of the group, or of a subclass of one.')
    out.append('')
    for group, members in sorted(groups.items()):
        out.append(f'- {group}: {", ".join(members)}')
    out.append('')

    for name, info in classes.items():
        out.append(f'## {name}')
        out.append('')
        out.append(f'- Class: `{name}`, C++ type `{info["cxx_type"]}`, header `<{info["header"]}>`')
        if info['uhdm_type']:
            out.append(f'- Object type enum: `UHDM::{info["uhdm_type"]}`')
        if info['vpi_type']:
            out.append(f'- VPI type: `{info["vpi_type"]}`')
        out.append(f'- Abstract: {"yes" if info["abstract"] else "no"}')
        chain = ' -> '.join([name] + info['ancestors'])
        out.append(f'- Ancestors: {chain if info["ancestors"] else "none (root; alias `any`)"}')
        out.append(f'- Direct subclasses: {", ".join(info["children"]) if info["children"] else "none"}')
        out.append(f'- Descendants: {len(info["descendants"])}')
        out.append(f'- Members of {name} ({len(info["members"])}, inherited ones included):')
        for member, entry in info['members'].items():
            out.append('  ' + _member_line(member, entry, groups))
        out.append('')
    return '\n'.join(out)


def write_plantuml(data):
    out = ['@startuml', "' Generated by scripts/class_hierarchy_doc.py; do not edit.", 'hide empty members']
    for name, info in data['classes'].items():
        out.append(f'{"abstract class" if info["abstract"] else "class"} {name}')
    for name, info in data['classes'].items():
        if info['parent']:
            out.append(f'{info["parent"]} <|-- {name}')
    out.append('@enduml')
    return '\n'.join(out) + '\n'


def write_dot(data):
    """The inheritance as a Graphviz digraph: concrete classes (obj_def) blue,
    abstract ones (class_def) green, each node listing in red the groups the
    class is a member of.  The edges to BaseClass, which every root class has,
    are left out: they only clutter the graph (#73).  `make doc-hierarchy-svg`
    renders it."""
    member_of = {}
    for group, allowed in data['groups'].items():
        for name in allowed:
            member_of.setdefault(name, []).append(group)
    out = ['// Generated by scripts/class_hierarchy_doc.py; do not edit.',
           'digraph uhdm {',
           '  rankdir=LR;',
           '  node [shape=box, style=filled, fontname="Helvetica", fontsize=10];',
           '  edge [dir=back, arrowtail=empty];']
    for name, info in data['classes'].items():
        if name == ROOT:
            continue
        color = 'palegreen' if info['abstract'] else 'lightblue'
        groups = sorted(member_of.get(name, []))
        if groups:
            label = (f'<{name}<BR/><FONT COLOR="red" POINT-SIZE="8">'
                     f'{"<BR/>".join(groups)}</FONT>>')
        else:
            label = f'"{name}"'
        out.append(f'  {name} [fillcolor={color}, label={label}];')
    for name, info in data['classes'].items():
        if info['parent'] and info['parent'] != ROOT:
            out.append(f'  {info["parent"]} -> {name};')
    out.append('}')
    return '\n'.join(out) + '\n'


def write_llms_txt():
    return '\n'.join([
        '# UHDM',
        '',
        '> Universal Hardware Data Model: a C++ object model, VPI API and Cap\'n Proto '
        'database (.uhdm) for SystemVerilog and VHDL designs. The C++ classes are generated '
        'from the model in model/*.yaml.',
        '',
        '## Docs',
        '',
        '- [README](README.md): overview, build, linking, the release artifacts',
        '- [Class hierarchy](docs/class_hierarchy.md): every class with its ancestors, '
        'subclasses, abstract or not, and all its members with the class that defines each',
        '- [Class hierarchy (JSON)](docs/class_hierarchy.json): the same data, machine-readable',
        '- [Skill: using UHDM](.claude/skills/uhdm-usage/SKILL.md): load, navigate, cast, fold '
        'constants, elaborate, the tools, changing the model',
        '- [Examples](examples/README.md): standalone programs built against an installed UHDM '
        '(load and walk, build in memory, hierarchy as HTML, listeners, port connectivity, Python)',
        '- [uhdm2rtlil](https://github.com/chipsalliance/uhdm2rtlil): a real-world user, the Yosys '
        'frontend that turns a UHDM design into RTLIL; see src/frontends/uhdm/',
        '',
        '## Model',
        '',
        '- [model/](model/): the model, one YAML file per class (obj_def: concrete, class_def: abstract, group_def: group)',
        '- [model/models.lst](model/models.lst): the list of model files',
        '',
        '## Optional',
        '',
        '- [Class diagram (PlantUML)](docs/class_hierarchy.puml): the inheritance only',
        '- [Class graph (Graphviz)](docs/class_hierarchy.dot): the inheritance, concrete classes blue, '
        'abstract ones green, with the groups each class is a member of; `make doc-hierarchy-svg` renders it',
        '- [templates/BaseClass.h](templates/BaseClass.h): the root class, alias `any`',
        '',
    ])


def outputs(data):
    return OrderedDict([
        (os.path.join('docs', 'class_hierarchy.md'), write_markdown(data) + '\n'),
        (os.path.join('docs', 'class_hierarchy.json'), json.dumps(data, indent=1, sort_keys=True) + '\n'),
        (os.path.join('docs', 'class_hierarchy.puml'), write_plantuml(data)),
        (os.path.join('docs', 'class_hierarchy.dot'), write_dot(data)),
        ('llms.txt', write_llms_txt()),
    ])


def _main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--output-dirpath', dest='output_dirpath', default=config.get_source_dirpath(),
                        help='Where docs/ and llms.txt go (default: the source tree)')
    parser.add_argument('--check', action='store_true',
                        help='Write nothing; fail if a file differs from a regeneration')
    args = parser.parse_args()

    data = build(loader.load_models())
    stale = []
    for relpath, content in outputs(data).items():
        filepath = os.path.join(args.output_dirpath, relpath)
        current = None
        if os.path.exists(filepath):
            with open(filepath, 'rt', encoding='utf-8', newline='') as strm:
                current = strm.read()
        if current == content:
            continue
        if args.check:
            stale.append(relpath)
            continue
        os.makedirs(os.path.dirname(filepath) or '.', exist_ok=True)
        with open(filepath, 'wt', encoding='utf-8', newline='\n') as strm:
            strm.write(content)
        print(f'Wrote {filepath}')

    if stale:
        print('Out of date (run `make doc-hierarchy` and commit): ' + ', '.join(stale))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(_main())
