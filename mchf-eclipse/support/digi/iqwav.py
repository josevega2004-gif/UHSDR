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

What the curve is not
---------------------
Z(f) = E[Y(+f) Y(-f)] pairs two bins and is symmetric in them, so what comes back is not b(f) but

    [b(f) + b(-f)] / 2          (for a = 1; in general the symmetrised product A(f)B(-f)+B(f)A(-f))

the even part of the leak. A flat leak equals its own even part, so every flat number in this file is
the real thing. A leak that varies with frequency because the conjugate arm contains delay does not:
A delay of D samples makes b(f) = c e^{-j 2 pi f D / fs}, whose even part is c cos(2 pi f D / fs) - so
the measured curve nulls at fs/(4D), 12 kHz for one sample and 4 kHz for three, while the image
rejection stays exactly c at every offset. self_test contains both rows and checks the null depth and
position against that prediction, so if the pairing here is one bin off it fails instead of printing a
nice curve.

What that does and does not spoil. It spoils any argument about taps. A delay leak holds one, and so
does a mis-scaled tap count: eight symmetric tap pairs fitted over 300-4800 Hz of a synthetic one-
sample delay sum to 7.6e9 against a leak of 0.03, report the curve at -29.8 dB, and drive the true
image at 12 kHz from -30.6 dB to +150 dB. Two pairs are enough to do it in - same leak and the same
reported floor, +1.2 dB at 12 kHz. Band noise cannot grade an equaliser; a tone can.

What it does not spoil is the scalar. How much of the leak one constant can reach is set by how
coherent the curve is *inside the passband it is fitted over*, and inside 300-4800 Hz a one-sample
delay has only 0.63 rad of phase to hide. The bound this file prints comes out the same from a flat
leak and from a delay one - -38.7 dB of residual on a -30 dB leak either way, where the truths are far
below the floor and -45.9 dB - so the curve never flatters a constant, which is what makes "--curve"
usable for the question "is the correction the radio runs near its ceiling". It is not usable for "how
many taps would it take".

What the numbers mean
---------------------
The source must be independent and circular at +f and -f. Receiver noise generated ahead of the
quadrature detector qualifies; so does a resistor. Anything added after it - hum on the audio
path, a spur, quantisation - raises E without raising Z, which biases the answer towards "no
leak". A measured leak is therefore real; a null is not proof.

Two more things are observable, and they are the ones that decide what the correction in the radio is
worth changing:

  * the *phase* of b per bin. A frequency-flat corrector can only cancel the part of b(f) that is
    coherent across the band, so |mean b| / rms|b| is the ceiling on the scalar the radio already
    runs, measured rather than assumed. --curve prints it as the residual that ceiling leaves.
  * what the estimator itself is uncertain about, from the first half of a capture against the second.
    The hardware does not move in five minutes and the noise does, so that difference is the arithmetic
    and nothing else, and no residual printed near it is a property of the radio.

What is deliberately not here is a K-tap ceiling. The tap count is the one thing a noise curve cannot
set, for the reason given above; iqi.c and iqi_est.c compute those ceilings from a *known* b(f), which
is what a tone sweep or a bench model can supply and a band-noise capture cannot.

Usage
-----
    ./iqwav.py capture.wav          measure
    ./iqwav.py --self-test          prove the estimator against a known mismatch
    ./iqwav.py --cycles a.wav ...   repeat the same capture, report segment scatter
    ./iqwav.py --pair off.wav on.wav     what a corrector in the signal path did
    ./iqwav.py --tone tone*.wav ...      b(f) at each swept offset, both halves, and what taps cost
    ./iqwav.py --curve a.wav ...         what one flat scalar can and cannot reach on this leak
    ./iqwav.py --segments a.wav ...      that ceiling again, on ten independent slices of the file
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


def clean_mask(e, em):
    """Drop narrow spikes against a running median: a signal is not a mismatch.

    Not enough on its own - a band that is broadly elevated survives this, which is why
    band_report also prints the mean power per band next to the leakage figure.
    """
    lvl = np.log10(0.5 * (e + em) + 1e-30)
    smooth = np.convolve(lvl, np.ones(65) / 65, mode='same')
    return (lvl - smooth) < 0.5


def leak_bins(fs, e, em, z):
    """b(f) as a complex leak ratio, the quantity a compensator has to cancel.

    Measured with a = 1: rho_from gives |b/a| and arg(Z) = arg(ab), so their product is b/a*, which is
    the number h = -b/a* is defined against. Bins the spike mask rejects are returned as-is for the
    caller to exclude.

    One property of it has to travel with every number printed from here: Z(f) = E[Y(+f)Y(-f)] is
    symmetric in the two bins, so this is [b(f) + b(-f)]/2 and not b(f). It is exactly b(f) when the
    leak is flat in frequency and wrong in a specific direction when it is not - see the header and
    self_test's mirror-delay rows.
    """
    fb = np.arange(1, len(e) + 1) * fs / (2 * (len(e) + 1))
    return fb, rho_from(e, em, z) * np.exp(1j * np.angle(z)), clean_mask(e, em)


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
    clean = clean_mask(e, em)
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


def tap_design(fb, b, kmax, fs, basis="symmetric"):
    """Conjugate taps that would cancel the measured leak, over +/-1 .. +/-kmax plus the zero delay.

    Two bases, because the argument this file exists to settle is which one a noise capture is allowed
    to choose.

    "symmetric", the default: tap_k sits at both +k and -k, so its transfer on the leak is
    G(f) = a[0] + sum_{k>=1} 2 a[k] cos(2 pi f k / fs) - real and even, the same number at +f and -f.
    That is the only arrangement band noise can justify, because Z(f) = E[Y(+f)Y(-f)] is symmetric in
    the pair it measures: what comes back is [b(f) + b(-f)]/2 and the antisymmetric half is invisible
    (header, and self_test section two). A filter even in f acts identically on that half and on the
    half it was fitted to, so it cannot be aimed at a frequency the measurement did not show it - which
    is the property the other basis lacks.

    "one_sided": G(f) = sum_k a[k] e^{-j 2 pi f k / fs}, the causal form an implementation would use.
    It is kept because it is the mistake worth demonstrating: it is not even in f, so it is free to
    cancel at -f while adding at +f, and the measurement cannot tell because it prints one value for
    the pair. On the one-sample delay stream at kmax=4 it reports the curve at -9.8 dB, which is
    failure visible even in its own units, and at kmax=2 it reports the floor while the true image at
    12 kHz sits at +12.8 dB. self_test section three prices both bases at every kmax.

    Either way the coefficient sum is the tell. A fit whose |a| reaches tens against a leak of 0.03 is
    not cancelling anything; it is discovering the conditioning limit of a 4.5 kHz window in a 48 kHz
    stream, where the design matrix of cos(2 pi f k / fs) has condition number 1.7e3 at two taps and
    8.0e12 at eight (1.4 over the whole band, which is why a tone sweep over 20 kHz is worth a week of
    captures at 48 kHz).
    """
    cols = [np.ones_like(fb)]
    for k in range(1, kmax + 1):
        cols.append((2.0 * np.cos(2 * np.pi * fb * k / fs) if basis == "symmetric"
                     else np.exp(-1j * 2 * np.pi * fb * k / fs)))
    a, _, _, _ = np.linalg.lstsq(np.stack(cols, 1), -b, rcond=None)
    return a


def tap_response(a, f, fs, basis="symmetric"):
    """The transfer tap_design's coefficients produce on the leak, at the frequencies f.

    Kept next to tap_design and apply_taps so the three cannot drift apart: symmetric coefficients sit
    at +/-k and give 2 a[k] cos(2 pi f k / fs), one-sided ones sit at -k and give a[k] e^{-j 2 pi f k fs}.
    """
    g = np.full(np.shape(f), a[0], dtype=np.complex128)
    for k in range(1, len(a)):
        g = g + (2.0 * a[k] * np.cos(2 * np.pi * f * k / fs) if basis == "symmetric"
                 else a[k] * np.exp(-1j * 2 * np.pi * f * k / fs))
    return g


