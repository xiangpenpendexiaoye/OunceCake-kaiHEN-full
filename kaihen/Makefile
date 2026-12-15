ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO to the Switch 2 devkitPro tree)
endif

include $(DEVKITPRO)/libounce/switch2_rules

TARGET := ouncecake-card
BUILD := build
SOURCES := source
APP_TITLE := OunceCake
APP_AUTHOR := 香喷喷的小野野
APP_VERSION := 0.2.16

ARCH := $(SWITCH2_CPU) -mtp=soft -fPIE
LD := $(PREFIX)gcc
CFLAGS := -O2 -g -Wall -Wextra -ffunction-sections -fdata-sections $(ARCH) $(DEFINES) -D_GNU_SOURCE -D__SWITCH__ -DAPP_VERSION=\"v$(APP_VERSION)\" $(INCLUDE)
export CFLAGS
LDFLAGS = -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
LIBS := -larchive -lnx -lz -ljpeg -lm
LIBDIRS := $(PORTLIBS) $(LIBNX)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT := $(CURDIR)/$(TARGET)
export TOPDIR := $(CURDIR)
export VPATH := $(CURDIR)/$(SOURCES)
export DEPSDIR := $(CURDIR)/$(BUILD)
export OFILES := $(patsubst %.c,%.o,$(notdir $(wildcard $(SOURCES)/*.c)))
export INCLUDE := -I$(CURDIR)/$(SOURCES) $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

.PHONY: all clean $(BUILD)
all: $(BUILD)
$(BUILD):
	@mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -rf $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf
else
.PHONY: all
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp $(TOPDIR)/icon.jpg
	@elf2nro $< $@ --nacp=$(OUTPUT).nacp --icon=$(TOPDIR)/icon.jpg
$(OUTPUT).elf: $(OFILES)
-include $(OFILES:.o=.d)
endif
