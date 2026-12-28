CXX ?= c++
PKG_CONFIG ?= pkg-config
PKGS = rkrobot-camera-api gstreamer-video-1.0 gstreamer-allocators-1.0
CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))
LIBDIR ?= /usr/lib/$(shell $(CXX) -dumpmachine)
all: libgstrkrobotscam.so
libgstrkrobotscam.so: plugin.cpp parser.cpp parser.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -fPIC -shared plugin.cpp parser.cpp $(LDLIBS) -o $@
test-parser: tests/test-parser.cpp parser.cpp parser.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/test-parser.cpp parser.cpp $(LDLIBS) -o $@
test-plugin: tests/test-plugin.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@
test-view: tests/test-view.cpp plugin.cpp parser.cpp parser.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) tests/test-view.cpp parser.cpp $(LDLIBS) $(shell $(PKG_CONFIG) --cflags --libs gstreamer-check-1.0) -o $@
tests: test-parser test-plugin test-view
check: all tests
	./test-parser
	GST_PLUGIN_SYSTEM_PATH_1_0= GST_PLUGIN_PATH_1_0= GST_REGISTRY_1_0=$(CURDIR)/test-registry.bin ./test-plugin $(CURDIR)/libgstrkrobotscam.so
	GST_PLUGIN_SYSTEM_PATH_1_0= GST_PLUGIN_PATH_1_0= GST_REGISTRY_1_0=$(CURDIR)/test-registry.bin ./test-view
install: all
	install -d $(DESTDIR)$(LIBDIR)/gstreamer-1.0 $(DESTDIR)/usr/share/doc/rkrobot-scam-source
	install -m 0755 libgstrkrobotscam.so $(DESTDIR)$(LIBDIR)/gstreamer-1.0/
	install -m 0644 README.md $(DESTDIR)/usr/share/doc/rkrobot-scam-source/
.PHONY: all tests check install
