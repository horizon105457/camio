# SPDX-License-Identifier: GPL-3.0-or-later
CXX ?= c++
PKG_CONFIG ?= pkg-config
PKGS = rkrobot-camera-api gstreamer-base-1.0 gstreamer-video-1.0 gstreamer-allocators-1.0
RGA_PREFIX ?= /usr
CPPFLAGS += -I$(RGA_PREFIX)/include $(shell $(PKG_CONFIG) --cflags $(PKGS))
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))
LIBDIR ?= /usr/lib/$(shell $(CXX) -dumpmachine)
all: libgstrkrobotrga.so
libgstrkrobotrga.so test-layout: heap.hpp
tests: all test-layout test-plugin
libgstrkrobotrga.so: plugin.cpp layout.hpp native.hpp $(RGA_PREFIX)/include/rockchip-ioctl/rga.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -fPIC -shared plugin.cpp $(LDLIBS) -o $@
test-layout: tests/test-layout.cpp plugin.cpp layout.hpp native.hpp $(RGA_PREFIX)/include/rockchip-ioctl/rga.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@
test-plugin: tests/test-plugin.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@
install: all
	install -d $(DESTDIR)$(LIBDIR)/gstreamer-1.0 $(DESTDIR)/usr/share/doc/rk-camio-rga
	install -m 0644 libgstrkrobotrga.so $(DESTDIR)$(LIBDIR)/gstreamer-1.0/
	install -m 0644 README.md $(DESTDIR)/usr/share/doc/rk-camio-rga/
	install -m 0644 $(RGA_PREFIX)/share/doc/rockchip-rga-ioctl-dev/copyright $(DESTDIR)/usr/share/doc/rk-camio-rga/COPYING.Apache-2.0
check: tests
	GST_PLUGIN_SYSTEM_PATH_1_0= GST_PLUGIN_PATH_1_0= GST_REGISTRY=$(CURDIR)/test-registry.bin ./test-layout
	GST_PLUGIN_SYSTEM_PATH_1_0= GST_PLUGIN_PATH_1_0= GST_REGISTRY=$(CURDIR)/test-registry.bin ./test-plugin $(CURDIR)/libgstrkrobotrga.so
.PHONY: all tests install check
