#!/bin/sh
# Warn when the slack between the RX and RW LOAD segments of the linked ELF is
# close to what vita-elf-create needs for its SCE data (~4.6 KB). See
# loader/sce_pad.c and tools/ci_build.sh. Usage: check_sce_gap.sh <readelf> <elf>
gap=$("$1" -lW "$2" | awk 'BEGIN{n=0} $1=="LOAD"{v[n]=strtonum($3); f[n]=strtonum($5); n++}
      END{if (n>=2) print v[1]-(v[0]+f[0]); else print -1}')
if [ "$gap" -lt 0 ]; then echo "check_sce_gap: could not read LOAD segments"; exit 0; fi
if [ "$gap" -lt 8192 ]; then
  pad=$(( (gap + 256 + 3) / 4 * 4 ))
  echo "check_sce_gap: WARNING only $gap bytes between segments (vita-elf-create needs ~4700)."
  echo "check_sce_gap: pad as tools/ci_build.sh does: cmake -S . -B build -DKOTOR_SCE_PAD=$pad"
else
  echo "check_sce_gap: $gap bytes of room for SCE data"
fi
