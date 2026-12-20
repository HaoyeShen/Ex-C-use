"""Thin ctypes binding to the C++20 native acceleration library (`libecu_fast.dylib`)."""

from __future__ import annotations

import ctypes
from pathlib import Path

_LIB = None


def _load():
    global _LIB
    if _LIB is not None:
        return _LIB
    path = Path(__file__).resolve().parent / "libecu_fast.dylib"
    if not path.exists():
        _LIB = False
        return False
    try:
        lib = ctypes.CDLL(str(path))
        lib.cua_crop_png_b64.argtypes = [
            ctypes.POINTER(ctypes.c_uint8),
            ctypes.c_size_t,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
        ]
        lib.cua_crop_png_b64.restype = ctypes.c_bool
        lib.cua_free_str.argtypes = [ctypes.c_void_p]
        lib.cua_free_str.restype = None
        lib.cua_region_changed.argtypes = [
            ctypes.POINTER(ctypes.c_uint8),
            ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_uint8),
            ctypes.c_size_t,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
        ]
        lib.cua_region_changed.restype = ctypes.c_bool
        _LIB = lib
    except OSError:
        _LIB = False
    return _LIB


def available() -> bool:
    return bool(_load())


def crop_png_b64(jpeg_bytes: bytes, x: int, y: int, w: int, h: int) -> dict | None:
    lib = _load()
    if not lib or not jpeg_bytes:
        return None
    buf = (ctypes.c_uint8 * len(jpeg_bytes)).from_buffer_copy(jpeg_bytes)
    out_ptr = ctypes.c_void_p()
    out_w = ctypes.c_int(0)
    out_h = ctypes.c_int(0)
    ok = lib.cua_crop_png_b64(
        buf,
        len(jpeg_bytes),
        int(x),
        int(y),
        int(w),
        int(h),
        ctypes.byref(out_ptr),
        ctypes.byref(out_w),
        ctypes.byref(out_h),
    )
    if not ok or not out_ptr.value:
        return None
    try:
        b64 = ctypes.cast(out_ptr, ctypes.c_char_p).value.decode("ascii")
        return {"png": b64, "width": int(out_w.value), "height": int(out_h.value)}
    finally:
        lib.cua_free_str(out_ptr)


def region_changed(jpeg_a: bytes, jpeg_b: bytes, box: tuple[int, int, int, int]) -> bool | None:
    lib = _load()
    if not lib or not jpeg_a or not jpeg_b:
        return None
    buf_a = (ctypes.c_uint8 * len(jpeg_a)).from_buffer_copy(jpeg_a)
    buf_b = (ctypes.c_uint8 * len(jpeg_b)).from_buffer_copy(jpeg_b)
    return bool(
        lib.cua_region_changed(
            buf_a,
            len(jpeg_a),
            buf_b,
            len(jpeg_b),
            int(box[0]),
            int(box[1]),
            int(box[2]),
            int(box[3]),
        )
    )