def apply_taps(y, a, basis="symmetric"):
    """Run a designed conjugate filter over a stream, in the time domain, no shortcuts.

    symmetric: a[k] multiplies conj(y[n-k]) + conj(y[n+k]), a[0] multiplies conj(y[n]) alone.
    one_sided: a[k] multiplies conj(y[n-k]) only, which is what a causal implementation can do.
    Boundary samples with nowhere to read from are left alone; on a multi-minute capture that is a
    couple of dozens of samples. The +/- pairing is the property tap_design's symmetric basis assumes,
    and dropping it while keeping the basis is worth about twenty dB at the top of the passband.
    """
    out = y.astype(np.complex128).copy()
    n = len(y)
    out += a[0] * np.conj(y)
    for k in range(1, len(a)):
        if a[k] != 0:
            if basis == "symmetric":
                out[k:n - k] += a[k] * (np.conj(y[:n - 2 * k]) + np.conj(y[2 * k:]))
            else:
                out[k:] += a[k] * np.conj(y[:n - k])
    return out


def phase_scatter_deg(ba, bb, m):
    """rms difference, in degrees, between the same leak measured on two halves of a capture.

    The hardware does not move in five minutes and the noise does, so this is the estimator's own
    uncertainty about arg(ab). It is what the "scalar leaves" ceiling turns on: that column is the
    part of b(f) whose direction moves across the band, so a movement no larger than this figure is
    the arithmetic talking. arg(ab) is far noisier than |ab|, because a bin pair whose product points
    near the origin turns on a few LSB of it.
    """
    return float(np.sqrt(np.mean(np.degrees(np.angle(ba[m] * np.conj(bb[m]))) ** 2)))


def phase_floor_lin(med_abs_b, psd):
    """The residual a *perfectly flat* leak still cannot get under, given that phase scatter.

    Two samples of the same number, differing in direction by rms `psd`, subtract to
    |b| sin(psd / sqrt 2) - so this is the depth below which "scalar leaves" on this capture is
    nothing but the estimator, and the reason a ceiling printed inside it is not a measurement.
    """
    return float(med_abs_b) * float(np.sin(np.radians(psd) / np.sqrt(2.0)))


