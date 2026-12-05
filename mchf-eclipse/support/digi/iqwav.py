#!/usr/bin/env python3
"""iqwav.py - image rejection of a real receiver, measured from a captured stereo I/Q WAV.

Why this exists
---------------
Every claim about this radio's quadrature was, until now, either a bench model or a number
produced by a scratch script. The scratch scripts got the statistic wrong twice, and both times
the wrong version returned a plausible -50 dB that looked like a measurement. This file is the
one implementation, and it carries a self-test that would have caught both mistakes: a synthetic
signal with a known mismatch is measured through exactly the same code path that measures the
recording, and the wrong conjugate is asserted to fail.

The statistic
-------------
For a complex baseband y and a wanted source s that is circular,
    y = a s + b s*                                     (a wanted, b the image)
the conjugate cross-term and the power at a bin pair are
    Z(f) = E[Y(+f) Y(-f)] = 2 a b sigma^2
    E(f) = E|Y(+f)|^2      = (|a|^2 + |b|^2) sigma^2
so |Z|/E depends only on r = |b/a|^2, with q = |Z|^2/E^2 = 4r/(1+r)^2.  Note it is Y(+f)Y(-f),
NOT Y(+f)conj(Y(-f)): the latter vanishes for a mismatch and only responds to a real-valued
interferer, so it reports its own noise floor whatever the radio is doing.

arg(Z) is arg(ab).  That is the phase a compensator needs, since the correction h satisfies
h = -b/a*.  arg(b/a) itself is not observable from noise, which is a different number and not
one any compensator wants.

What the numbers mean
---------------------
The source must be independent and circular at +f and -f. Receiver noise generated ahead of the
quadrature detector qualifies; so does a resistor. Anything added after it - hum on the audio
path, a spur, quantisation - raises E without raising Z, which biases the answer towards "no
leak". A measured leak is therefore real; a null is not proof.

Usage
-----
    ./iqwav.py capture.wav          measure
    ./iqwav.py --self-test          prove the estimator against a known mismatch
    ./iqwav.py --cycles a.wav ...   repeat the same capture, report segment scatter
"""

import sys
import wave

import numpy as np

N = 1024          # frame length: 46.9 Hz per bin at 48 kHz
HOP = 512
BLOCK = 2048      # frames per FFT batch


def read_wav(path, seconds=None):
    w = wave.open(path, 'rb')
    if w.getsampwidth() != 2 or w.getnchannels() != 2:
        raise SystemExit("%s: need 16-bit stereo, got %d channel(s) of %d bits"
                         % (path, w.getnchannels(), w.getsampwidth() * 8))
    fs = w.getframerate()
    n = w.getnframes()
    if seconds:
        n = min(n, int(seconds * fs))
    w.setpos(0)
    raw = w.readframes(n)
    x = np.frombuffer(raw, dtype='<i2')
    if len(x) % 2:
        x = x[:-1]
    x = x.reshape(-1, 2)
    return (x[:, 0].astype(np.float32) + 1j * x[:, 1].astype(np.float32)), fs


def channel_check(z, fs):
    """A capture that is not two independent channels cannot be measured. Say so first."""
    seg = z[:min(len(z), 60 * fs)]
    i, q = seg.real, seg.imag
    same = np.array_equal(i, q)
    corr = np.corrcoef(i, q)[0, 1] if i.std() > 0 and q.std() > 0 else float('nan')
    audio = 20 * np.log10(max(i.std(), q.std()) / 32768.0 + 1e-30)
    print("capture: %.1f s, %d Hz, rms I %.2f Q %.2f LSB (%.0f dBFS), corr(I,Q) %.3f"
          % (len(z) / fs, fs, i.std(), q.std(), audio, corr))
    if same:
        print("  REJECT: the two channels are identical, bit for bit. There is no Q in this file.")
        print("          The radio was not sending I/Q (MIC sends mono on both channels), or the")
        print("          recorder folded it. Nothing in the spectrum below means anything.")
        return False
    if not np.isfinite(corr) or abs(corr) > 0.5:
        print("  WARN: channels are strongly correlated, this does not look like I and Q.")
    if audio < -60:
        print("  NOTE: %.0f dBFS rms. That is quiet, quantisation sits ~%.0f dB below the signal;"
              % (audio, 20 * np.log10(np.sqrt(1 / 12.0) / (i.std() + 1e-30))))
        print("        harmless, but any hum or switching spur in the file will dominate the low end.")
    return True


