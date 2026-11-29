ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO to the Switch 2 devkitPro tree)
endif

include $(DEVKITPRO)/libounce/switch2_rules

# Read-only mount probe. Reuses the dumper's oz_* modules but none of the
# graphical UI, font, or TAR writer, so the NRO stays small and the build
# does not need switch-libarchive.
TARGET := ouncecake-probe
BUILD := build
SOURCES := . ../source
APP_TITLE := OunceCake Probe
APP_AUTHOR := OunceCake contributors
APP_VERSION := 1.0.0

ARCH := $(SWITCH2_CPU) -mtp=soft -fPIE
LD := $(PREFIX)gcc
CFLAGS := -O2 -g -Wall -Wextra -ffunction-sections -fdata-sections $(ARCH) $(DEFINES) -D_GNU_SOURCE -D__SWITCH__ $(INCLUDE)
LDFLAGS = -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
LIBS := -lnx -lz -lm
LIBDIRS := $(PORTLIBS) $(LIBNX)

# Only probe.c plus the modules it calls; excluded: main, ui, font, copy,
# oz_text (replaced by probe_text.c).
PROBE_SRCS := probe.c probe_text.c log.c oz_error.c oz_es.c oz_mount.c oz_ncm.c oz_nacp.c

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT := $(CURDIR)/$(TARGET)
export TOPDIR := $(CURDIR)
export VPATH := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)
export OFILES := $(patsubst %.c,%.o,$(PROBE_SRCS))
export INCLUDE := $(foreach dir,$(SOURCES),-I$(CURDIR)/$(dir)) $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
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
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp $(TOPDIR)/../icon.jpg
	@elf2nro $< $@ --nacp=$(OUTPUT).nacp --icon=$(TOPDIR)/../icon.jpg
$(OUTPUT).elf: $(OFILES)
-include $(OFILES:.o=.d)
endif
