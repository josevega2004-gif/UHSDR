# Firmware binaries

Built from branch `deepai-code/optimize-audio-spectrum-dsp` at commit `a27da9af`
(DSP work: WOLA filter, CCM placement, spectrum instrumentation, and the bench
harness fixes - see `mchf-eclipse/support/digi/README.md`), with
arm-none-eabi-gcc 14.2.1, target STM32F407 (F4, 1024 K flash).

| file | build | text | sha256 |
|---|---|---|---|
| `fw-mchf.bin` / `.dfu` | standard mcHF (default `CONFIGFLAGS`) | 382,753 | `7b4179472ad69de25a7a24354443717e4d78ba86d199f45ee22b007dd53f781f` (.bin), `d05a87841126cf16aa3380a42d74e60cac7383920bca2bb45fd638c842661b11` (.dfu) |
| `fw-mchf-r928-plus.bin` / `.dfu` | RS-928 Plus: Si5351A-only LO (`-DR928_PLUS`) | 382,817 | `fd86d55ec5bade9fd0a345c73b0e62f817fb33d46645e13d3032850b5ab5b20c` (.bin), `2b7b83a1b8183ff8601cc4f3bb39c9d57670a92742f4f172bc4b34d7739d0023` (.dfu) |

`.dfu` is the package for SD-card / DFU-mode flashing; `.bin` is the raw image.

The two builds differ only in the Si5351A LO clocking (`osc_si5351a.c`): the
RS-928 Plus variant keeps the output at 4x and selects the phase-shifted
CLK0/CLK1 path above the phase-90 limit, because that radio uses the Si5351A
as its only LO. The receive filter and DSP are identical. **Do not flash the
variant onto a standard mcHF** - its LO clocking would be wrong.

Rebuilding:

    # standard
    make -C mchf-eclipse firmware
    # RS-928 Plus variant (the build system does not track flag changes:
    # delete drivers/ui/oscillator/osc_si5351a.o first, the only file the
    # flag touches, or make clean)
    rm mchf-eclipse/drivers/ui/oscillator/osc_si5351a.o
    make -C mchf-eclipse firmware CONFIGFLAGS="-DUI_BRD_MCHF -DRF_BRD_MCHF -DR928_PLUS"

These files are committed deliberately (the build tree gitignores `fw-*`);
rebuilds land in `mchf-eclipse/` and will not touch this directory.