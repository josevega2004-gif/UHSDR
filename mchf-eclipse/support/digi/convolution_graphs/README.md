# The convolution filter graphs

These are the scripts behind the convolution figures.  The four current stock-vs-convolution
PNGs in `generated/` are committed; they regenerate from the tree in about a minute.  A graph that
cannot be re-run against the code it describes is decoration.

## Current stock-vs-convolution figures

`plot_current.py` takes three CSVs: the committed 256/8 geometry, and the same-1024-tap 128/16 and
64/32 geometries.  It draws the stock Hilbert/FIR pair as the baseline in every panel.

```sh
sh build.sh /path/to/mchf-eclipse /tmp/conv256.csv
sh build.sh /path/to/mchf-eclipse /tmp/conv128x16.csv \
  -DFFT_CONVOLUTION_SIZE=128 -DCONVOLUTION_MAX_NO_OF_BLOCKS=16
sh build.sh /path/to/mchf-eclipse /tmp/conv64x32.csv \
  -DFFT_CONVOLUTION_SIZE=64 -DCONVOLUTION_MAX_NO_OF_BLOCKS=32
python3 plot_current.py generated /tmp/conv256.csv /tmp/conv128x16.csv /tmp/conv64x32.csv
```

Run these from this directory.  The 128/16 and 64/32 rows are geometry comparisons against the same
1024-tap filter; they are not the release configurations.  Those are 256/8 and 128/8.

## Older graph scripts

The commands below describe the earlier experiments; the current reproducible set is above.

```sh
sh build.sh /path/to/mchf-eclipse /tmp/compare.csv                     # sections 1-6
sh build.sh /path/to/mchf-eclipse /tmp/compare64.csv -DFFT_CONVOLUTION_SIZE=64
python3 plot.py /tmp /tmp/compare.csv /tmp/compare128.csv /tmp/compare64.csv   # graphs 1-6
python3 plot8.py /tmp                                                 # graph 8, minimum phase
python3 alternative_designs.py /tmp                                   # graph 7, candidate designs
sh build-sweep.sh /path/to/mchf-eclipse /tmp/pathsweep.csv            # every path, CSV
sh build-sweep.sh /path/to/mchf-eclipse /tmp/pathsweep-chain.csv --chain  # + IIR/AGC
sh build-sweep.sh /path/to/mchf-eclipse /tmp/pathsweep-levels.csv --chain-levels  # AGC level sweep
sh build-sweep.sh /path/to/mchf-eclipse /tmp/pathsweep-blocker.csv --chain-blocker  # mirror blocker + AGC
sh check-chain-levels.sh /path/to/mchf-eclipse                        # the level sweep, asserted
sh check-chain-blocker.sh /path/to/mchf-eclipse                       # the blocker sweep, asserted
```

`path_sweep.c` is the exception to "these are the scripts behind the pictures": it draws nothing. It
sweeps all 63 SSB and CW filter paths - the shape of each against the shape of the pair it would replace,
and the arithmetic bill of each - and prints one CSV row per path. The 63rd is the appended VARA 2750
path (id 87, 0-2900 Hz); the checks below still pin the 62 documented paths, ids 4-65. Those rows are the
table in "Every path, not just the two" in `../README.md`; run it again before quoting that table, because
the numbers there are the filter's and the path table's, not a drawing's.  Rows where the stock table's -6 dB point
is inside the path print `n/c` for the stock shape: the stock side would measure that cutoff rather than
the path.  The CSV's `stock_edge_db` column carries the measured edge level; these are the two 3.6 kHz rows
and six of the wide rows.  Their cost is still printed and comparable.

The same sweep with `--chain` runs each path through its pre-AGC IIR, the firmware WDSP AGC and the
post-AGC anti-alias IIR, and prints a second CSV with `stock_chain_*`, `conv_chain_*`, `*_top_rel` and
`*_agc_top` columns.  `*_agc_top_weak` is the -20 dB point of the level sweep below, kept in this CSV.  The AGC is the
real `drivers/audio/audio_agc.c`; the excitation is a passband reference plus the path's top edge.  The stock shape columns are `n/c` on the same eight rows.

