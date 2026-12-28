PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CFLAGS += -Wall
PKGS = rkrobot-camera-api
FIXTURES = test-source holder slow-reader
$(FIXTURES): PKGS += gstreamer-app-1.0
preview: PKGS += gstreamer-rtsp-server-1.0
CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

.PHONY: all install fixtures
all: rk-camio preview
fixtures: $(FIXTURES) test-config test-startup
test-startup: tests/test-startup.o publication.o uvc.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@
test-config: PKGS += gstreamer-app-1.0
test-config: tests/test-config.o config.o
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -lyaml-cpp -o $@

config.o: config.cpp config.h stream-selection.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 -Wall -Wextra -c $< -o $@
rk-camio: publish.o publication.o uvc.o config.o
publish.o tests/test-startup.o uvc.o: uvc.h
preview: preview.o config.o
publish.o publication.o tests/test-startup.o: publication.h config.h
preview.o tests/test-config.o: config.h
rk-camio preview:
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -lyaml-cpp -o $@
$(FIXTURES): %: tests/%.c
$(FIXTURES):
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

install: all
	install -Dm755 rk-camio $(DESTDIR)/usr/bin/rk-camio
	install -Dm755 preview $(DESTDIR)/usr/bin/rk-camio-preview
	install -Dm644 -t $(DESTDIR)/usr/share/doc/rk-camio/examples cm5.yaml uvc.yaml
	install -Dm644 -t $(DESTDIR)/usr/lib/systemd/system rk-camio@.socket rk-camio@.service rk-camio-preview@.service
