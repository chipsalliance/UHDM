"""Sphinx configuration of the UHDM documentation (#40).

The API reference comes from the Doxygen comments of the hand-written
headers.  Those headers are templates: scripts/generate.py writes the real
ones (no compiler needed), Doxygen reads them into XML, and breathe renders
the XML.  The Markdown docs are read with MyST.

  pip install -r docs/requirements.txt   # and Doxygen
  sphinx-build -W -b html docs build/docs
"""
import os
import posixpath
import re
import subprocess
import sys

DOCS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(DOCS)
BUILD = os.path.join(ROOT, 'build', 'docs-gen')

# The headers the API reference documents (templates/ written by the
# generator into BUILD/uhdm).
API_HEADERS = [
    'BaseClass.h', 'Serializer.h', 'vpi_uhdm.h', 'uhdm_vpi_user.h', 'RTTI.h',
    'containers.h', 'SymbolFactory.h', 'NumUtils.h', 'ExprEval.h',
    'ElaboratorListener.h', 'clone_tree.h', 'VpiListener.h', 'UhdmListener.h',
    'SynthSubset.h', 'DriversLoads.h', 'UhdmLint.h', 'UhdmAdjuster.h',
]


def _generate():
    subprocess.check_call([sys.executable, os.path.join(ROOT, 'scripts', 'generate.py'),
                           '-output-dirpath', BUILD, '--source-dirpath', ROOT],
                          stdout=subprocess.DEVNULL)
    env = dict(os.environ)
    env['UHDM_DOXYGEN_INPUT'] = ' '.join(os.path.join(BUILD, 'uhdm', h) for h in API_HEADERS)
    env['UHDM_DOXYGEN_OUTPUT'] = os.path.join(BUILD, 'doxygen')
    subprocess.check_call([os.environ.get('DOXYGEN', 'doxygen'), os.path.join(DOCS, 'Doxyfile')],
                          cwd=DOCS, env=env)


_generate()

GITHUB = 'https://github.com/chipsalliance/UHDM'


# The Markdown files of the repository that are pages of the site, by their
# path in the repository: docs/_generated/<page>.md.
PAGES = {'README.md': 'readme', 'examples/README.md': 'examples'}


def _page(source):
    """docs/_generated/<page>.md: a Markdown file of the repository, with its
    links to the docs and to the other pages kept, and its links to the rest
    of the repository (sources, tests, images) made links to GitHub, which a
    docs site has no copy of."""
    with open(os.path.join(ROOT, source), encoding='utf-8') as f:
        text = f.read()

    def link(m):
        target = m.group(2)
        if re.match(r'[a-z]+:|#', target):
            return m.group(0)
        # The path in the repository, from the directory of `source`.
        path = posixpath.normpath(posixpath.join(posixpath.dirname(source), target.lstrip('/')))
        if path in PAGES:
            return f'{m.group(1)}({PAGES[path]}.md)'
        if path.startswith('docs/') and path.endswith('.md'):
            return f'{m.group(1)}(../{path[len("docs/"):]})'
        kind = 'raw/master' if m.group(1).startswith('!') else 'blob/master'
        if os.path.isdir(os.path.join(ROOT, path)):
            kind = 'tree/master'
        return f'{m.group(1)}({GITHUB}/{kind}/{path})'

    text = re.sub(r'(!?\[[^\]]*\])\(([^)\s]+)\)', link, text)
    os.makedirs(os.path.join(DOCS, '_generated'), exist_ok=True)
    with open(os.path.join(DOCS, '_generated', PAGES[source] + '.md'), 'w', encoding='utf-8') as f:
        f.write(text)


for _source in PAGES:
    _page(_source)

project = 'UHDM'
copyright = 'the UHDM authors'
extensions = ['breathe', 'myst_parser']
source_suffix = {'.rst': 'restructuredtext', '.md': 'markdown'}
root_doc = 'index'
exclude_patterns = ['class_hierarchy.json', 'class_hierarchy.puml', 'class_hierarchy.dot']
breathe_projects = {'uhdm': os.path.join(BUILD, 'doxygen', 'xml')}
breathe_default_project = 'uhdm'
breathe_default_members = ('members',)
myst_heading_anchors = 3
html_theme = 'sphinx_rtd_theme'
suppress_warnings = ['duplicate_declaration.cpp']
