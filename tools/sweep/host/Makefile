# Cross-build the headless VST2 host as a 32-bit Windows binary.
# Proteus VX is a 32-bit x86 plugin, so the host must be 32-bit too: a 64-bit
# process cannot load a 32-bit DLL.
CC      := i686-w64-mingw32-gcc
CFLAGS  := -O2 -Wall -Wextra -std=gnu99
LDFLAGS := -lole32 -lwinmm -static-libgcc

all: vsthost.exe refplug.dll

vsthost.exe: vsthost.c vst2_abi.h
	$(CC) $(CFLAGS) -o $@ vsthost.c $(LDFLAGS)

# A reference plugin whose filter coefficients are known, used to prove the rig.
refplug.dll: refplug.c vst2_abi.h
	$(CC) $(CFLAGS) -shared -o $@ refplug.c -lm -Wl,--add-stdcall-alias

clean:
	rm -f vsthost.exe refplug.dll
.PHONY: all clean
