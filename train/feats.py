"""Torch versions of the runtime STFT and the model input features. Must match dsp/processor.c."""

import math

import torch

RATE = 48000
N = 1024
HOP = 512
BINS = N // 2 + 1
FEAT_BINS = 171  # 0 to 8 kHz at 46.875 Hz per bin
LOG_EPS = 1e-6
LOG_SHIFT = 5.0
LOG_SCALE = 0.2


def hpf_coeffs(rate=RATE, hz=80.0):
    w = 2.0 * math.pi * hz / rate
    c, alpha = math.cos(w), math.sin(w) / (2.0 * math.sqrt(0.5))
    a0 = 1.0 + alpha
    b = [(1.0 + c) / 2.0 / a0, -(1.0 + c) / a0, (1.0 + c) / 2.0 / a0]
    a = [1.0, -2.0 * c / a0, (1.0 - alpha) / a0]
    return b, a


def hpf(x):
    """80 Hz Butterworth high-pass, the same biquad as dsp/biquad.h. x: [B, S] float64-safe on CPU."""
    import numpy as np
    from scipy.signal import lfilter

    b, a = hpf_coeffs()
    return torch.from_numpy(lfilter(b, a, x.cpu().numpy().astype(np.float64)).astype(np.float32)).to(x.device)


def window(device=None):
    i = torch.arange(N, dtype=torch.float32, device=device)
    return torch.sin(math.pi * i / N)


def stft(x):
    """x: [B, S] (already high-passed). Returns complex [B, T, BINS]; frame t covers x[t*HOP : t*HOP+N]."""
    spec = torch.stft(x, N, HOP, N, window(x.device), center=False, return_complex=True)
    return spec.transpose(1, 2)


def log_feat(power):
    """power: [..., >=FEAT_BINS]. The model input, same formula as dsp/extract.c."""
    return (torch.log(power[..., :FEAT_BINS] + LOG_EPS) + LOG_SHIFT) * LOG_SCALE
