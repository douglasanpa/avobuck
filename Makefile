# avobuck — native KVM client for legacy Avocent DSR appliances.
# "Your Avocent, now worth a buck."
#
#   make                       # Linux GTK4 client   -> ./avobuck
#   make windows               # Windows client      -> ./avobuck.exe
#   make clean
#
# These appliances need legacy RC4-MD5 / DES TLS, which modern OpenSSL hides.

CXX      ?= g++
CXXFLAGS ?= -O2 -Wall -std=c++17

# ---- OpenSSL selection (Linux) -------------------------------------------
# RELAY_SSL=system (default): link system OpenSSL via pkg-config. On OpenSSL 3
#   you must enable the legacy provider at runtime for RC4/DES to resolve.
# RELAY_SSL=legacy: statically link a private OpenSSL 1.0.2 that still ships
#   RC4/DES, baking SSL into the binary (like the Windows build) so the client
#   needs no system OpenSSL at all. Point LEGACY_SSL at that install's prefix.
RELAY_SSL  ?= system
LEGACY_SSL ?= /opt/openssl-1.0.2
ifeq ($(RELAY_SSL),legacy)
  SSL_CFLAGS = -I$(LEGACY_SSL)/include
  SSL_LIBS   = -Wl,--exclude-libs,ALL $(LEGACY_SSL)/lib/libssl.a $(LEGACY_SSL)/lib/libcrypto.a -ldl
else
  SSL_CFLAGS = $(shell pkg-config --cflags openssl)
  SSL_LIBS   = $(shell pkg-config --libs openssl)
endif

GTK_PKGS ?= gtk4 libcurl libxml-2.0

avobuck: desktop.cpp gtk-view.inc $(wildcard *.hpp)
	$(CXX) $(CXXFLAGS) -pthread $(SSL_CFLAGS) desktop.cpp -o $@ \
	  $(shell pkg-config --cflags --libs $(GTK_PKGS)) $(SSL_LIBS)

# ---- Windows (fully static, MinGW-w64) -----------------------------------
# curl built --with-schannel (Windows-native TLS; no OpenSSL dependency for the
# web/8030 HTTPS), a static OpenSSL 1.0.2 for the KVM TLS (RC4), static libxml2.
# Everything links into one .exe, so the RC4 OpenSSL never lands on any system.
WIN_CXX  ?= x86_64-w64-mingw32-g++
WIN_RC   ?= x86_64-w64-mingw32-windres
WIN_CURL ?= /usr/x86_64-w64-mingw32
WIN_SSL  ?= /usr/x86_64-w64-mingw32
WIN_XML  ?= /usr/x86_64-w64-mingw32

windows: avobuck.exe
avobuck.exe: avobuck-win.cpp win-view.inc avobuck-win.rc avobuck-win.manifest $(wildcard *.hpp)
	$(WIN_RC) avobuck-win.rc resources.o
	$(WIN_CXX) -O2 -std=c++17 -D_WIN32_WINNT=0x0601 -DWINVER=0x0601 \
	  -DCURL_STATICLIB -DLIBXML_STATIC -DUNICODE -D_UNICODE -static -s -mwindows \
	  -I$(WIN_CURL)/include -I$(WIN_SSL)/include -I$(WIN_XML)/include/libxml2 \
	  avobuck-win.cpp resources.o \
	  -L$(WIN_CURL)/lib -L$(WIN_SSL)/lib \
	  -lcurl $(WIN_XML)/lib/libxml2.a -lssl -lcrypto \
	  -lsecur32 -lcrypt32 -lws2_32 -lgdi32 -liphlpapi -lbcrypt -lcomctl32 -lcomdlg32 \
	  -o $@

clean:
	rm -f avobuck avobuck.exe resources.o

.PHONY: windows clean
