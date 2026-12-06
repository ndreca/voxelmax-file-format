"""Full object/history codec using the optional VXSceneBridge SwiftPM product."""
import ctypes as c
import plistlib
from pathlib import Path


class ObjectCodec:
    def __init__(self, library):
        self._lib = c.CDLL(str(Path(library).resolve(strict=True)))
        self._lib.vmax_convert.argtypes = [c.c_uint32, c.c_uint32, c.c_void_p,
                                          c.c_size_t, c.POINTER(c.c_void_p), c.POINTER(c.c_size_t)]
        self._lib.vmax_convert.restype = c.c_int32
        self._lib.vmax_release.argtypes = [c.c_void_p]
        self._lib.vmax_release.restype = None

    def convert(self, data, kind, output):
        """kind: contents/history. output: original/compact/plist."""
        kinds = {"contents": 2, "history": 3}
        outputs = {"original": 1, "compact": 2, "plist": 3}
        pointer, size = c.c_void_p(), c.c_size_t()
        result = self._lib.vmax_convert(kinds[kind], outputs[output], bytes(data), len(data),
                                        c.byref(pointer), c.byref(size))
        if result:
            raise ValueError("invalid arguments" if result == 1 else "invalid or unsupported object file")
        try:
            return c.string_at(pointer, size.value)
        finally:
            self._lib.vmax_release(pointer)

    def load(self, data, kind="contents"):
        return plistlib.loads(self.convert(data, kind, "plist"))

    def dump(self, value, kind="contents", output="compact"):
        return self.convert(plistlib.dumps(value, fmt=plistlib.FMT_BINARY), kind, output)
