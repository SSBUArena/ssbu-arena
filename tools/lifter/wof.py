"""(os-light-fast) Windows' file compression (WOF, XPRESS4K: what `compact /c /exe:xpress4k` does) of files the build keeps
for a while but reads little: the lifted C (about 3.5x smaller) and the objects (about 2.7x). Measured 2026-12-03: NTFS's
older compression (a compressed folder, LZNT1) keeps the full size reserved on the drive while the files are in the
cache, so the free space went down as much as without it during the build; WOF does not (the data is stored compressed
at once). Reading a WOF file is transparent (a compiler, the linker); writing it again makes a plain file. Nothing the game
reads is compressed. Windows 10 and later, NTFS only: elsewhere compress() does nothing and says so.

    RECOMP_WOF=1 (scripts/setup.py with cleanup level A, the light install): setup.py compresses the game's lifted C after
    the lift and the objects after the build, build_nro.py each module's lifted C after its lift."""
import concurrent.futures
import os

ON = os.environ.get('RECOMP_WOF', '') not in ('', '0')
_api = []


def _k32():
    if not _api:
        import ctypes
        from ctypes import wintypes
        k = ctypes.WinDLL('kernel32', use_last_error=True)
        k.CreateFileW.restype = wintypes.HANDLE
        k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        k.DeviceIoControl.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD,
                                      ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
        k.CloseHandle.argtypes = [wintypes.HANDLE]
        k.GetCompressedFileSizeW.restype = wintypes.DWORD
        k.GetCompressedFileSizeW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD)]
        _api.append((ctypes, wintypes, k))
    return _api[0]


def stored(path):
    """bytes the file takes on the drive (compression counted), or None"""
    ctypes, wintypes, k = _k32()
    hi = wintypes.DWORD(0)
    lo = k.GetCompressedFileSizeW(path, ctypes.byref(hi))
    if lo == 0xFFFFFFFF and ctypes.get_last_error():
        return None
    return (hi.value << 32) + lo


def one(path):
    """True when path is now WOF-compressed (or was already), False when it cannot be"""
    ctypes, wintypes, k = _k32()
    try:
        size = os.path.getsize(path)
    except OSError:
        return False
    if size < 8192:
        return True                                     # (nothing to gain)
    s = stored(path)
    if s is not None and s < size:
        return True                                     # compressed already
    # GENERIC_READ | GENERIC_WRITE, shared read, OPEN_EXISTING
    h = k.CreateFileW(path, 0x80000000 | 0x40000000, 1, None, 3, 0, None)
    if h is None or h in (-1, 0xFFFFFFFFFFFFFFFF):
        return False
    try:
        # WOF_EXTERNAL_INFO {version 1, WOF_PROVIDER_FILE} + FILE_PROVIDER_EXTERNAL_INFO_V1 {version 1, XPRESS4K, flags 0}
        buf = (ctypes.c_uint32 * 4)(1, 2, 1, 0)
        n = wintypes.DWORD(0)
        return bool(k.DeviceIoControl(h, 0x9030C, buf, 16, None, 0, ctypes.byref(n), None))     # FSCTL_SET_EXTERNAL_BACKING
    finally:
        k.CloseHandle(h)


def compress(paths, jobs=None):
    """WOF-compresses the files (threads: the kernel compresses in the calling thread). -> (files compressed or already,
    files that could not be, MB before, MB after)"""
    if os.name != 'nt':
        return 0, len(paths), 0.0, 0.0
    paths = list(paths)
    before = sum(os.path.getsize(p) for p in paths if os.path.isfile(p)) / 1048576.0
    with concurrent.futures.ThreadPoolExecutor(max(1, jobs or min(8, os.cpu_count() or 4))) as pool:
        res = list(pool.map(one, paths))
    after = sum((stored(p) or 0) for p in paths if os.path.isfile(p)) / 1048576.0
    return sum(res), len(res) - sum(res), before, after


def tree(root, exts):
    """the files under root ending with one of exts"""
    out = []
    for d, _, files in os.walk(root):
        out += [os.path.join(d, f) for f in files if f.endswith(exts)]
    return out