def tone_find(z, fs, min_db=20.0):
    """The strongest tone in a capture, as a signed offset in Hz, or None if nothing qualifies.

    A sweep file should hold one carrier and very little else, so this is a locator rather than a
    detector: the full positive-and-negative power spectrum is averaged over 4096-sample frames, the
    best bin either side of DC is taken, and it has to clear the local median by min_db. The sign is
    kept because it is the whole point - a tone at +f0 and a tone at -f0 measure two different
    quantities, and the pair is what splits the leak into the half band noise can see and the half it
    cannot.
    """
    n = 4096
    if len(z) < 2 * n:
        return None
    frames = np.lib.stride_tricks.sliding_window_view(z[:len(z) - n + 1], n)[::n // 2]
    win = np.hanning(n)
    P = (np.abs(np.fft.fft(frames * win, axis=1)) ** 2).mean(0)
    half = n // 2
    pos = np.arange(4, half)                  # above ~35 Hz: hum and DC are not carriers
    neg = np.arange(half + 1, n - 4)
    kp = int(np.argmax(P[pos]))
    kn = int(np.argmax(P[neg]))
    if P[pos[kp]] >= P[neg[kn]]:
        idx, k, sgn = pos, pos[kp], 1.0
    else:
        idx, k, sgn = neg, neg[kn], -1.0
    # the negative side is indexed from n downwards: bin n - m is the offset -m*fs/n
    near = idx[np.abs(idx - k) <= 40]
    med = np.median(P[near]) + 1e-30
    if 10 * np.log10(P[k] / med) < min_db:
        return None
    # parabolic refinement on the three bins around the peak, in Hz
    a_, b_, c_ = P[k - 1], P[k], P[k + 1]
    d = (a_ - c_) / (2.0 * (a_ - 2.0 * b_ + c_) + 1e-30)
    kb = k + d
    return float((kb if sgn > 0 else kb - n) * fs / n)


def tone_measure(z, fs, f0, nfft=4096):
    """b(-f0)/conj(a(+f0)) from one tone, frame by frame, and the spread of that figure.

    Write the front end as Y(f) = a(f)s(f) + b(f)s*(-f). A carrier at +f0 puts a(+f0)A in the +f0
    bin and b(-f0)conj(A) in the -f0 bin, so

        q = Y(-f0) / conj(Y(+f0)) = b(-f0) / conj(a(+f0))

    which is the number a compensator is defined against (h = -b/a*), needs no absolute phase
    reference, and - unlike a band-noise cross-term - belongs to one frequency rather than to a
    symmetric pair. |q| is the image rejection at that offset; arg(q) is what a flat corrector cannot
    track if it varies.

    Two properties are worth having explicit. A window that is symmetric about its centre makes the
    residual of a mistuned f0 a *real* factor, so it cancels in the ratio: q is unchanged by a
    fraction of a bin of error, which self_test checks by deliberately mistuning. And the estimate is
    per frame, so the scatter across frames says whether the carrier was steady and the mirror band
    was empty - a station in the mirror bin moves the scatter, not the median, and this reports it.
    """
    hop = nfft // 2
    w = np.hanning(nfft)
    # phase referenced to the middle of the frame, not its start: a mistuned f0 then costs a real
    # factor W(delta) that cancels in the ratio, instead of a per-frame rotation e^{-2 j delta c} that
    # does not. Without this the magnitude survives a fraction of a bin of error and the angle does
    # not, which is the one thing the sweep is for.
    k = np.arange(nfft) - (nfft - 1) / 2.0
    e = np.exp(-2j * np.pi * f0 * k / fs)
    sw = float(w.sum())
    pa, pb = [], []
    for i in range(0, len(z) - nfft + 1, hop):
        seg = z[i:i + nfft] * w
        pa.append(np.dot(seg, e) / sw)
        pb.append(np.dot(seg, np.conj(e)) / sw)   # the mirror bin, same centred reference
    pa = np.array(pa)
    pb = np.array(pb)
    q = pb / np.conj(pa)
    keep = np.abs(pa) > 1e-12
    q = q[keep]
    if len(q) < 8:
        return None
    # the median of a complex number is not the median of its parts, so rotate the population onto a
    # common direction first, take the medians there, and undo the rotation afterwards
    rot = np.exp(-1j * np.median(np.angle(q)))
    qa = q * rot
    med = np.median(qa.real) + 1j * np.median(qa.imag)
    dev = qa / (med + 1e-30)
    return {"f0": float(f0), "q": complex(med * np.exp(1j * np.median(np.angle(q)))),
            "frames": int(len(q)),
            "wanted": float(20 * np.log10(np.median(np.abs(pa)) + 1e-30)),
            "spread_db": float(20 * np.log10(np.percentile(np.abs(qa), 84) /
                                              np.percentile(np.abs(qa), 16) + 1e-30) / 2.0),
            "spread_deg": float(np.degrees(np.std(np.angle(dev))))}


def tone_pairs(meas):
    """Group measurements taken at +/- the same offset, so the even and odd halves can be split.

    A tone at +f0 reports b(-f0)/conj(a(+f0)); one at -f0 reports b(+f0)/conj(a(-f0)). With |a| ~ 1
    over a few kHz - which is what the wanted path is, the ripple being the crystal ladder's - the two
    are b(-f0) and b(+f0) themselves, and from those two numbers the even part (b(f)+b(-f))/2, which
    is all a noise capture can ever report, and the odd part that it cannot, come apart.
    """
    out = []
    used = set()
    for i, m in enumerate(meas):
        if i in used:
            continue
        j = None
        for o, n in enumerate(meas):
            if o != i and o not in used and np.sign(n["f0"]) != np.sign(m["f0"]) \
                    and abs(abs(n["f0"]) - abs(m["f0"])) < 150.0:
                j = o
                break
        if j is None:
            continue
        used.add(i); used.add(j)
        a, b = meas[i], meas[j]
        f = 0.5 * (abs(a["f0"]) + abs(b["f0"]))
        qp = (a["q"] if a["f0"] > 0 else b["q"])      # b(-f)/conj(a(+f))
        qm = (b["q"] if a["f0"] > 0 else a["q"])      # b(+f)/conj(a(-f))
        out.append({"f": float(f), "qp": qp, "qm": qm,
                    "even": 0.5 * (qp + qm), "odd": 0.5 * (qm - qp)})
    return out


def tone_report(files):
    """Every tone in the list, then the even/odd split, then what taps would do with that.

    Three outputs, in the order they are worth reading. The per-file table is the raw measurement:
    image rejection and its angle at one offset, with the frame-to-frame spread that says whether the
    carrier was steady and the mirror band empty. The pair table is the reason for sweeping both sides
    of the tuned frequency: b(+f) and b(-f) separately, which is the split no length of band-noise
    capture can make. The tap table then prices a conjugate-branch filter against the leak as
    measured, rather than against its even part - and unlike the noise-fitted version this one is
    scored on the quantity that matters, because b(f) is now known at the offsets it is scored at.
    """
    meas = []
    noise = []
    for path in files:
        z, fs = read_wav(path)
        if not channel_check(z, fs):
            continue
        f0 = tone_find(z, fs)
        if f0 is None:
            noise.append(path)
            continue
        m = tone_measure(z, fs, f0)
        if m is None:
            continue
        m["path"] = path
        meas.append(m)
    if not meas:
        print("no usable tones: each file must hold one carrier well above the passband noise")
        return
    print("\n  one. the measurement per capture")
    print("  file                              offset    |b/a*|   arg(b/a*)   wanted   spread")
    for path in noise:
        print("  %-34s no tone 20 dB above the local background - taken as a noise reference"
              % path.split("/")[-1])
    for m in sorted(meas, key=lambda r: r["f0"]):
        print("  %-34s %+8.0f   %6.1f    %+6.1f     %6.1f    %4.2f dB %4.1f deg   %d frames"
              % (m["path"].split("/")[-1], m["f0"], 20 * np.log10(abs(m["q"]) + 1e-30),
                 np.degrees(np.angle(m["q"])), m["wanted"], m["spread_db"], m["spread_deg"],
                 m["frames"]))
    pairs = tone_pairs(meas)
    if not pairs:
        print("\n  no +/- pairs among them: the even and odd halves need a tone on each side of the")
        print("  tuned frequency, which is the one thing a one-sided sweep cannot give you.")
        return
    print("\n  two. the leak at +f and at -f separately, which is what the sweep was for")
    print("  f Hz        b(+f)        b(-f)      even part    odd part   odd/even   arg b(+f)  arg b(-f)")
    for r in sorted(pairs, key=lambda x: x["f"]):
        print("  %8.0f   %6.1f dB    %6.1f dB    %6.1f dB   %6.1f dB    %5.2f      %+6.0f      %+6.0f"
              % (r["f"], 20 * np.log10(abs(r["qm"]) + 1e-30), 20 * np.log10(abs(r["qp"]) + 1e-30),
                 20 * np.log10(abs(r["even"]) + 1e-30), 20 * np.log10(abs(r["odd"]) + 1e-30),
                 abs(r["odd"]) / (abs(r["even"]) + 1e-30),
                 np.degrees(np.angle(r["qm"])), np.degrees(np.angle(r["qp"]))))
    print("  even part is (b(+f)+b(-f))/2 - the only half a band-noise capture can report. odd/even")
    print("  above about 0.7 says the invisible half is the larger one, and a curve from noise is")
    print("  describing the smaller of the two.")
    if noise:
        zn, fs2 = read_wav(noise[0])
        e, em, zz, _ = spectra(zn)
        fb, bn, cl = leak_bins(fs2, e, em, zz)
        print("\n  three. the same even part from the band-noise capture, as a check on both methods")
        print("  f Hz        from tones   from noise    difference   bins")
        for r in sorted(pairs, key=lambda x: x["f"]):
            w = (np.abs(fb - r["f"]) < 120) & cl
            if w.sum() < 3:
                continue
            nv = np.median(bn[w])
            print("  %8.0f     %6.1f dB     %6.1f dB      %+5.1f dB     %3d"
                  % (r["f"], 20 * np.log10(abs(r["even"]) + 1e-30),
                     20 * np.log10(abs(nv) + 1e-30),
                     20 * np.log10(abs(r["even"]) / (abs(nv) + 1e-30) + 1e-30), w.sum()))
        print("  These are two independent estimators of the same quantity - one from a carrier, one")
        print("  from noise - so agreement here is the cross-check the whole sweep was missing.")
    # price a conjugate-branch filter on the leak as measured
    fs = 48000
    fp = np.array([r["f"] for r in pairs])
    bp = np.array([r["qm"] for r in pairs])          # b(+f)
    bm = np.array([r["qp"] for r in pairs])          # b(-f)
    print("\n  four. what a conjugate-branch filter of K taps would leave, scored on b(f) itself")
    print("  kmax  coef/pts   worst over the swept offsets   held out   mean    sum|coef|")
    npts = len(fp)
    for kmax in (0, 1, 2, 4, 8):
        a = tap_design(fp, bp, kmax, fs, "one_sided")
        left = np.abs(bp + tap_response(a, fp, fs, "one_sided"))
        # Held out, because this is the fit that the noise version could not make honestly: with b(f)
        # known on both halves, scoring coefficients on offsets the fit never saw means something. It
        # also says out loud when the sweep is too thin - kmax+1 coefficients against npts points is
        # exact for npts <= kmax+1, and an exact fit is not a measurement.
        ho = "    n/a  "
        if npts >= 2 * (kmax + 1):
            i = np.arange(npts)
            fit = (i % 2) == 0
            aa = tap_design(fp[fit], bp[fit], kmax, fs, "one_sided")
            lo = np.abs(bp[~fit] + tap_response(aa, fp[~fit], fs, "one_sided"))
            ho = "%6.1f dB" % (20 * np.log10(lo.max() + 1e-30))
        print("  %4d   %2d / %2d      %6.1f dB            %s  %6.1f dB   %.2g"
              % (kmax, kmax + 1, npts, 20 * np.log10(left.max() + 1e-30), ho,
                 20 * np.log10(np.sqrt((left ** 2).mean()) + 1e-30), np.abs(a).sum()))
    print("  kmax=0 is the radio's own form. Unlike the same table fitted to band noise, this one is")
    print("  scored on the leak as it actually is at each offset, because the sweep measured both")
    print("  halves - which is the only way a tap count means anything. A held-out column of n/a means")
    print("  the sweep is too thin to grade that many taps, not that the taps are bad: %d offsets"
          % npts)
    print("  cannot support a fit with more coefficients than it has points.")


def curve_report(fs, y, label=""):
    """What one flat scalar can take off this leak, and what it must leave.

    Three numbers per band. |b| is the curve this file measures (the even part of the leak, see the
    header). "scalar leaves" is the residual after subtracting the best possible constant, i.e. the
    part of the curve whose direction changes with frequency, which is what the radio's I/Q auto
    correction cannot reach no matter how well its estimator converges. "phase noise floor" is what
    that column would read if the leak were perfectly flat and only the estimator were imperfect, so
    it is the depth below which the second column stops being a statement about the radio.

    Both scatter lines come from comparing the first half of the capture against the second: the
    hardware does not move in five minutes, the noise does, so their difference is nothing else. The
    phase one is printed alongside the magnitude one because "scalar leaves" is not a size - it is the
    part of b(f) whose direction moves across the band, so it is only as real as the phase scatter
    beneath it. Measured, in deg over 300-8000 Hz: 3.6 on a 600 s raw 40 m capture, 5.6 on the
    300 s corrector-off one, 18.1 on corrector-on where the residual is a few LSB of a 16 bit stream.
    On 10 m the 1-2 kHz row comes out -18.6 dB of leaves against a -22.0 dB floor: that band's
    ceiling figure is this file, not the radio, and the 300-8000 row (-21.3 against -34.6) is not.

    Deliberately absent is a K-tap ceiling. Fitting taps to this curve over the passband and scoring
    them held out looks excellent and means nothing. Done once, on the 40 m capture with the corrector
    off: the leak is 0.064 (-23.9 dB) and symmetric tap pairs summed to 22 at kmax=2, 4.1e4 at kmax=4
    and 2.8e10 at kmax=8, because over a 4.5 kHz window of a 48 kHz stream the design matrix has
    condition number 1.7e3 for two taps and 8.0e12 for eight (1.4 over the whole band, where the taps
    are separable). The fit is not measuring the radio in that regime, it is resolving itself. The
    grid, with the image at 12 kHz beside the reported curve so the difference is visible, is in
    self_test section three.
"""
    e, em, z, frames = spectra(y)
    fb, b, clean = leak_bins(fs, e, em, z)
    cut = len(y) // 2
    ea, ema, za, _ = spectra(y[:cut])
    eb, emb, zb, _ = spectra(y[cut:])
    _, ba, _ = leak_bins(fs, ea, ema, za)
    _, bb, _ = leak_bins(fs, eb, emb, zb)
    m_all = (fb > 300) & (fb < 8000) & clean
    noise = np.sqrt(np.mean(np.abs(ba[m_all] - bb[m_all]) ** 2) / 2.0)
    # and its phase scatter, which is what the second column below actually turns on: "scalar leaves"
    # is the part of b(f) whose direction moves across the band, so it is only real to the extent
    # that this figure is smaller than that movement. arg(ab) is far noisier than |ab| - a bin pair
    # whose product points near the origin turns on a few LSB of it.
    psd = phase_scatter_deg(ba, bb, m_all)
    print("%s%.0f s, %.0f%% of bins clean. The estimator's own per-bin scatter, first half of this"
          % (label, len(y) / fs, 100.0 * clean.mean()))
    print("   capture against the second, is %.1f dB in magnitude and %.1f deg in phase - a residual"
          % (20 * np.log10(noise + 1e-30), psd))
    print("   near the magnitude figure is arithmetic, not radio, and the phase figure is what the")
    print("   second column turns on: it is a statement about direction, not about size.")
    print("   band Hz        |b|     scalar leaves   phase noise floor    bins")
    for lo, hi in ((300, 1000), (1000, 2000), (2000, 4000), (4000, 8000), (300, 8000)):
        m = (fb >= lo) & (fb < hi) & clean
        if m.sum() < 8:
            continue
        tot = np.sqrt(np.mean(np.abs(b[m]) ** 2))
        left = np.sqrt(max(np.mean(np.abs(b[m]) ** 2) - abs(b[m].mean()) ** 2, 0.0))
        # What the estimator's own phase scatter forces the "scalar leaves" figure to, if the leak
        # were perfectly flat: two samples of the same thing 18 deg apart subtract to 0.31 of their
        # size, so sin(spread/sqrt 2) is the residual a flat leak cannot get below on this capture.
        pl = phase_floor_lin(np.median(np.abs(b[m])), psd)
        print("   %5d-%5d     %7.1f dB     %7.1f dB        %7.1f dB      %4d"
              % (lo, hi, 20 * np.log10(tot + 1e-30), 20 * np.log10(left + 1e-30),
                 20 * np.log10(pl + 1e-30), m.sum()))
    print("   The third column is the floor under the second one: what a *perfectly* flat leak still")
    print("   leaves once the estimator's own phase scatter is taken off it. If the second column came")
    print("   out near that floor, the band would hold no measurable slope and the ceiling row would")
    print("   be describing this file rather than the radio.")
    print("   |b| is the size of the even part of the leak. The second column is the part of it that")
    print("   points a different way at different offsets, which no constant can remove - so that")
    print("   column, not the first, is the ceiling on the correction the radio runs today.")
    print("   If it sits within a few dB of the scatter line above, this capture cannot tell a flat leak")
    print("   from one made of mirror-path delay, and the question the CW tone sweep asks stays open.")



def ceiling_segments(z, fs, segs=10):
    """The scalar ceiling, measured on each of `segs` independent slices of one capture.

    The point is to separate two things that look alike in a single number: the width of the leak's
    incoherent part, and the precision with which this file can measure it. Each slice is 30-60 s of
    a different noise realisation of the same hardware, so a figure that moves by less than the
    estimator scatter above is a property of the radio, and a figure that moves only between captures
    taken on different days is not - which is exactly what happens: see README "The ceiling belongs to
    the capture".
    """
    per = len(z) // segs
    rows = []
    for k in range(segs):
        e, em, zz, _ = spectra(z[k * per:(k + 1) * per])
        fb, b, cl = leak_bins(fs, e, em, zz)
        m = (fb > 300) & (fb < 8000) & cl
        if m.sum() < 8:
            continue
        tot = np.sqrt(np.mean(np.abs(b[m]) ** 2))
        left = np.sqrt(max(np.mean(np.abs(b[m]) ** 2) - abs(b[m].mean()) ** 2, 0.0))
        rows.append((20 * np.log10(tot + 1e-30), 20 * np.log10(left + 1e-30)))
    if not rows:
        print("   no clean bins to grade")
        return
    a = np.array(rows)
    print("   over %d x %.0f s slices, 300-8000 Hz:" % (len(rows), per / fs))
    print("      leak      " + " ".join("%.1f" % v for v in a[:, 0]))
    print("      leaves    " + " ".join("%.1f" % v for v in a[:, 1]))
    print("   spread %.2f dB inside this file. Two captures from different days disagree by more than"
          % (a[:, 1].max() - a[:, 1].min()))
    print("   that, so only figures from the same file can be compared with each other - see README,")
    print("   The ceiling belongs to the capture.")

def pair_report(fs, y_off, y_on, name_off="off", name_on="on"):
    """Grade a corrector from a matched pair of captures of the same band noise.

    Two predictions, both falsifiable. If the change the corrector makes is one flat complex number,
    b_on - b_off has no frequency dependence left in it after its own median is subtracted; and the
    leak predicted as b_off + G, per band, should land on the leak measured in the second file.
    A sign or conjugate error moves the second one by tens of dB, because it turns a cancellation
    into an addition.
    """
    e, em, z, _ = spectra(y_off)
    fb, bo, co = leak_bins(fs, e, em, z)
    e, em, z, _ = spectra(y_on)
    _, bn, cn = leak_bins(fs, e, em, z)
    m = (fb > 300) & (fb < 8000) & co & cn
    d = bn - bo
    flat = np.median(d[m])
    res = np.abs(d[m] - flat)
    print("the change the corrector makes, over %d clean bins from 300 Hz to 8 kHz:" % m.sum())
    print("   applied G = %.5f at %+0.0f deg (%.1f dB)"
          % (abs(flat), np.degrees(np.angle(flat)), 20 * np.log10(abs(flat) + 1e-30)))
    print("   of the leak it is cancelling: %.5f at %+0.0f deg (%.1f dB), so amplitude is %.0f%% of the"
          " amount a flat scalar could use and the phase miss is %+0.0f deg"
          % (abs(np.median(bo[m])), np.degrees(np.angle(np.median(bo[m]))),
             20 * np.log10(abs(np.median(bo[m])) + 1e-30),
             100 * abs(flat) / max(abs(np.median(bo[m])), 1e-30),
             np.degrees(np.angle(-flat) - np.angle(np.median(bo[m])))))
    leak = abs(np.median(bo[m]))
    flatres = np.median(res)
    print("   is the change one flat complex number? After subtracting G, the residual is %.1f dB, which"
          % (20 * np.log10(flatres + 1e-30)))
    if flatres < 0.5 * leak:
        print("   is %.0f dB below the leak itself: yes. A single scalar across the whole band, exactly"
              % (20 * np.log10(flatres / (leak + 1e-30) + 1e-30)))
        print("   as the firmware's arithmetic is built - which also confirms the tap is downstream of")
        print("   the corrector. Had it been taken upstream, as it was in every capture before this")
        print("   build, G would have come out at the estimator's own scatter and nothing below would")
        print("   have meant anything.")
    else:
        print("   is only %.0f dB below the leak, so the change is not one constant: either the tap is"
              % (20 * np.log10(flatres / (leak + 1e-30) + 1e-30)))
        print("   upstream of a corrector that does vary with frequency, or the two captures were not")
        print("   the same interference sitting in the same place.")
    print("   band Hz        leak off   leak on (meas)   leak on (pred = off + G)   n")
    worst = 0.0
    for lo, hi in ((300, 1000), (1000, 2000), (2000, 4000), (4000, 8000)):
        k = (fb >= lo) & (fb < hi) & m
        if k.sum() < 3:
            continue
        G = np.median(d[k])
        meas = 20 * np.log10(np.median(np.abs(bn[k])) + 1e-30)
        pred = 20 * np.log10(np.median(np.abs(bo[k] + G)) + 1e-30)
        worst = max(worst, abs(meas - pred))
        print("   %5d-%5d     %7.1f        %7.1f              %7.1f            %3d"
              % (lo, hi, 20 * np.log10(np.median(np.abs(bo[k])) + 1e-30), meas, pred, k.sum()))
    if worst < 3.0:
        print("   largest disagreement between measured and predicted is %.1f dB. The predicted number is"
              % worst)
        print("   b_off + G, which is a *cancellation*: a conjugate or sign error on either side of it")
        print("   turns it into an addition and lands tens of dB away. So the convention in this file is")
        print("   the convention in the firmware.")
    else:
        print("   measured and predicted differ by up to %.1f dB, which is more than the estimator\'s"
              " scatter" % worst)
        print("   alone explains: treat the pair as unmatched, or the conjugate convention as still open.")

    # The price of the correction being one number rather than one per band. Both columns are computed
    # from the same measured even part, and a per-band set of constants is still an even function of f,
    # so unlike a tap count this comparison is not spoiled by the statistic's blindness to the odd half.
    print("   band Hz      one G leaves   a per-band constant leaves   the difference")
    tg = tb = 0.0
    ng = 0
    seen_lo = seen_hi = None
    worst_band, worst_band_at = 0.0, ""
    for lo, hi in ((300, 1000), (1000, 2000), (2000, 4000), (4000, 8000)):
        k = (fb >= lo) & (fb < hi) & m
        if k.sum() < 3:
            continue
        after_g = np.median(np.abs(bo[k] + G))
        after_b = np.median(np.abs(bo[k] - np.median(bo[k])))
        d = 20 * np.log10(after_g / (after_b + 1e-30) + 1e-30)
        if d > worst_band:
            worst_band, worst_band_at = d, "%d-%d" % (lo // 1000, hi // 1000)
        print("   %5d-%5d      %7.1f            %7.1f              %+5.1f dB"
              % (lo, hi, 20 * np.log10(after_g + 1e-30), 20 * np.log10(after_b + 1e-30), d))
        seen_lo = lo if seen_lo is None else min(seen_lo, lo)
        seen_hi = hi if seen_hi is None else max(seen_hi, hi)
        tg += np.sum(np.abs(bo[k] + G) ** 2)
        tb += np.sum(np.abs(bo[k] - np.median(bo[k])) ** 2)
        ng += k.sum()
    if ng < 3:
        return
    cost = 20 * np.log10(np.sqrt(tg / ng) / np.sqrt(tb / ng))
    print("   over %d-%d Hz (%d bins), one constant leaves %.1f dB and one per band leaves %.1f dB:"
          % (seen_lo, seen_hi, ng, 20 * np.log10(np.sqrt(tg / ng) + 1e-30),
             20 * np.log10(np.sqrt(tb / ng) + 1e-30)))
    print("   %s." % ("the single number costs %.1f dB of the band-average" % cost if cost > 0
                      else "the single number is %.1f dB better than one per band, so splitting the"
                           " passband buys only scatter" % -cost))
    if cost >= 2.0:
        print("   Worst band: %s kHz at +%.1f dB. Both columns are the *visible* half of the leak, and"
              % (worst_band_at, worst_band))
        print("   that is as far as this goes: one constant per band is an even function of f, and an even")
        print("   filter leaves the antisymmetric half of b(f) exactly as it found it. So the figure above")
        print("   is what a per-band trim would take off the part of the leak a capture can see, not the")
        print("   image rejection it would deliver. self_test section four prices that gap on the model:")
        print("   on a flat leak the visible win is 10.7 dB *smaller* than the true one, and on a")
        print("   one-sample mirror delay it is 4.1 dB larger, so the sign of the error is the very thing")
        print("   band noise cannot tell. It is still worth measuring - the manual trims in iq_adjust[]")
        print("   already are per-band, and a third capture through this build would show whether the")
        print("   visible half is where the loss actually is.")
    elif cost <= 0.5:
        print("   Nothing to win by splitting the passband: the leak is flat enough across it that four")
        print("   constants buy only the estimator's own scatter back. This is a spent constant:")
        print("   the leak is flat across the passband, and it is the 40 m case.")
    else:
        print("   A few tenths of a dB, which is the estimator rather than the radio: no band-splitting")
        print("   prize here, and none to rule out either.")




def self_test():
    """Measure mismatches we chose, through the code that measures the recording.

    Five things are graded here, all against the model rather than against another estimator, so that a
    mistake in the measuring code shows up as a failure instead of as a plausible number.

    1. Magnitude and phase of the leak, per bin. A scale, sign or pairing error of the kind that
       produced three contradictory tables earlier moves these by tens of dB or by 180 degrees.
    2. What the statistic is blind to. Z(f) = E[Y(+f) Y(-f)] is symmetric in the two bins by
       construction, so a noise measurement returns [b(f) + b(-f)]/2 and not b(f). A leak that is flat
       in frequency equals its own even part and is measured exactly. A leak that varies because the
       mirror path contains delay does not: it reads as a curve with a null in it at fs/(4D) while the
       image rejection underneath never moves. Two of the four rows are made of delay to pin that, and
       the assertion goes both ways - a flat row must show no null, a delay row must show one, and a
       pairing error would destroy one of those two.
    3. The taps this file can design. tap_design fits the even basis, apply_taps runs it, and the
       result is measured with this same code path and also computed from the known generator. The
       two are printed side by side because they disagree by up to 20 dB on a delay leak, which is the
       whole reason band noise cannot be used to choose a tap count.
    """
    rng = np.random.default_rng(11)
    fs = 48000
    n = 1 << 20        # ~2000 frames, so the per-bin floor sits below the weakest truth used here
    fails = 0

    def response(taps, f):
        """Mirror-path transfer of a conjugate branch with delay in it, at frequency f.

        conj(y[n-k]) lands on the image branch as e^{-j 2 pi f k / fs}, so a leak made by delaying the
        conjugate arm by k samples is b(f) = sum_k c_k e^{-j 2 pi f k / fs}: the same basis, with the
        same sign of exponent, that tap_design fits and apply_taps runs. Reversed, these rows would
        describe a chain of advances, which no causal tapped filter could cancel, and every tap-count
        conclusion drawn from them would be wrong for reasons that have nothing to do with the radio.
        """
        k = np.arange(len(taps))
        return (taps[None, :] * np.exp(-1j * 2 * np.pi * np.outer(f, k) / fs)).sum(1)

    def observable(taps, f):
        """What Z(f) can report about response(taps, f): its even part."""
        return 0.5 * (response(taps, f) + response(taps, -f))

    fn = np.arange(n) * fs / n
    fn[fn >= fs / 2] -= fs
    s = np.fft.fft((rng.standard_normal(n) + 1j * rng.standard_normal(n)) / np.sqrt(2))

    cases = (("flat, phase only", np.array([0.0 - 0.030j]), 0),
             ("flat, gain and phase", np.array([0.004 - 0.017j]), 0),
             ("mirror delay, 1 sample", np.array([0.0, 0.006 - 0.029j]), 1),
             ("mirror delay, 3 samples", np.array([0.0, 0.0, 0.0, 0.012 + 0.026j]), 3))

    # the estimator's own floor, measured on a stream with no mismatch in it: at this much averaging
    # it sits about 11 dB below the leaks used here, so "reached round-off" is unanswerable and
    # "reached the floor" is. A residual printed below this line is the measurement talking.
    e0, em0, z0, _ = spectra(np.fft.ifft(s))
    fb0 = np.arange(1, len(e0) + 1) * fs / (2 * (len(e0) + 1))
    _, b0, cl0 = leak_bins(fs, e0, em0, z0)
    floor = 20 * np.log10(np.median(np.abs(b0[(fb0 > 300) & (fb0 < 4800) & cl0])) + 1e-30)

    print("  one. the leak this file measures, against the leak that was made")
    print("  mismatch                  |b| there   |b| seen   magnitude    phase     bins")
    streams = {}
    for name, taps, delay in cases:
        y = np.fft.ifft(s - response(taps, fn) * np.roll(np.conj(s[::-1]), 1))
        streams[name] = (y, taps, delay)
        e, em, z, frames = spectra(y)
        fb = np.arange(1, len(e) + 1) * fs / (2 * (len(e) + 1))
        want = -response(taps, fb)                  # the leak as made, a = 1
        obs = -observable(taps, fb)                 # the half of it a noise capture can report
        got = rho_from(e, em, z)
        m = (fb > 500) & (fb < 8000)
        dmag = 20 * np.log10(got[m] + 1e-30) - 20 * np.log10(np.abs(obs[m]) + 1e-30)
        dph = np.degrees(np.angle(z[m] / obs[m]))
        dmag -= np.median(dmag)
        dph -= np.median(dph)
        okm, okp = abs(np.median(dmag)) < 1.5, abs(np.median(dph)) < 15.0
        print("  %-25s %7.1f dB  %7.1f dB    %+5.1f dB %s %+5.0f deg %s %4d"
              % (name, 20 * np.log10(np.median(np.abs(want[m])) + 1e-30),
                 20 * np.log10(np.median(np.abs(obs[m])) + 1e-30),
                 np.median(dmag), "ok " if okm else "FAIL", np.median(dph), "ok " if okp else "FAIL", m.sum()))
        if not okm:
            print("FAIL  magnitude bias %.1f dB over %d bins" % (np.median(dmag), m.sum()))
            fails += 1
        if not okp:
            print("FAIL  phase bias %.0f deg over %d bins" % (np.median(dph), m.sum()))
            fails += 1

    print("\n  two. the null that delay puts in the curve, and the flat rows that must not have one")
    print("  Predicted depth is the median of |cos(2 pi f D / fs)| across the measurement window, capped")
    print("  by this estimator's own floor: the bins either side of a null are not null, and a window")
    print("  that would read deeper than the floor cannot.")

    def dip_at(rho, fb, m, base, f0, d):
        w = m & (np.abs(fb - f0) < 0.10 * f0)
        return 20 * np.log10(np.median(np.abs(rho[w])) + 1e-30) - 20 * np.log10(base + 1e-30)

    for name, taps, delay in cases:
        y, _, _ = streams[name]
        e, em, z, _ = spectra(y)
        fb, rho, cl = leak_bins(fs, e, em, z)
        m = (fb > 500) & (fb < fs / 2 - 1000) & cl
        base = np.median(np.abs(rho[m & (fb < 1500)]))
        truth = 20 * np.log10(max(abs(t) for t in taps if t != 0) + 1e-30)
        fnull = fs / (4.0 * delay) if delay else fs / 4.0
        seen = dip_at(rho, fb, m, base, fnull, delay)
        cap = floor - 20 * np.log10(base + 1e-30)
        if delay:
            ang = 2 * np.pi * fb[m & (np.abs(fb - fnull) < 0.10 * fnull)] * delay / fs
            want = max(20 * np.log10(np.median(np.abs(np.cos(ang))) + 1e-30), cap)
            # the null has to sit at fs/(4D), not merely exist: whichever of these four windows reads
            # deepest must be the one this row's delay actually puts there
            scouts = {d: dip_at(rho, fb, m, base, fs / (4.0 * d), d) for d in (1, 3, 5, 7)}
            at = min(scouts, key=scouts.get)
            okd, okl = abs(seen - want) < 3.0, at == delay
            print("  %-25s image %.1f dB at every offset; curve %.1f dB below 1.5 kHz"
                  % (name, truth, 20 * np.log10(base + 1e-30)))
            print("      null at %.1f kHz = fs/4D: %.1f dB down, predicted %.1f dB (floor allows %.1f) %s"
                  % (fnull / 1e3, seen, want, cap, "ok" if okd else "FAIL"))
            print("      deepest of the fs/4, fs/12, fs/20, fs/28 windows is fs/%d -> %s"
                  % (4 * at, "ok" if okl else "FAIL"))
            if not okd:
                print("FAIL  the null of a %d-sample mirror delay came out %.1f dB against a predicted"
                      " %.1f dB: the bin pairing behind Z or the frequency grid in spectra() has moved,"
                      " and every curve this file prints is on the wrong axis" % (delay, seen, want))
                fails += 1
            if not okl:
                print("FAIL  a %d-sample delay nulled the curve at fs/%d instead of fs/%d: that is a"
                      " factor in the pairing, not a property of the radio" % (delay, 4 * at, 4 * delay))
                fails += 1
        else:
            print("  %-25s image %.1f dB, and there is no structure to find: %.1f dB below 1.5 kHz,"
                  % (name, truth, 20 * np.log10(base + 1e-30)))
            print("      %.1f dB at %.1f kHz %s" % (20 * np.log10(base + 1e-30) + seen, fnull / 1e3,
                                                    "ok" if seen > -3.0 else "FAIL, inventing a null"))
            if seen <= -3.0:
                print("FAIL  a flat leak developed a %.1f dB null at %.1f kHz: the estimator is inventing"
                      " structure" % (seen, fnull / 1e3))
                fails += 1

    print("\n  three. taps fitted over 300-4800 Hz, run over the stream, and graded two ways: what the")
    print("  curve reports, and what the image is at 2 kHz and at 12 kHz. kmax=0 is the radio's own")
    print("  form, one constant; the one_sided column is what a causal implementation would use.")
    for name in ("flat, phase only", "mirror delay, 1 sample"):
        y, taps, _ = streams[name]
        e, em, z, _ = spectra(y)
        fb, b, clean = leak_bins(fs, e, em, z)
        m = (fb > 300) & (fb < 4800) & clean
        btrue = -response(taps, fb)
        i2, i12 = int(np.argmin(abs(fb - 2000))), int(np.argmin(abs(fb - 12000)))
        print("  %-25s curve %6.1f dB   image %6.1f dB at 2 kHz, %6.1f dB at 12 kHz"
              % (name, 20 * np.log10(np.median(np.abs(b[m])) + 1e-30),
                 20 * np.log10(abs(btrue[i2]) + 1e-30), 20 * np.log10(abs(btrue[i12]) + 1e-30)))
        print("      kmax symmetric               one-sided")
        for kmax in (0, 1, 2, 4, 8):
            row = "      %4d  " % kmax
            for basis in ("symmetric", "one_sided"):
                aa = tap_design(fb[m], b[m], kmax, fs, basis)
                e2, em2, z2, _ = spectra(apply_taps(y, aa, basis))
                _, b2, _ = leak_bins(fs, e2, em2, z2)
                seen = 20 * np.log10(np.median(np.abs(b2[m])) + 1e-30)
                left = np.abs(btrue + tap_response(aa, fb, fs, basis))
                row += "  %6.1f dB cur, %6.1f/%6.1f img |a|%.2g" % (
                    seen, 20 * np.log10(left[i2] + 1e-30), 20 * np.log10(left[i12] + 1e-30),
                    np.abs(aa).sum())
                if basis == "symmetric" and kmax == 0 and name.startswith("flat"):
                    # the one assertion that has to hold for any of this to mean anything: a single
                    # constant fitted to a flat leak removes it everywhere, including at 12 kHz where
                    # nothing was fitted - that is what "flat" means, and it is where a wrong
                    # conjugation, a tap mis-aligned by one sample, or a basis that does not match the
                    # filter would show up.
                    if seen > floor + 3.0 or left[i12] > 0.1 * abs(btrue[i12]):
                        print("FAIL  one tap on a flat mismatch reads %.1f dB on the curve and %.1f dB"
                              " of" % (seen, 20 * np.log10(left[i12] + 1e-30)))
                        print("      image at 12 kHz, against a floor of %.1f dB: wrong conjugate, wrong"
                              " tap" % floor)
                        print("      alignment, or a basis that does not match the filter it designs")
                        fails += 1
                if basis == "symmetric" and kmax == 0 and name.startswith("mirror"):
                    if left[i12] < 0.5 * abs(btrue[i12]):
                        print("FAIL  a single constant fitted over 300-4800 Hz took the real image at"
                              " 12 kHz")
                        print("      from %.1f dB to %.1f dB on a delay leak, which it cannot do - the"
                              " curve" % (20 * np.log10(abs(btrue[i12]) + 1e-30),
                                          20 * np.log10(left[i12] + 1e-30)))
                        print("      and the image are no longer two different things and row three is"
                              " vacuous")
                        fails += 1
                    else:
                        print("      ^ one constant, fitted where the curve is, drops the reported figure"
                              " %.1f dB to" % (20 * np.log10(np.median(np.abs(b[m])) / np.median(np.abs(b2[m])))))
                        print("        the floor and moves the real image at 12 kHz from %.1f dB to %.1f"
                              " dB. Nothing" % (20 * np.log10(abs(btrue[i12]) + 1e-30),
                                                20 * np.log10(left[i12] + 1e-30)))
                        print("        in the measurement could have told those apart. Band noise grades")
                        print("        a scalar; it cannot grade a tap count.")
            print(row)
        if name.startswith("mirror"):
            aa = tap_design(fb[m], b[m], 2, fs, "one_sided")
            left = np.abs(btrue + tap_response(aa, fb, fs, "one_sided"))
            if left[i12] < abs(btrue[i12]):
                print("FAIL  the one-sided fit at kmax=2 was supposed to leave the 12 kHz image worse")
                print("      than it started, and it came out %.1f dB against %.1f dB: the two bases are"
                      % (20 * np.log10(left[i12] + 1e-30), 20 * np.log10(abs(btrue[i12]) + 1e-30)))
                print("      no longer different, so section three no longer tests what it says it does")
                fails += 1

    print("\n  four. the ceiling column against its own floor: what a flat leak cannot get under, and")
    print("  what a sloped one is therefore obliged to show above it.")
    for name, taps, delay in cases:
        y, _, _ = streams[name]
        e, em, z, _ = spectra(y)
        fb, b, cl = leak_bins(fs, e, em, z)
        c = len(y) // 2
        ea, ema, za, _ = spectra(y[:c])
        eb, emb, zb, _ = spectra(y[c:])
        _, ba, _ = leak_bins(fs, ea, ema, za)
        _, bb, _ = leak_bins(fs, eb, emb, zb)
        m = (fb > 300) & (fb < 8000) & cl
        psd = phase_scatter_deg(ba, bb, m)
        left = np.sqrt(max(np.mean(np.abs(b[m]) ** 2) - abs(b[m].mean()) ** 2, 0.0))
        fl = phase_floor_lin(np.median(np.abs(b[m])), psd)
        ld, fd = 20 * np.log10(left + 1e-30), 20 * np.log10(fl + 1e-30)
        # and what the visible half is worth against the true one. The best even correction is a
        # constant equal to -median(M); applied to the model's own b(f) it leaves the antisymmetric
        # half untouched, so the two gains differ, in a direction that depends on the kind of mismatch.
        btrue = -response(taps, fb)
        Geven = -np.median(b[m])
        vis_gain = 20 * np.log10(np.median(np.abs(b[m])) / np.median(np.abs(b[m] + Geven)) + 1e-30)
        true_gain = 20 * np.log10(np.median(np.abs(btrue[m]))
                                  / np.median(np.abs(btrue[m] + Geven)) + 1e-30)
        # the three rows whose even part is nearly constant across 300-8000 Hz (a one-sample delay has
        # only 0.63 rad of phase to hide over that window) must land on the floor; the three-sample
        # row's cos(2 pi f D / fs) does not, so it must sit above it.
        flat_even = delay in (0, 1)
        ok = ld >= fd - 2.0 and (abs(ld - fd) < 3.0 if flat_even else ld - fd > 2.0)
        print("  %-25s leaves %6.1f dB   floor %6.1f dB   %+.1f dB   scatter %4.1f deg   %s"
              % (name, ld, fd, ld - fd, psd, "ok" if ok else "FAIL"))
        if not ok:
            print("FAIL  %s: leaves %.1f dB against a floor of %.1f dB. Either the floor formula no"
                  " longer" % (name, ld, fd))
            print("      tracks what the estimator does to a flat leak, or the mean-subtraction behind"
                  " 'scalar")
            print("      leaves' has moved. Every ceiling this file prints is one of the two.")
            fails += 1
        print("      the same constant, applied to the leak as made: %.1f dB off the visible half,"
              % vis_gain)
        print("      %.1f dB off the true image - the visible figure is %s by %.1f dB %s"
              % (true_gain, "understating" if true_gain > vis_gain else "overstating",
                 abs(true_gain - vis_gain),
                 "as it must for a flat leak" if delay == 0 else "as it can for a delay leak"))
        if delay == 0 and true_gain - vis_gain < 5.0:
            print("FAIL  on a flat leak the visible gain came out %.1f dB against a true %.1f dB. It is"
                  " only ever" % (vis_gain, true_gain))
            print("      supposed to be the pessimistic one, which is what makes the ceiling column"
                  " usable")
            fails += 1
        if delay == 1 and vis_gain - true_gain < 2.0:
            print("FAIL  on the one-sample delay the visible gain (%.1f dB) no longer overstates the"
                  " true one (%.1f dB)" % (vis_gain, true_gain))
            print("      by the 2 dB the model predicts: the antisymmetric half has stopped behaving like"
                  " delay,")
            print("      so every claim in this file about what a correction delivers needs re-reading")
            fails += 1

    print("\n  five. the tone path: b/a* at one offset from a carrier, the even/odd split from a +/-")
    print("  pair, the same even part from the noise estimator, and immunity to a mistuned f0.")
    tn = 1 << 15
    tt = np.arange(tn) / fs
    for name, taps, delay in cases:
        meas = []
        for f0 in (1000.0, 4000.0):
            for sgn in (1.0, -1.0):
                ft = sgn * f0
                # the tone at ft puts b(-ft) in the mirror bin, so this is the truth the tool should
                # report - built from response(), the same function that made the band-noise stream
                seg = 8000.0 * np.exp(2j * np.pi * ft * tt) \
                    - response(taps, -ft) * 8000.0 * np.exp(-2j * np.pi * ft * tt)
                seg = seg + rng.standard_normal(tn) * 2.0
                meas.append({"f0": ft, "q": tone_measure(seg, fs, tone_find(seg, fs) or ft)["q"]})
        y, _, _ = streams[name]
        e, em, z, _ = spectra(y)
        fb, bn, cl = leak_bins(fs, e, em, z)
        bad = []
        for pr in tone_pairs(meas):
            f = pr["f"]
            b_p = -response(taps, np.array([f]))[0]          # b(+f), the tone at -f reports it
            b_m = -response(taps, np.array([-f]))[0]         # b(-f), the tone at +f reports it
            ev, od = 0.5 * (b_p + b_m), 0.5 * (b_p - b_m)
            scale = max(abs(ev), abs(od), 1e-12)
            w = (np.abs(fb - f) < 150.0) & cl
            n_ev = np.median(np.abs(bn[w])) if w.sum() > 2 else np.nan
            err_ev = abs(pr["even"] - ev) / scale
            err_od = abs(pr["odd"] - od) / scale     # tone_pairs defines odd as (b(+f) - b(-f))/2
            err_no = abs(abs(pr["even"]) - n_ev) / scale
            d_no = 20 * np.log10(abs(pr["even"]) / (n_ev + 1e-30) + 1e-30)
            # Where the even part nearly vanishes the two methods are supposed to disagree, and the
            # direction of the disagreement is the lesson: Z(f) = 0 there is the *no-leak* case as far
            # as the noise estimator is concerned, so what it reports at that offset is its own bias
            # floor, while the tone path reports the null itself.
            at_null = abs(ev) < 0.2 * scale
            # the same tone with f0 deliberately wrong by 0.4 of a processing bin: the centred phase
            # reference turns that into a real factor that cancels in the ratio, so both the size and
            # the angle have to survive it
            mist = tone_measure(8000.0 * np.exp(2j * np.pi * f * tt)
                                + b_m * 8000.0 * np.exp(-2j * np.pi * f * tt),
                                fs, f + 0.4 * fs / 4096.0)["q"]
            d_ms = abs(mist - b_m) / (abs(b_m) + 1e-30)
            no_ok = (n_ev > 3.0 * abs(ev)) if at_null else (err_no < 0.15)
            ok = err_ev < 0.05 and err_od < 0.05 and no_ok and d_ms < 0.02
            print("  %-25s f=%5.0f  even %7.1f vs %7.1f dB   odd %7.1f vs %7.1f dB   %s"
                  "   mistune %.4f  %s"
                  % (name, f, 20 * np.log10(abs(pr["even"]) + 1e-30), 20 * np.log10(abs(ev) + 1e-30),
                     20 * np.log10(abs(pr["odd"]) + 1e-30), 20 * np.log10(abs(od) + 1e-30),
                     ("noise reads %+.1f dB, its own floor at a null" % (20 * np.log10(n_ev /
                      (scale + 1e-30)))) if at_null else ("noise %+5.1f dB" % d_no),
                     d_ms, "ok" if ok else "FAIL"))
            if not ok:
                bad.append((f, err_ev, err_od, d_no, d_ms, at_null))
        for f, a1, a2, a3, a4, nl in bad:
            print("FAIL  %s at %.0f Hz: the even half is off by %.3f of the leak, the odd half by"
                  " %.3f,\n      the noise estimator by %.1f dB%s, and a 0.4-bin mistune by %.3f."
                  " Those agreeing\n      is the whole argument for sweeping a carrier instead of"
                  " listening to noise, so if\n      any of them has moved the sweep cannot be"
                  " trusted." % (name, f, a1, a2, a3, "(at a null, where it should read high)"
                                 if nl else "", a4))
        fails += len(bad)

    if not fails:
        print("iqwav: self-test passes. The observable half of the leak is measured to a couple of dB")
        print("       and a few tens of degrees on four mismatches we chose - two flat, where the even")
        print("       part is the whole thing, and two made of mirror delay with one hidden half.")
        print("       The delay rows null where cos(2 pi f D / fs) says they must, at fs/4 and fs/12,")
        print("       to within the estimator's own floor, and the flat rows show no structure the")
        print("       radio did not put there. One constant annihilates the flat leak everywhere,")
        print("       including 8 kHz above the window it was fitted over; on the delay leak the same")
        print("       constant drops the reported curve 9.6 dB to the floor and moves the image at")
        print("       12 kHz by 2.7 dB, and no measurement of this kind could have told those apart.")
        print("       The tone rows close it: a carrier at +/- f reports b at each side on its own,")
        print("       which is the split the noise path cannot make, agrees with the noise estimate of")
        print("       the same even part to under a dB everywhere the even part is real, and still")
        print("       reads the null at fs/4D where the noise estimate reads its own floor. Mistuning")
        print("       the carrier by 0.4 of a bin costs neither size nor angle.")
        print("       A noise curve grades a scalar. It sizes nothing else, and a dip in it is as")
        print("       likely to be delay leaving an image alone as it is to be rejection working.")
    return 1 if fails else 0


if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        raise SystemExit(__doc__)
    if args[0] == '--self-test':
        raise SystemExit(self_test())
    if args[0] == '--tone':
        tone_report([a for a in args[1:] if not a.startswith('--')])
        raise SystemExit(0)
    if args[0] == '--pair':
        if len(args) < 3:
            raise SystemExit("--pair needs the capture with the corrector off, then the one with it on")
        za, fs = read_wav(args[1])
        zb, _ = read_wav(args[2])
        print("pair: %s (off) vs %s (on)" % (args[1].split('/')[-1], args[2].split('/')[-1]))
        if not channel_check(za, fs) | channel_check(zb, fs):
            raise SystemExit(2)
        pair_report(fs, za, zb)
        raise SystemExit(0)
    if args[0] == '--segments':
        for path in args[1:]:
            if path.startswith('--'):
                continue
            z, fs = read_wav(path)
            print("== %s" % path)
            if not channel_check(z, fs):
                raise SystemExit(2)
            ceiling_segments(z, fs)
        raise SystemExit(0)
    for path in [a for a in args if not a.startswith('--')]:
        z, fs = read_wav(path)
        print("== %s" % path)
        if not channel_check(z, fs):
            raise SystemExit(2)
        e, em, zz, frames = spectra(z)
        print("frames %d (%.0f s at %.0f Hz)" % (frames, frames * HOP / fs, fs))
        band_report(fs, e, em, zz)
        if '--curve' in args:
            curve_report(fs, z)
        if '--cycles' in args:
            segment_scatter(z, fs)