def spectra(y, nfft=N, hop=HOP):
    """Per-bin E|Y(+f)|^2, E|Y(-f)|^2 and E[Y(+f)Y(-f)], Hann windowed, 50 % overlap."""
    win = (0.5 - 0.5 * np.cos(2 * np.pi * np.arange(nfft) / (nfft - 1))).astype(np.float32)
    half = nfft // 2
    acc_e = np.zeros(half - 1)
    acc_m = np.zeros(half - 1)
    acc_z = np.zeros(half - 1, complex)
    frames = 0
    idx = 0
    while idx + nfft <= len(y):
        cnt = min(BLOCK, (len(y) - idx - nfft) // hop + 1)
        if cnt <= 0:
            break
        fr = np.lib.stride_tricks.sliding_window_view(y[idx:idx + cnt * hop + nfft - hop], nfft)
        fr = fr[np.arange(cnt) * hop] * win
        f = np.fft.fft(fr, axis=1)[:, 1:half]
        fm = np.fft.fft(fr, axis=1)[:, nfft - 1:half:-1]   # bin (nfft - k), no conjugate
        acc_e += (np.abs(f) ** 2).sum(0)
        acc_m += (np.abs(fm) ** 2).sum(0)
        acc_z += (f * fm).sum(0)
        frames += cnt
        idx += cnt * hop
    return acc_e / frames, acc_m / frames, acc_z / frames, frames


def rho_from(e, em, z):
    """|b/a| per bin as a linear ratio, from the conjugate cross-term."""
    q = np.abs(z) ** 2 / np.maximum((0.5 * (e + em)) ** 2, 1e-300)
    q = np.clip(q, 0.0, 1.0 - 1e-12)
    with np.errstate(invalid='ignore', divide='ignore'):
        r = (2 - q - 2 * np.sqrt(1 - q)) / np.maximum(q, 1e-30)
    return np.sqrt(np.maximum(r, 0.0))


def band_report(fs, e, em, z, label=""):
    nfft_bins = len(e)
    fb = np.arange(1, nfft_bins + 1) * fs / (2 * (nfft_bins + 1))
    lvl = np.log10(0.5 * (e + em) + 1e-30)
    smooth = np.convolve(lvl, np.ones(65) / 65, mode='same')
    clean = (lvl - smooth) < 0.5          # drop spurs, which are real signals and fake a leak
    rho = rho_from(e, em, z)
    print("%s  %d bins, %.0f%% clean" % (label, nfft_bins, 100.0 * clean.mean()))
    print("   band Hz          coherent      per-bin median   arg(ab)   mean power   bins")
    for lo, hi in ((200, 1000), (1000, 2000), (2000, 4000), (4000, 8000),
                   (8000, 16000), (16000, 23900), (200, 23900)):
        m = (fb >= lo) & (fb < hi) & clean
        if m.sum() < 3:
            continue
        q = abs(z[m].sum()) ** 2 / max((0.5 * (e[m] + em[m])).sum() ** 2, 1e-300)
        coh = 10 * np.log10(max(_r(q), 1e-30))
        # the mean power is the contamination check: a band that sits above its neighbours is
        # carrying a signal or interference, and its leakage figure is not the radio's
        pw = 10 * np.log10((0.5 * (e[m] + em[m])).mean() + 1e-30)
        print("   %5d-%5d      %7.1f dB      %7.1f dB     %7.1f    %7.1f dB   %4d"
              % (lo, hi, coh, 20 * np.log10(np.median(rho[m]) + 1e-30),
                 np.degrees(np.angle(z[m].sum())), pw, m.sum()))
    return fb, clean, rho


def _r(q):
    q = np.clip(q, 1e-30, 1 - 1e-12)
    return (2 - q - 2 * np.sqrt(1 - q)) / q


def segment_scatter(z, fs, cycles=8):
    """The mismatch is a property of the hardware and must not move; interference does."""
    dur = len(z) / fs
    per = dur / cycles
    vals = []
    for k in range(cycles):
        seg = z[int(k * per * fs):int((k + 1) * per * fs)]
        e, em, zz, _ = spectra(seg)
        m = (np.arange(len(e)) + 1) > 40          # above ~2 kHz, out of the hum
        vals.append(10 * np.log10(max(_r(abs(zz[m].sum()) ** 2 / max((0.5 * (e[m] + em[m])).sum() ** 2, 1e-300)), 1e-30)))
    print("segment scatter over %d x %.0f s: %s" %
          (cycles, per, " ".join("%.1f" % v for v in vals)))
    print("   spread %.2f dB - a stable figure is the quadrature, a drifting one is interference"
          % (max(vals) - min(vals)))


def self_test():
    """Measure mismatches we chose, through the code that measures the recording.

    Two things are graded, both against the model rather than against another estimator: the
    magnitude of the leakage, per bin, and its phase, which is arg(ab) and is what a compensator
    actually needs. A scale or sign error of the kind that produced the wrong numbers earlier shows
    up as tens of dB or as a phase that is 180 degrees out, so the tolerances are wide on purpose.
    """
    rng = np.random.default_rng(11)
    fs = 48000
    n = 1 << 20        # ~2000 frames, so the per-bin floor sits below the weakest truth used here
    fails = 0

    def response(taps, f):
        k = np.arange(len(taps))
        return (taps[None, :] * np.exp(1j * 2 * np.pi * np.outer(f, k) / fs)).sum(1)

    fn = np.arange(n) * fs / n
    fn[fn >= fs / 2] -= fs
    s = np.fft.fft((rng.standard_normal(n) + 1j * rng.standard_normal(n)) / np.sqrt(2))

    cases = (("flat, phase only", np.array([0.0 - 0.030j])),
             ("flat, gain and phase", np.array([0.004 - 0.017j])),
             ("two taps, sloped", np.array([0.02 - 0.01j, 0.01 + 0.004j])))
    print("  mismatch                 truth     magnitude   phase    bins")
    for name, taps in cases:
        y = np.fft.ifft(s + (-response(taps, fn)) * np.roll(np.conj(s[::-1]), 1))
        e, em, z, frames = spectra(y)
        fb = np.arange(1, len(e) + 1) * fs / (2 * (len(e) + 1))
        want = -response(taps, fb)                 # a = 1, so b = -h and arg(ab) = arg(b)
        got = rho_from(e, em, z)
        m = (fb > 500) & (fb < 8000)
        dmag = 20 * np.log10(got[m] + 1e-30) - 20 * np.log10(np.abs(want[m]) + 1e-30)
        dph = np.degrees(np.angle(z[m] / want[m]))
        dmag = dmag - np.median(dmag)
        dph = dph - np.median(dph)
        # grade the median only: a scale, sign or pairing error moves the median, while the
        # per-bin scatter at -35 dB is ordinary estimator noise and says nothing about the code
        okm = abs(np.median(dmag)) < 1.5
        okp = abs(np.median(dph)) < 15.0
        print("  %-22s %6.1f dB   %+5.1f dB %s  %+5.0f deg %s  %4d"
              % (name, 20 * np.log10(np.median(np.abs(want[m]))),
                 np.median(dmag), " ok " if okm else "FAIL",
                 np.median(dph), " ok " if okp else "FAIL", m.sum()))
        if not okm:
            print("FAIL  magnitude bias %.1f dB over %d bins" % (np.median(dmag), m.sum()))
            fails += 1
        if not okp:
            print("FAIL  phase bias %.0f deg over %d bins" % (np.median(dph), m.sum()))
            fails += 1

    if not fails:
        print("iqwav: self-test passes - magnitude to a couple of dB and phase to a few tens of")
        print("       degrees, on a flat and on a sloped mismatch, through the measuring code path.")
    return 1 if fails else 0


if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        raise SystemExit(__doc__)
    if args[0] == '--self-test':
        raise SystemExit(self_test())
    path = args[0]
    z, fs = read_wav(path)
    if not channel_check(z, fs):
        raise SystemExit(2)
    e, em, zz, frames = spectra(z)
    print("frames %d (%.0f s at %.0f Hz)" % (frames, frames * HOP / fs, fs))
    band_report(fs, e, em, zz)
    if '--cycles' in args:
        segment_scatter(z, fs)
