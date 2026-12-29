"""lz4.block.decompress(data, uncompressed_size=n) as the build uses it (tools/extract/nso2elf.py): one raw block of a known size."""
import ctypes
import os
import sys

try:
    _safe = ctypes.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'liblz4.dylib' if sys.platform == 'darwin' else 'liblz4.so')).LZ4_decompress_safe
except (OSError, AttributeError) as e:
    raise ImportError("SSBU Arena's lz4 library: %s" % e) from e
_safe.argtypes, _safe.restype = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int], ctypes.c_int


class LZ4BlockError(Exception):
    pass


def decompress(source, uncompressed_size):
    source, out = bytes(source), ctypes.create_string_buffer(max(uncompressed_size, 1))
    n = _safe(source, out, len(source), uncompressed_size)
    if n < 0:
        raise LZ4BlockError('the data is damaged, or larger than %d bytes (lz4 error %d)' % (uncompressed_size, n))
    return ctypes.string_at(out, n)
