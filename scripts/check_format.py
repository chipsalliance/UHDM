"""clang-format checks of UHDM (#77).

  python3 scripts/check_format.py --clang-format CF [--fix]

1. The templates generate.py copies as they are (plain C++, no
   placeholders) must be formatted with .clang-format.  --fix formats them.
2. The generation with --clang-format must be idempotent: a second run into
   the same directory rewrites nothing, and every generated file is
   formatted.

CF must be the clang-format version CMakeLists.txt pins
(UHDM_CLANG_FORMAT_VERSION): versions format differently.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def plain_templates():
    """The templates the generator's Copier copies, from generate.py."""
    with open(os.path.join(ROOT, 'scripts', 'generate.py'), encoding='utf-8') as f:
        text = f.read()
    names = re.findall(r"config\.get_template_filepath\('([^']+)'\)\s*:", text)
    return sorted(set(os.path.join(ROOT, 'templates', n) for n in names))


def unformatted(cf, files):
    """The files clang-format would change, from one --dry-run on all."""
    r = subprocess.run([cf, '--style=file:' + os.path.join(ROOT, '.clang-format'),
                        '--dry-run', '-Werror'] + files,
                       capture_output=True, text=True, cwd=ROOT)
    if r.returncode == 0:
        return []
    bad = set()
    for line in r.stderr.splitlines():
        m = re.match(r'(.+?):\d+:\d+: (error|warning):', line)
        if m:
            bad.add(os.path.abspath(os.path.join(ROOT, m.group(1))))
    return sorted(bad) or ['(clang-format failed: ' + r.stderr.strip() + ')']


def generate(cf, out):
    subprocess.check_call([sys.executable, os.path.join(ROOT, 'scripts', 'generate.py'),
                           '-output-dirpath', out, '--source-dirpath', ROOT,
                           '--clang-format', cf], stdout=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--clang-format', dest='cf', default='clang-format')
    parser.add_argument('--fix', action='store_true')
    args = parser.parse_args()

    version = subprocess.run([args.cf, '--version'], capture_output=True, text=True).stdout
    with open(os.path.join(ROOT, 'CMakeLists.txt'), encoding='utf-8') as f:
        pinned = re.search(r'set\(UHDM_CLANG_FORMAT_VERSION (\d+)\)', f.read()).group(1)
    found = re.search(r'clang-format version (\d+)', version)
    if not found or found.group(1) != pinned:
        print(f'needs clang-format {pinned}, {args.cf} is: {version.strip()}')
        return 1

    status = 0
    templates = plain_templates()
    if args.fix:
        subprocess.check_call([args.cf, '--style=file:' + os.path.join(ROOT, '.clang-format'), '-i'] + templates, cwd=ROOT)
    bad = unformatted(args.cf, templates)
    for f in bad:
        print(f'not formatted: {os.path.relpath(f, ROOT)}')
    status |= bool(bad)

    with tempfile.TemporaryDirectory() as out:
        start = time.time()
        generate(args.cf, out)
        print(f'generation with clang-format: {time.time() - start:.1f}s')
        mark = time.time()
        time.sleep(1)
        generate(args.cf, out)
        rewritten = []
        generated = []
        for dirpath, _, filenames in os.walk(out):
            for name in filenames:
                path = os.path.join(dirpath, name)
                if name.endswith(('.h', '.cpp')):
                    generated.append(path)
                if os.path.getmtime(path) > mark:
                    rewritten.append(path)
        for f in rewritten:
            print(f'rewritten by a second generation: {os.path.relpath(f, out)}')
        status |= bool(rewritten)
        # The IEEE headers of include/ are copied as they are.
        ieee = {'sv_vpi_user.h', 'vhpi_user.h', 'vpi_user.h'}
        bad = unformatted(args.cf, [g for g in generated if os.path.basename(g) not in ieee])
        for f in bad:
            print(f'generated file not formatted: {os.path.relpath(f, out)}')
        status |= bool(bad)
        print(f'{len(templates)} plain templates, {len(generated)} generated files checked')
    return status


if __name__ == '__main__':
    sys.exit(main())
