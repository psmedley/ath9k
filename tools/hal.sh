# compile one hal file: tools/hal.sh name
cd /home/user/ath9k/src && . ../tools/env.sh
wcc386 -bt=os2v2 -5r -omlinear -s -w3 -wcd=303 -wcd=202 -wcd=201 -wcd=111 -ze -zl -zq -zdp -zff -zgf -mf -zp1 -j -za99 -nt=CODE32 -fi=compat/compat.h -i=compat -i=hal -i=$WATCOM/h -fo=obj/$1.obj hal/$1.c
