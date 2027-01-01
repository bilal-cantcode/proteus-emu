# Cross-build the headless VST2 host as a 32-bit Windows binary.
# Proteus VX is a 32-bit x86 plugin, so the host must be 32-bit too: a 64-bit
# process cannot load a 32-bit DLL.
CC      := i686-w64-mingw32-gcc
CFLAGS  := -O2 -Wall -Wextra -std=gnu99
# user32/gdi32: the scripted editor mode captures its own window and posts its own
# input, so it needs the windowing and drawing libraries the headless path never did.
LDFLAGS := -lole32 -lwinmm -luser32 -lgdi32 -static-libgcc

all: vsthost.exe refplug.dll winctl.exe

vsthost.exe: vsthost.c vst2_abi.h
	$(CC) $(CFLAGS) -o $@ vsthost.c $(LDFLAGS)

# Drives any window in the wine prefix from a SECOND process, so the app under test
# needs no scripting support of its own. comctl32: the cross-process tree/list readers.
winctl.exe: winctl.c
	$(CC) $(CFLAGS) -o $@ winctl.c -luser32 -lgdi32 -lcomctl32 -static-libgcc

# A reference plugin whose filter coefficients are known, used to prove the rig.
refplug.dll: refplug.c vst2_abi.h
	$(CC) $(CFLAGS) -shared -o $@ refplug.c -lm -Wl,--add-stdcall-alias

clean:
	rm -f vsthost.exe refplug.dll winctl.exe
.PHONY: all clean
