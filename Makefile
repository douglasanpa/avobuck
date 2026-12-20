# avobuck — native KVM client for legacy Avocent DSR appliances.
# "Your Avocent, now worth a buck."
#
# Targets:
#   make            # Linux GTK4 client  -> ./avobuck
#   make windows    # Windows client     -> ./avobuck.exe   (MinGW-w64 cross-compile)
#   make clean
#
# NOTE ON OPENSSL: these appliances negotiate legacy ciphers (RC4-MD5 / DES). You
# must build/link against an OpenSSL that still provides them — either OpenSSL 1.0.2,
# or OpenSSL 3 with the legacy provider enabled. Override OPENSSL_PKG / the *_PREFIX
# variables below to point at that build if it is not your system default.

CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -std=c++17

# ---- Linux (GTK4) --------------------------------------------------------
LINUX_PKGS ?= gtk4 libcurl libxml-2.0 openssl

avobuck: desktop.cpp gtk-view.inc $(wildcard *.hpp)
	$(CXX) $(CXXFLAGS) -pthread desktop.cpp -o $@ \
	  $(shell pkg-config --cflags --libs $(LINUX_PKGS)) -ldl

# ---- Windows (cross-compile, fully static) -------------------------------
# Requires x86_64-w64-mingw32-g++ plus static builds of:
#   * libcurl  (configured --with-schannel, so no OpenSSL runtime dependency)
#   * libxml2
#   * OpenSSL 1.0.2 (for RC4/DES)
# Point these prefixes at your static dependency tree, then: make windows
WINCXX     ?= x86_64-w64-mingw32-g++
CURL_PREFIX  ?= /usr/x86_64-w64-mingw32
OSSL_PREFIX  ?= /usr/x86_64-w64-mingw32
XML2_LIB     ?= $(CURL_PREFIX)/lib/libxml2.a

windows: avobuck.exe
avobuck.exe: avobuck-win.cpp win-view.inc avobuck-win.rc avobuck-win.manifest $(wildcard *.hpp)
	$(WINCXX) avobuck-win.rc avobuck-win.res.o --output-format=coff 2>/dev/null || \
	  x86_64-w64-mingw32-windres avobuck-win.rc avobuck-win.res.o
	$(WINCXX) -O2 -std=c++17 -D_WIN32_WINNT=0x0601 -DWINVER=0x0601 \
	  -DCURL_STATICLIB -DLIBXML_STATIC -DUNICODE -D_UNICODE -static -s -mwindows \
	  -I$(CURL_PREFIX)/include -I$(OSSL_PREFIX)/include \
	  avobuck-win.cpp avobuck-win.res.o \
	  -L$(CURL_PREFIX)/lib -L$(OSSL_PREFIX)/lib \
	  -lcurl $(XML2_LIB) -lssl -lcrypto \
	  -lsecur32 -lcrypt32 -lws2_32 -lgdi32 -liphlpapi -lbcrypt -lcomctl32 -lcomdlg32 \
	  -o $@

clean:
	rm -f avobuck avobuck.exe *.o *.res.o

.PHONY: windows clean
