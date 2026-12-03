@echo off
rem SPDX-License-Identifier: GPL-2.0-only
rem Build mixed 16/32-bit ATH9K.OS2 on OS/2 / ArcaOS with Open Watcom 2.0 (wcc386, wasm, wlink).
rem usage: build    (run in ath9k\src; objects go to obj\, the driver to ATH9K.OS2)
if "%WATCOM%"=="" set WATCOM=u:\WATCOM
set PATH=%WATCOM%\binp;%PATH%
set beginlibpath=%WATCOM%\binp\dll
set INCLUDE=
set CC=-bt=os2v2 -5r -omlinear -s -ze -zl -zq -zdp -zff -zgf -mf -zp1 -j -nt=CODE32
set HF=-w3 -wcd=303 -wcd=202 -wcd=201 -wcd=111 -za99 -fi=compat\compat.h -i=compat -i=hal -i=ath -i=os2 -i=%WATCOM%\h
if not exist obj mkdir obj
for %%f in (startup16 ndis16 rt32 end16) do wasm -5p -bt=os2 -zq -i=os2 -fo=obj\%%f.obj os2\%%f.asm
for %%f in (strat pci mem ndis genmac dbg) do wcc386 %CC% -wx -i=os2 -i=ath -fo=obj\%%f.obj os2\%%f.c
for %%f in (rt main recv xmit sta) do wcc386 %CC% %HF% -fo=obj\%%f.obj ath\%%f.c
for %%f in (ani ar9003_calib ar9003_eeprom ar9003_hw ar9003_mac ar9003_phy ar9003_rtt ath_hw ath_key calib eeprom hw mac regd_os2) do wcc386 %CC% %HF% -fo=obj\%%f.obj hal\%%f.c
wlink @ath9k.lnk
