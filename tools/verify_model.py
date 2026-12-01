#!/usr/bin/env python3
"""Independent reference computations for VacuumSeed (requires numpy, scipy).

1. Conditional min-entropy of a homodyne QRNG digitised by an ADC, by brute
   force over the classical offset e in [-e_max, e_max] and all ADC bins
   (no closed-form shortcut), to check the C implementation.
2. NIST SP 800-90B health test cutoffs with scipy's binomial quantile.
"""
import math

import numpy as np
from scipy.stats import binom, norm


def hmin_bruteforce(sigma_q, sigma_c, e_max_sigmas=5.0, R=1.0, bits=12, n_e=4001):
    levels = 2 ** bits
    delta = 2 * R / levels
    edges = -R + delta * np.arange(levels + 1)
    edges[0], edges[-1] = -np.inf, np.inf          # saturating edge bins
    e_max = e_max_sigmas * sigma_c
    # offsets on a fine grid plus the bin-centre offsets that maximise central bins
    es = np.linspace(-e_max, e_max, n_e)
    centres = -R + delta * (np.arange(levels) + 0.5)
    es = np.concatenate([es, centres[np.abs(centres) <= e_max]])
    best = 0.0
    for chunk in np.array_split(es, max(1, len(es) // 256)):
        cdf = norm.cdf((edges[None, :] - chunk[:, None]) / sigma_q)
        p = np.diff(cdf, axis=1)
        best = max(best, float(p.max()))
    return -math.log2(best)


def rct_cutoff(h, alpha_log2):
    return 1 + math.ceil(alpha_log2 / h)


def apt_cutoff(w, h, alpha_log2):
    return 1 + int(binom.ppf(1 - 2.0 ** -alpha_log2, w, 2.0 ** -h))


if __name__ == "__main__":
    s_q, s_c = 0.19, 0.06
    cases = {
        "nominal": s_q,
        "laser 10%": s_q * math.sqrt(0.1),
        "laser 0.1%": s_q * math.sqrt(0.001),
    }
    for name, sq in cases.items():
        print(f"H_model {name:12s} sigma_q={sq:.4f}: {hmin_bruteforce(sq, s_c):.4f} bits/sample")
    sat = math.sqrt((3 * 0.1992) ** 2 - s_c ** 2)
    print(f"H_model saturated x3 sigma_q_est={sat:.4f}: {hmin_bruteforce(sat, s_c):.4f}")
    for h, a in [(9.9, 20), (9.9, 40), (1.0, 20)]:
        print(f"RCT cutoff H={h} alpha=2^-{a}: {rct_cutoff(h, a)}")
    for w, h, a in [(1024, 1.0, 20), (512, 9.9, 20), (512, 9.9, 40)]:
        print(f"APT cutoff W={w} H={h} alpha=2^-{a}: {apt_cutoff(w, h, a)}")
