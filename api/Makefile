CC ?= cc
CXX ?= c++
PKG_CONFIG ?= pkg-config
MULTIARCH ?= $(shell $(CC) -dumpmachine)
LIBDIR ?= /usr/lib/$(MULTIARCH)
CPPFLAGS += -I. $(shell $(PKG_CONFIG) --cflags gstreamer-1.0 gstreamer-app-1.0)
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -fPIC
LDLIBS += $(shell $(PKG_CONFIG) --libs gstreamer-1.0 gstreamer-app-1.0)

all: generated/librkrobot-camera-api.so.3.0.0 generated/rkrobot-camera-api.pc

HEADERS = frame-meta.h source-interface.h sensor-frame.h video-layout.h
SOURCES = frame-meta.c source-interface.c sensor-frame.c

generated/librkrobot-camera-api.so.3.0.0: $(SOURCES) $(HEADERS)
	mkdir -p generated
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -shared -Wl,-soname,librkrobot-camera-api.so.3 \
	  $(SOURCES) $(LDLIBS) -o $@
	ln -sf librkrobot-camera-api.so.3.0.0 generated/librkrobot-camera-api.so.3
	ln -sf librkrobot-camera-api.so.3 generated/librkrobot-camera-api.so

generated/rkrobot-camera-api.pc: rkrobot-camera-api.pc.in $(HEADERS)
	mkdir -p generated/include/rkrobot
	cp $(HEADERS) generated/include/rkrobot/
	sed -e 's|^prefix=/usr|prefix=$(CURDIR)/generated|' -e 's|@LIBDIR@|$(CURDIR)/generated|' $< > $@

test-sensor-frame: tests/test-sensor-frame.c all
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -Lgenerated -lrkrobot-camera-api $(LDLIBS) -o $@
test-unixfd-frame: tests/test-unixfd-frame.c all
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -Lgenerated -lrkrobot-camera-api $(LDLIBS) $(shell $(PKG_CONFIG) --cflags --libs gstreamer-video-1.0 gstreamer-allocators-1.0) -o $@
test-receive-example: examples/receive.cpp all
	$(CXX) $(CPPFLAGS) -Igenerated/include $(CXXFLAGS) -std=c++17 -Wall -Wextra -Werror $(LDFLAGS) $< -Lgenerated -lrkrobot-camera-api $(shell $(PKG_CONFIG) --libs gstreamer-app-1.0 gstreamer-video-1.0 gstreamer-allocators-1.0) $(LDLIBS) -o $@
TESTS = test-sensor-frame test-unixfd-frame
tests: $(TESTS)

check: tests test-receive-example
	LD_LIBRARY_PATH=$(CURDIR)/generated:$${LD_LIBRARY_PATH:-} ./test-sensor-frame
	LD_LIBRARY_PATH=$(CURDIR)/generated:$${LD_LIBRARY_PATH:-} ./test-unixfd-frame
	LD_LIBRARY_PATH=$(CURDIR)/generated:$${LD_LIBRARY_PATH:-} ./test-unixfd-frame --example ./test-receive-example

install: all
	install -d $(DESTDIR)$(LIBDIR)/pkgconfig $(DESTDIR)/usr/include/rkrobot \
	  $(DESTDIR)/usr/share/doc/rkrobot-camera-api/examples
	install -m 0644 generated/librkrobot-camera-api.so.3.0.0 $(DESTDIR)$(LIBDIR)/
	ln -sf librkrobot-camera-api.so.3.0.0 $(DESTDIR)$(LIBDIR)/librkrobot-camera-api.so.3
	ln -sf librkrobot-camera-api.so.3 $(DESTDIR)$(LIBDIR)/librkrobot-camera-api.so
	install -m 0644 $(HEADERS) $(DESTDIR)/usr/include/rkrobot/
	install -m 0644 README.md $(DESTDIR)/usr/share/doc/rkrobot-camera-api/
	install -m 0644 examples/receive.cpp $(DESTDIR)/usr/share/doc/rkrobot-camera-api/examples/
	sed 's|@LIBDIR@|$(LIBDIR)|g' rkrobot-camera-api.pc.in > $(DESTDIR)$(LIBDIR)/pkgconfig/rkrobot-camera-api.pc

.PHONY: all tests install check
