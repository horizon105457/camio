# Build the CamIO plugin against installed GStreamer libraries.
ifndef GST_BAD_SOURCE
$(error GST_BAD_SOURCE must point to the patched gst-plugins-bad-1.24.2 tree)
endif

PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
unixfd_dir := $(GST_BAD_SOURCE)/gst/unixfd
sources := $(addprefix $(unixfd_dir)/,gstunixfd.c gstunixfdsink.c gstunixfdsrc.c)
packages := gstreamer-base-1.0 gstreamer-allocators-1.0 gstreamer-video-1.0 gio-unix-2.0
metadata := -DVERSION='"1.24.2"' -DPACKAGE='"camio"' -DGST_LICENSE='"LGPL"' \
            -DGST_PACKAGE_NAME='"CamIO UnixFD"' \
            -DGST_PACKAGE_ORIGIN='"https://gstreamer.freedesktop.org"'

all: libgstrkrobotunixfd.so

libgstrkrobotunixfd.so: $(sources) $(unixfd_dir)/gstunixfd.h Makefile
	@$(PKG_CONFIG) --print-errors --exists 'gstreamer-1.0 >= 1.24' $(packages)
	$(CC) $(CPPFLAGS) $(CFLAGS) -fPIC -fvisibility=hidden $(metadata) \
	    $(shell $(PKG_CONFIG) --cflags $(packages)) $(LDFLAGS) -Wl,-z,defs -shared -o $@ \
	    $(sources) $(shell $(PKG_CONFIG) --libs $(packages))

.PHONY: all