`--chain-levels` prints that two-tone pass as a table of its own instead: one row per path and level,
`id,name,level_db,level,stock_agc_top,conv_agc_top,stock_deficit,stock_agc_ref`, sweeping 20 dB above
the bench level to 40 dB below it (`A=0.5` to `A=0.0005`) in 2 dB steps.  The weak column is then one
point on a measured grid rather than the only check, and the top of the range reaches the AGC's own
`max_input` so the compression half is covered.  Stock deficits, the set of rows with a positive
deficit and the `n/c` set do not change anywhere in that range; the largest movement of either top is
0.002 dB.  `stock_agc_ref` is the reference tone's absolute level after the AGC, which shows the AGC
compressing over the top 20 dB and running out of gain below its knee.  `check-chain-levels.sh`,
also `make -C ../digi chain-levels-check`, checks the sweep's 0 dB row against `--chain`, requires
`stock_agc_ref` to rise 4-6 dB from 0 to +20 dB, and fails if any top or the deficit moves more than
0.01 dB from nominal, if a level loses a row, if the sweep stops covering the 62 documented paths
(ids 4-65), or if the positive-deficit set stops being the eight n/c rows.

`--chain-blocker` is the operator case the equal two-tone passes cannot show: a strong tone at the
stock filter's worst mirror frequency (the negative frequency whose image response is worst inside the
wanted band) while the wanted reference and top edge sweep station level.  The blocker is fixed at
`A=1.0` (full scale, 26 dB above the bench level); the wanted two-tone runs from `A=0.5` to `A=0.0005`
on the same 31 point grid.  `blocker_hz` is the complex mirror (negative, so the audio image lands at
its absolute value), `blocker_level` is `1.0`, `stock_blocker_db`/`conv_blocker_db` are its levels
after the path filter and the pre-AGC IIR, `stock_agc_top_abs`/`conv_agc_top_abs` are the wanted top's
absolute levels after the AGC, `stock_deficit` is conv minus stock (positive means the stock top is
lower), and `stock_blocker_loss`/`conv_blocker_loss` subtract the same pass with no blocker.  On the
12 kHz paths the stock mirror attenuates the blocker by 66-79 dB, so the wanted top moves by at most
0.05 dB; the wide paths attenuate it by only 16-30 dB, against about 104 dB for the convolution filter,
and the wanted top loses up to 9.1 dB (row 55 at -6 dB station).  The convolution loss stays 0.00 dB.
The +20 dB wanted row is already at the AGC's input ceiling, as in the existing sweep, so the blocking
result lives on the rows below it; the full grid stays in the table for comparison.  Row 47's stock top
is already 85 dB down, so its blocker loss is not meaningful; it is the one row whose tiny residual
moves the other way.  `check-chain-blocker.sh`, also `make -C ../digi chain-blocker-check`, reruns the
table and pins the 62 x 31 grid, each path's mirror frequency, a 0.05 dB ceiling on the 12 kHz loss, at
least 2 dB of loss on every wide row, and row 55's 9.1 dB peak (9.0-9.2 dB).

`--group-delay` prints one row per path, per filter and per audio frequency: each stage's group delay
in ms (the FIR taps, the pre-AGC IIR, the post-AGC anti-alias IIR) and the two constants of the chain,
the block buffering and the interpolator. `--delay-curve` prints one path's magnitude, unwrapped phase
and delay on a 1 Hz grid, which is what an equaliser has to be fitted against rather than against a
reimplementation of the cepstrum - a numpy replica of that conversion disagrees with the radio by a
factor of four.

The delay is read as the derivative of phase between two probes 1 Hz apart, and the sign depends on the
convention each response uses: `conv_cresp()` and `iir_cresp()` evaluate the causal sum with e^{-jwk} so
their delay carries a minus, and `stock_cresp()` builds the baseband response as sum u[k] e^{+jwk} so its
delay carries a plus. Getting that backwards is not subtle and the pair is the check: it is a symmetric
FIR, so it must read flat at half its length, and it measures 8.250 ms - 99 samples of 199 taps at 12 kHz -
on all 63 paths. Linear phase reads 42.62 ms flat, which is (1024-1)/2, and 42.62 plus the 10.7 ms of one
block at 12 kHz reproduces the 52.6 ms the tone-through-the-radio test in `../README.md` measured.

On the 2.7 kHz path at 12 kHz the convolution filter's taps are 0.66 ms at band centre, 1.79 ms
peak-to-peak over 300-2400 Hz, and 22 ms at 50 Hz, which is the filter's own low cut rather than anything
in the band. The 500 Hz CW path is 7.2 ms at the centre, 16.6 ms across its whole 300 Hz band, 7.2 ms if
the outer tenth at each edge is left out. The pair is flat everywhere, so the convolution filter adds
distortion where the radio had none; that is what it pays for the steeper skirt and the -110 dB image floor.

