"""ctypes bridge to build/libclearly_dsp.dylib, so training sees the runtime's exact spectra."""

import ctypes
from pathlib import Path

import numpy as np

RATE = 48000
N = 1024
HOP = 512
BINS = N // 2 + 1

_LIB_PATH = Path(__file__).resolve().parent.parent / "build" / "libclearly_dsp.dylib"


class _Frame(ctypes.Structure):
    _fields_ = [
        ("power", ctypes.POINTER(ctypes.c_float)),
        ("bins", ctypes.c_int),
        ("voiced", ctypes.c_int),
        ("snr_db", ctypes.c_float),
        ("voicing", ctypes.c_float),
        ("level_db", ctypes.c_float),
        ("f0", ctypes.c_float),
        ("noisy", ctypes.POINTER(ctypes.c_float)),
    ]


_CB = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.POINTER(_Frame))
_lib = None


def lib():
    global _lib
    if _lib is None:
        _lib = ctypes.CDLL(str(_LIB_PATH))
        _lib.processor_create.restype = ctypes.c_void_p
        _lib.processor_create.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        _lib.processor_destroy.argtypes = [ctypes.c_void_p]
        _lib.processor_set_frame_cb.argtypes = [ctypes.c_void_p, _CB, ctypes.c_void_p]
        _lib.processor_process.restype = ctypes.c_int
        _lib.processor_process.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_float),
            ctypes.c_int,
        ]
        _lib.proc_params_default.argtypes = [ctypes.c_void_p]
    return _lib


def analyze(x):
    """Runs the C processor (no speakers) over 48 kHz mono float32 audio.

    Returns per-hop arrays: noisy power, denoised power (both [T, BINS]), voiced [T], level_db [T].
    """
    L = lib()
    params = ctypes.create_string_buffer(256)
    L.proc_params_default(params)
    p = L.processor_create(params, None)
    noisy, clean, voiced, level = [], [], [], []

    def on_frame(_ctx, fp):
        f = fp.contents
        noisy.append(np.ctypeslib.as_array(f.noisy, (BINS,)).copy())
        clean.append(np.ctypeslib.as_array(f.power, (BINS,)).copy())
        voiced.append(f.voiced)
        level.append(f.level_db)

    cb = _CB(on_frame)
    L.processor_set_frame_cb(p, cb, None)
    x = np.ascontiguousarray(x, dtype=np.float32)
    out = np.zeros(len(x) + HOP, dtype=np.float32)
    L.processor_process(
        p,
        x.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
        len(x),
        out.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
        len(out),
    )
    L.processor_destroy(p)
    if not noisy:
        z = np.zeros((0, BINS), np.float32)
        return z, z, np.zeros(0, np.int32), np.zeros(0, np.float32)
    return np.stack(noisy), np.stack(clean), np.array(voiced, np.int32), np.array(level, np.float32)
