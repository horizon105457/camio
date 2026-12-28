CXX ?= c++
PKG_CONFIG ?= pkg-config
PLATFORMDIR ?= /usr/lib/$(shell $(CXX) -dumpmachine)/camio
CSI_DIR ?= ../camera-csi
AIQ_INCLUDE_DIR ?= /usr/include/rkrobot/camera/isp30
AIQ_ISP39_INCLUDE_DIR ?= /usr/include/rkrobot/camera/isp39
ISP_ABI ?= 0
ifeq ($(filter $(ISP_ABI),0 30 39),)
$(error ISP_ABI must be 0 (development), 30 or 39)
endif
CPPFLAGS += -I$(CSI_DIR) $(shell $(PKG_CONFIG) --cflags glib-2.0)
CPPFLAGS += -DRKROBOT_CAMERA_ISP_ABI=$(ISP_ABI)
AIQ_CPPFLAGS = $(foreach d,common xcore algos iq_parser iq_parser_v2,-isystem $(AIQ_INCLUDE_DIR)/$(d)) -isystem $(AIQ_INCLUDE_DIR)
AIQ_ISP39_CPPFLAGS = $(foreach d,common xcore algos iq_parser iq_parser_v2,-isystem $(AIQ_ISP39_INCLUDE_DIR)/$(d)) -isystem $(AIQ_ISP39_INCLUDE_DIR)
CXXFLAGS ?= -O2 -g
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror -fPIC
# The selected ISP39 original library omits its own libm dependency. The
# prerequisite owns that closure explicitly, independently of the Gst process.
# Keep this state through the implicit trailing math linkage of the C++ driver.
LDLIBS += $(shell $(PKG_CONFIG) --libs glib-2.0) -ldl -Wl,--no-as-needed -lm
OBJECTS = provider.o devices.o aiq_backend.o
ifeq ($(ISP_ABI),0)
OBJECTS += aiq_rkaiq_isp30.o aiq_rkaiq_isp39.o
else
OBJECTS += aiq_rkaiq_isp$(ISP_ABI).o
endif
TESTS = test-aiq test-metadata
FIXTURES = libfixture-rkaiq-isp30.so libfixture-rkaiq-isp39.so
all: platform.so csi
csi:
	$(MAKE) -C $(CSI_DIR) all
%.o: %.cpp config.hpp aiq_backend.hpp $(CSI_DIR)/platform.h devices.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fvisibility=hidden -c $< -o $@
aiq_rkaiq_isp30.o: aiq_rkaiq_isp30.cpp aiq_rkaiq_impl.hpp aiq_isp30.hpp aiq_backend.hpp config.hpp
	$(CXX) $(CPPFLAGS) $(AIQ_CPPFLAGS) $(CXXFLAGS) -fvisibility=hidden -c $< -o $@
aiq_rkaiq_isp39.o: aiq_rkaiq_isp39.cpp aiq_rkaiq_impl.hpp aiq_isp39.hpp aiq_backend.hpp config.hpp
	$(CXX) $(CPPFLAGS) $(AIQ_ISP39_CPPFLAGS) $(CXXFLAGS) -fvisibility=hidden -c $< -o $@
platform.so: $(OBJECTS)
	$(CXX) -shared $(LDFLAGS) -Wl,-z,defs $(OBJECTS) $(LDLIBS) -o $@
test-aiq: tests/test-aiq.cpp aiq_backend.o aiq_rkaiq_isp30.o aiq_rkaiq_isp39.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@
test-metadata: tests/test-metadata.cpp devices.o aiq_backend.o aiq_rkaiq_isp30.o aiq_rkaiq_isp39.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@
libfixture-rkaiq-isp30.so: tests/fixture-rkaiq.cpp
	$(CXX) $(CPPFLAGS) $(AIQ_CPPFLAGS) $(CXXFLAGS) -shared $< -o $@
libfixture-rkaiq-isp39.so: tests/fixture-rkaiq.cpp
	$(CXX) $(CPPFLAGS) $(AIQ_ISP39_CPPFLAGS) $(CXXFLAGS) -shared $< -o $@
install: all
	install -Dm644 platform.so $(DESTDIR)$(PLATFORMDIR)/platform.so
	$(MAKE) -C $(CSI_DIR) DESTDIR=$(DESTDIR) install
check: all $(TESTS) $(FIXTURES)
	./test-aiq
	./test-metadata
	$(MAKE) -C $(CSI_DIR) check
.PHONY: all csi install check