The distortion is a tax on steepness, not on filter length:

| taps | skirt | SSB swing | CW swing | SSB latency | ops/sample |
|---|---|---|---|---|---|
| 256 | 145 Hz | 1.31 ms | 1.40 ms | 4.1 ms | 292 |
| 512 | 72.5 Hz | 1.59 ms | 4.26 ms | 6.8 ms | 324 |
| 1024 | 36.5 Hz | 1.79 ms | 7.19 ms | 12.2 ms | 356 |

`CONVOLUTION_MINPHASE_FLOOR` is overridable so the bench can reach it, and it is a weak lever: swept from
-130 dB to -80 dB the SSB swing goes 1.86 ms to 1.21 ms while 50 dB of image rejection disappears. The
shipped -110 dB is nearly right.

Fitting second-order all-pass sections against the firmware's own delay curve flattens it only gradually,
and the sections have to be constrained to stable poles: with `a1` and `a2` free, the optimiser parks poles
outside the unit circle, whose group delay is negative, and reports impossible numbers. The committed
correct table, over 300-2400 Hz of the 2.7 kHz path, is

| sections | ops/sample | swing | delay added |
|---|---|---|---|
| none | 356 | 1.79 ms | - |
| 1 | 9 | 1.54 ms | 0.35 ms |
| 3 | 27 | 1.03 ms | 1.09 ms |
| 8 | 72 | 0.21 ms | 2.96 ms |

Commit `a40edf7d` quoted 0.36 ms of swing for 0.02 ms of added delay from one section. That fit was
unstable and the number is wrong; this table replaces it. An all-pass can add delay and cannot remove it,
so the fit lifts the fast middle of the band toward the slow edges and the delay belongs in the sentence
next to the swing. The sections cannot be folded into the convolution taps either: a stable FIR with
constant group delay is the linear-phase design, delay and all.

The four figures in the groups.io reply are `group_delay_plots.py`, which reads those CSVs and nothing
else; it fits the equaliser itself, so it needs the same two runs of `--delay-curve` plus the geometry,
phase and floor rows above. Run it from this directory:

```sh
sh build-sweep.sh /path/to/mchf-eclipse /tmp/def_gd.csv --group-delay
sh build-sweep.sh /path/to/mchf-eclipse /tmp/def_curve.csv --delay-curve
python3 group_delay_plots.py /tmp /tmp/figures
```

What the two IIR stages are doing, measured from `--chain` against the plain sweep: the convolution taps
alone are flat to 0.00-0.06 dB of passband ripple, and putting the path's elliptic IIR behind them brings
the median back to 1.00 dB, up to 2.0 dB on the widest paths. The pair alone measures 0.00-1.76 dB. So the
IIR is not tidying up after the pair - it is the ripple, once the FIR is itself the band. It is a
10th-order elliptic lowpass (Fpass 2500 Hz, Astop 60 dB) at the decimated rate, so it shapes the audio band
and anti-aliases for 12 kHz, and the post-AGC one reconstructs after the interpolation; neither is sideband
selection, so neither is replaced. Whether the elliptic still earns its 1 dB and its 4 ms of delay swing on
the CW paths now that the FIR is clean is open, and so is making the phase a per-path argument rather than
a build flag. Nothing in this section has been listened to.

`build.sh` compiles `compare.c` against the same shipped sources the probe uses - `audio_convolution.c`
as text, the host FFT in `../convolution_fft.c`, and `FilterPathInfo[]` cut out of `audio_filter.c` - so
its numbers are the radio's, and it takes the geometry flags (`-DFFT_CONVOLUTION_SIZE=...`) the same way
`make convolution-check EXTRA_DEFS=...` does.

Graph 6's fourth panel is the cost in time rather than in operations: the measured op count times 1.5 cycles
per operation at the F407's 168 MHz, with bars at 1.0 and 2.0 because that factor is a model and not a
measurement of the chip. The radio's own DWT counters (`L`/`P`, and `G` in the measurement build) are the
check on it.

`compare.c` predates the probe's later sections, so it does not cover the two things the probe checks
now and the graphs do not show: DC on the paths whose band reaches zero (probe section 11), and a worker
pass landing inside a filter design (section 12).  Graphs 5 and 6 show linear-phase delays and were
superseded by graph 8 when the taps became minimum phase.
