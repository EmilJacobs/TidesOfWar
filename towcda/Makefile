# towcda.dll: MCI "cdaudio" driver for Tides of War under Wine (32-bit Windows DLL).
CC ?= i686-w64-mingw32-gcc
ifeq ($(origin CC),default)
CC = i686-w64-mingw32-gcc
endif
CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -Wno-format-truncation -Wno-cast-function-type

towcda.dll: towcda.c towcda.def
	$(CC) $(CFLAGS) -shared -static-libgcc -o $@ towcda.c towcda.def -Wl,--kill-at -Wl,--enable-stdcall-fixup -lwinmm

clean:
	rm -f towcda.dll

.PHONY: clean
