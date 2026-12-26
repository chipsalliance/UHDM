import shutil
import os
import subprocess

# clang-format run on every generated C++ file before it is compared with the
# file already there (#77): the comparison then stays exact, and a regeneration
# that changes nothing rewrites nothing.  Set by generate.py --clang-format.
_clang_format = None
_style_filepath = None


def set_clang_format(executable, style_filepath):
    global _clang_format
    global _style_filepath
    _clang_format = executable
    _style_filepath = style_filepath


def format_cpp(filename, content):
    """content formatted as the C++ file filename, when a clang-format is set."""
    if not _clang_format or os.path.splitext(filename)[1] not in ('.h', '.cpp'):
        return content
    result = subprocess.run(
        [_clang_format, f'--style=file:{_style_filepath}', f'--assume-filename={filename}'],
        input=content, capture_output=True, text=True, check=True)
    return result.stdout


def set_content_if_changed(filename, content):
    content = format_cpp(filename, content)
    if os.path.exists(filename):
        with open(filename, 'rt') as strm:
            orig_content = strm.read()

        if orig_content == content:
            return False

    with open(filename, 'w+t') as strm:
        strm.write(content)

    return True


def copy_file_if_changed(src, dst, format=False):
    '''
    Copy file from source to destination if destination does not exist or
    its content is different.  With format, the copy is the source formatted
    by the clang-format set (set_clang_format).
    '''
    if format and _clang_format:
        with open(src, 'rt') as strm:
            return set_content_if_changed(dst, strm.read())

    src_content = None
    if os.path.exists(src):
        with open(src, 'rb') as strm:
            src_content = strm.read()

    dst_content = None
    if os.path.exists(dst):
        with open(dst, 'rb') as strm:
            dst_content = strm.read()

    if src_content and (src_content == dst_content):
        return False

    shutil.copyfile(src, dst)
    return True


def find_file(basedir, filename):
    for subdir, dirs, filenames in os.walk(basedir):
        if filename in filenames:
            return os.path.join(subdir, filename)

    return None

def remove_file_safely(filepath):
    if os.path.isfile(filepath):
        os.remove(filepath)
        return True

    return False
