# SPDX-License-Identifier: GPL-2.0
GCOV_PROFILE	:= n
PGO_PROFILE	:= n

ccflags-y += -I$(shell $(CC) -print-file-name=include 2>/dev/null)

obj-y	+= fs.o instrument.o
