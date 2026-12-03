# Building

Open Watcom C 2.0 (`wcc386`, `wasm`, `wlink`). Nothing from the IBM DDK is needed.

## Linux (cross build)

```sh
export WATCOM=/path/to/open-watcom-2
export PATH=$WATCOM/binl64:$WATCOM/binl:$PATH
export INCLUDE=
make -C src
```

The result is `src/ATH9K.OS2` (a 32-bit OS/2 LX `PHYSDEVICE` with a small 16-bit resident part) and the
link map `src/ATH9K.map`. `make -C src clean` removes `obj/` and the outputs. `tools/env.sh` sets the
variables for a toolchain in `/home/user/tools/ow2`; adjust it for yours.

## OS/2 / ArcaOS

Open Watcom 2.0 `binp` on the `PATH`, `WATCOM` set; in `src` run `build.cmd`.

## Source layout and flags

| Directory | What | Compiled with |
|---|---|---|
| `src/os2` | OS/2 framework: device headers, strategy, INIT, PCI, DMA memory, NDIS 2.0.1, GenMAC, status/debug device, thunks and runtime (`rt32.asm`) | `-wx -i=os2 -i=ath` |
| `src/ath` | driver core and station (`main.c`, `recv.c`, `xmit.c`, `sta.c`), C runtime for the HAL (`rt.c`) | HAL flags |
| `src/hal` | Linux ath9k/ath hardware layer, specialised for AR9565 | HAL flags |
| `src/compat` | `compat.h` (forced into every HAL-side file) and empty stand-ins for Linux headers | |

Common: `wcc386 -bt=os2v2 -5r -omlinear -s -ze -zl -zq -zdp -zff -zgf -mf -zp1 -j -nt=CODE32`.
HAL flags add: `-za99 -fi=compat/compat.h -i=compat -i=hal -i=ath -i=os2 -i=$WATCOM/h -w3` with warnings
303/202/201/111 disabled (constant conditions from the folded chip checks, unused statics and parameters).
`wasm -5p -bt=os2 -zq -i=os2` for the assembler files.

* **Layout (`os2/segments.inc`, `ath9k.lnk`):** object 1 `DATA16` (device headers `ATHHLP$` -> `WRND32$`
  at offset 0, NDIS tables), object 2 `CODE16` (16-bit stubs and thunks), object 3 `CODE32` and object 4
  `DATA32`/`BSS` (all 32-bit code and data, locked with `KernVMLock` at INIT).
  `startup16.obj` must be linked first and `end16.obj` last.
* **No C library:** `option nodefaultlibs`. `ath/rt.c` supplies `memcpy`, `memset`, `memmove`, `memcmp`,
  `strlen`, a small `snprintf`, `sort`, four 2 KB temporary allocations (`kzalloc`/`kfree`), delays and time;
  `os2/rt32.asm` the 64-bit shift helpers `__U8LS`, `__U8RS`, `__I8RS` that `wcc386` calls. Avoid 64-bit
  multiply/divide (no `__U8M`/`__U8D`).
* **Chip specialisation:** `hal/reg.h` folds every `AR_SREV_*` check to the AR9565 answer, so the compiler
  drops the code for other chips; `hal/ar9003_hw.c` selects only the AR9565 1.0/1.1 initvals.
  `ath/main.c` refuses a chip whose MAC version is not AR9565.
* **Stacks:** the largest stack frame in the HAL is about 250 bytes (big calibration tables are static).
  Keep it that way: OS/2 ring-0 stacks are small.
