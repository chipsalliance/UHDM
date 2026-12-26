import concurrent.futures
import os
import shutil
import subprocess
import tempfile
import threading

# clang-format run on every generated C++ file before it is compared with the
# file already there (#77): the comparison then stays exact, and a regeneration
# that changes nothing rewrites nothing.  Set by generate.py --clang-format.
# One clang-format per file would cost ~20 ms each on ~600 files, so the C++
# files are queued and flush_formatted() formats them in a few batches run in
# parallel, then writes the ones whose content changed.
_clang_format = None
_style_filepath = None
_pending = {}
_pending_lock = threading.Lock()


def set_clang_format(executable, style_filepath):
    global _clang_format
    global _style_filepath
    _clang_format = executable
    _style_filepath = style_filepath


def _is_cpp(filename):
    return os.path.splitext(filename)[1] in ('.h', '.cpp')


def _write_if_changed(filename, content):
    if os.path.exists(filename):
        with open(filename, 'rt') as strm:
            if strm.read() == content:
                return False

    with open(filename, 'w+t') as strm:
        strm.write(content)

    return True


def _format_batch(batch, tmpdir):
    """batch: [(index, filename, content)], formatted in one clang-format."""
    paths = []
    for index, filename, content in batch:
        # The extension tells clang-format the language.
        path = os.path.join(tmpdir, f'{index}{os.path.splitext(filename)[1]}')
        with open(path, 'wt') as strm:
            strm.write(content)
        paths.append(path)
    subprocess.run([_clang_format, f'--style=file:{_style_filepath}', '-i'] + paths,
                   check=True)
    result = []
    for (index, filename, _), path in zip(batch, paths):
        with open(path, 'rt') as strm:
            result.append((filename, strm.read()))
    return result


def flush_formatted(jobs=8):
    """Formats the queued C++ files and writes the ones that changed."""
    with _pending_lock:
        items = [(i, f, c) for i, (f, c) in enumerate(sorted(_pending.items()))]
        _pending.clear()
    if not items:
        return
    with tempfile.TemporaryDirectory() as tmpdir:
        batches = [items[i::jobs] for i in range(jobs)]
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as executor:
            for result in executor.map(lambda b: _format_batch(b, tmpdir), batches):
                for filename, content in result:
                    _write_if_changed(filename, content)


def set_content_if_changed(filename, content):
    if _clang_format and _is_cpp(filename):
        with _pending_lock:
            _pending[filename] = content
        return True
    return _write_if_changed(filename, content)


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
