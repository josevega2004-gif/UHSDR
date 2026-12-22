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
| bl-mchf.* | mcHF F4 bootloader | 30,512 B |
| fw-ovi40.* | OVI40 F7 | 387,952 B |
| bl-ovi40.* | OVI40 F7 bootloader | 30,512 B |
| fw-i40h7.* | OVI40 H7 | 396,276 B |
| bl-i40h7.* | OVI40 H7 bootloader | 37,468 B |
| fw-lapf7-lapwing.* | Lapwing F7 | 387,888 B |

Flash the matching bootloader and firmware pair; the bootloader first only if
the radio does not have one yet.
