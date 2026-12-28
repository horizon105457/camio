CXX ?= c++
PKG_CONFIG ?= pkg-config
MULTIARCH ?= $(shell $(CXX) -dumpmachine)
LIBDIR ?= /usr/lib/$(MULTIARCH)
PLATFORMDIR ?= $(LIBDIR)/camio
PKGS = rkrobot-camera-api gio-2.0 gstreamer-video-1.0 gstreamer-allocators-1.0
CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS)) -DCAMERA_PLATFORM_PATH=\"$(PLATFORMDIR)/platform.so\"
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror -fPIC
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -ldl
CORE = controls.cpp devices.cpp platform.cpp
HEADERS = controls.hpp devices.hpp platform.hpp platform.h config.hpp
TESTS = test-controls test-devices test-platform test-source
FIXTURES = libfixture-camera-platform.so libfixture-camera-platform-bad.so
all: libgstrkrobotcsi.so
libgstrkrobotcsi.so: plugin.cpp $(CORE) $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -shared -Wl,-z,defs plugin.cpp $(CORE) $(LDLIBS) -o $@
test-controls: tests/test-controls.cpp controls.cpp platform.cpp $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/test-controls.cpp controls.cpp platform.cpp $(LDLIBS) -o $@
test-devices: tests/test-devices.cpp devices.cpp platform.cpp $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/test-devices.cpp devices.cpp platform.cpp $(LDLIBS) -o $@
test-platform: tests/test-platform.cpp platform.cpp $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/test-platform.cpp platform.cpp $(LDLIBS) -o $@
test-source: tests/test-source.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@
libfixture-camera-platform.so: tests/fixture-platform.cpp platform.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -shared $< $(shell $(PKG_CONFIG) --libs glib-2.0) -o $@
libfixture-camera-platform-bad.so: tests/fixture-platform.cpp platform.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -shared -DFIXTURE_ABI=1 $< $(shell $(PKG_CONFIG) --libs glib-2.0) -o $@
check: all $(TESTS) $(FIXTURES)
	./test-controls
	./test-devices
	./test-platform
	GST_REGISTRY=$(CURDIR)/test-registry.bin ./test-source $(CURDIR)/libgstrkrobotcsi.so
install: all
	install -Dm644 libgstrkrobotcsi.so $(DESTDIR)$(LIBDIR)/gstreamer-1.0/libgstrkrobotcsi.so
.PHONY: all check install
