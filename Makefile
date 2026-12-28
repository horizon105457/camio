# Build the shared ABI before the consumers. Never use a previously installed SDK.
export PKG_CONFIG_PATH := $(CURDIR)/api/generated:$(PKG_CONFIG_PATH)
export LD_LIBRARY_PATH := $(CURDIR)/api/generated$(if $(LD_LIBRARY_PATH),:$(LD_LIBRARY_PATH))
.PHONY: all api stream scam rga fixtures check check-host install
all: stream scam rga

api:
	$(MAKE) -C api

stream scam rga: api
	$(MAKE) -C $@

fixtures: all
	$(MAKE) -C stream fixtures
	$(MAKE) -C api tests
	$(MAKE) -C scam tests

check check-host: all
	$(MAKE) -C stream test-startup
	GST_PLUGIN_PATH_1_0="$(CURDIR)/rga$(if $(GST_PLUGIN_PATH_1_0),:$(GST_PLUGIN_PATH_1_0))" \
	    ./stream/test-startup $(if $(filter check-host,$@),--without-mpp)
	$(MAKE) -C api check
	$(MAKE) -C scam check
	$(MAKE) -C rga check

install: all
	$(MAKE) -C api install
	$(MAKE) -C stream install
	$(MAKE) -C scam install
	$(MAKE) -C rga install
	install -Dm644 api/70-rkrobot-media.rules $(DESTDIR)/usr/lib/udev/rules.d/70-rkrobot-media.rules
