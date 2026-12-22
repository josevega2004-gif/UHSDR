# Binaries

Built from this tree at 8e6e900e ("wspra: write down the seam a firmware TX would use, so it is not derived twice"),
with arm-none-eabi-gcc 14.2.1 (Debian 15:14.2.rel1-1), the same
variant matrix the build workflow runs, collected into this directory with the
release job's naming rules (the small and the ili9486 builds keep their variant
in the name; the lapwing image keeps it too, after its own transceiver id).

| file | board | flash |
|---|---|---|
| fw-mchf.* | mcHF F4 | 385,252 B |
| fw-mchf-small.* | mcHF F4, small build | 373,788 B |
| fw-mchf-ili9486-480.* | mcHF F4, 480x320 ILI9486 | 384,148 B |
| fw-mchf-conv-256.* | mcHF F4, convolution RX, minimum phase, FFT 256 | 429,092 B |
| fw-mchf-conv-128.* | mcHF F4, convolution RX, minimum phase, FFT 128 | 388,132 B |
| bl-mchf.* | mcHF F4 bootloader | 30,512 B |
| fw-ovi40.* | OVI40 F7 | 387,952 B |
| bl-ovi40.* | OVI40 F7 bootloader | 30,512 B |
| fw-i40h7.* | OVI40 H7 | 396,276 B |
| bl-i40h7.* | OVI40 H7 bootloader | 37,468 B |
| fw-lapf7-lapwing.* | Lapwing F7 | 387,888 B |

The two `conv` images take USB, LSB and CW with the partitioned convolution
filter instead of the WOLA one, in its minimum-phase design - the low group
delay configuration: about 1 ms in the middle of an SSB filter, 4-7 ms for
the CW ones, more at the band edges. CONVOLUTION_LINEAR_PHASE is deliberately
not defined. Both still have WOLA compiled in, but the radio gives convolution
the modes when both are present (`use_wola = WOLA_USED_FOR && !use_convolution`);
AM, SAM and FM keep the stock chain either way.

- `fw-mchf-conv-256`: default geometry (FFT_CONVOLUTION_SIZE=256). The audio
  waits one block of 10.7 ms; the minimum-phase design transform runs at 4096
  points. CCM is 61.3 of 64 kB with both filters' state in it - the tightest
  image here, measured rather than guessed.
- `fw-mchf-conv-128`: FFT_CONVOLUTION_SIZE=128. The block wait halves to 5.3 ms;
  the response cannot be longer than 8 blocks of 64, so its skirts are wider
  (the design transform runs at 2048 points). Same CCM total - the convolution
  scratch lives in ordinary RAM and shrinks with the geometry.

Which one to flash is a listening decision between those block waits and the
skirt steepness the block count buys; the probe in support/digi measures both,
and convolution_graphs/ draws them.

Flash the matching bootloader and firmware pair; the bootloader first only if
the radio does not have one yet.
