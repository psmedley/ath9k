# SPDX-License-Identifier: GPL-2.0-only
# ATH9K.OS2: mixed 16/32-bit LX PHYSDEVICE build with Open Watcom 2.0 (wcc386, wasm, wlink).
# Cross build on Linux (binl64 on PATH, WATCOM set):  make
# Native build on OS/2 / ArcaOS:  build.cmd
COMMON = -bt=os2v2 -5r -omlinear -s -ze -zl -zq -zdp -zff -zgf -mf -zp1 -j -nt=CODE32
CFLAGS = $(COMMON) -wx -i=os2 -i=ath
# The Linux hardware layer (src/hal) and the driver files that use it: C99, Linux compat header
# forced in; warnings for constant conditions (the chip checks fold to AR9565) and unused
# statics/parameters are off.
HFLAGS = $(COMMON) -w3 -wcd=303 -wcd=202 -wcd=201 -wcd=111 -za99 -fi=compat/compat.h \
         -i=compat -i=hal -i=ath -i=os2 -i=$(WATCOM)/h
AFLAGS = -5p -bt=os2 -zq -i=os2

ASM    = startup16 ndis16 rt32 end16
OS2C   = strat pci mem ndis genmac dbg
ATHC   = rt main recv xmit sta
HALC   = ani ar9003_calib ar9003_eeprom ar9003_hw ar9003_mac ar9003_phy ar9003_rtt \
         ath_hw ath_key calib eeprom hw mac regd_os2
HDRS   = os2/kee.h os2/os2dd.h os2/ndis.h ath/drv.h

OBJS   = $(addprefix obj/,$(addsuffix .obj,$(ASM) $(OS2C) $(ATHC) $(HALC)))

ATH9K.OS2: obj $(OBJS) ath9k.lnk
	wlink @ath9k.lnk

obj:
	mkdir -p obj

obj/%.obj: os2/%.asm os2/segments.inc
	wasm $(AFLAGS) -fo=$@ $<

obj/%.obj: os2/%.c $(HDRS)
	wcc386 $(CFLAGS) -fo=$@ $<

obj/%.obj: ath/%.c $(HDRS) ath/athp.h compat/compat.h
	wcc386 $(HFLAGS) -fo=$@ $<

obj/%.obj: hal/%.c compat/compat.h
	wcc386 $(HFLAGS) -fo=$@ $<

clean:
	rm -rf obj ATH9K.OS2 ATH9K.map

.PHONY: clean
