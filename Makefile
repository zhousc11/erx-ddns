SOURCE := src/dnspod-ddns.c
BUILD_DIR ?= build
DEMO_TARGET := $(BUILD_DIR)/dnspod-ddns-demo
PROD_TARGET := $(BUILD_DIR)/dnspod-ddns-prod

-include config/config.mk

DDNS_DOMAIN ?=
DDNS_SUBDOMAIN ?=
DDNS_RECORD_LINE ?=
DDNS_RECORD_ID ?= 0
DDNS_IP_CHECK_URL ?=

CC ?= cc
STRIP ?= strip
SYSROOT ?=
CRYPTO_LIB ?= -lcrypto
ARCH_FLAGS ?=

CPPFLAGS := -DDNSPOD_DOMAIN='"$(DDNS_DOMAIN)"'
CPPFLAGS += -DDNSPOD_SUBDOMAIN='"$(DDNS_SUBDOMAIN)"'
CPPFLAGS += -DDNSPOD_RECORD_LINE='"$(DDNS_RECORD_LINE)"'
CPPFLAGS += -DDNSPOD_RECORD_ID='UINT64_C($(DDNS_RECORD_ID))'
CPPFLAGS += -DIP_CHECK_URL='"$(DDNS_IP_CHECK_URL)"'
CFLAGS := -std=c11 -Os -Wall -Wextra -Wpedantic -ffunction-sections -fdata-sections $(ARCH_FLAGS)
LDFLAGS := -Wl,--gc-sections
LDLIBS := -lcurl $(CRYPTO_LIB)

ifneq ($(strip $(SYSROOT)),)
CPPFLAGS += --sysroot=$(SYSROOT)
LDFLAGS += --sysroot=$(SYSROOT)
LDFLAGS += -Wl,-rpath-link,$(SYSROOT)/lib/mipsel-linux-gnu
LDFLAGS += -Wl,-rpath-link,$(SYSROOT)/usr/lib/mipsel-linux-gnu
endif

.PHONY: all clean strip

all: $(DEMO_TARGET) $(PROD_TARGET)

$(BUILD_DIR):
	mkdir -p $@

$(DEMO_TARGET): $(SOURCE) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DDDNS_DEMO_PROFILE=1 $< $(LDFLAGS) $(LDLIBS) -o $@

$(PROD_TARGET): $(SOURCE) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DDDNS_DEMO_PROFILE=0 $< $(LDFLAGS) $(LDLIBS) -o $@

strip: all
	$(STRIP) --strip-unneeded $(DEMO_TARGET) $(PROD_TARGET)

clean:
	rm -rf $(BUILD_DIR)
