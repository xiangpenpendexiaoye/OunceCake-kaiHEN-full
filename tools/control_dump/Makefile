ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO to your devkitPro tree)
endif

# Plain Switch 1 devkitPro (devkitA64 + libnx). This tool only needs ns and fs,
# so unlike the OunceCake NRO next door it builds without ounce-devkit.
include $(DEVKITPRO)/libnx/switch_rules

# devkitA64's base_tools exports CC/CXX/AS/AR/NM but not LD, so make would fall
# back to its builtin `ld`, which is not on PATH. Link through the driver.
export LD := $(PREFIX)gcc

TARGET   := control_dump
BUILD    := build
SOURCES  := source

ARCH     := -march=armv8-a+crc+crypto -mtp=soft -fPIE
CFLAGS   := -g -Wall -O2 -ffunction-sections $(ARCH) $(DEFINES) $(INCLUDE)
export CFLAGS
export LDFLAGS = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
LIBS     := -lnx

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)
export OFILES   := $(foreach dir,$(SOURCES),$(patsubst %.c,%.o,$(notdir $(wildcard $(dir)/*.c))))
export INCLUDE  := $(foreach dir,$(SOURCES),-I$(dir)) -I$(DEVKITPRO)/libnx/include -I$(CURDIR)/$(BUILD)
export LIBPATHS := -L$(DEVKITPRO)/libnx/lib

.PHONY: all clean $(BUILD)
all: $(BUILD)
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -rf $(BUILD) $(TARGET).nro $(TARGET).elf

else
.PHONY: all
all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)
-include $(OFILES:.o=.d)
endif