#---------------------------------------------------------------------------------
# Makefile - NASIVA STORAGE v4.0 (PSL1GHT + NTFS + 60fps Monochrome + Covers)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(PSL1GHT)),)
$(error "Set environment variable PSL1GHT (contoh: /ps3dev)")
endif

include $(PSL1GHT)/ppu_rules

TARGET      := NASIVA_STORAGE
BUILD       := build
SOURCES     := source
INCLUDES    := include

TITLE       := NASIVA STORAGE
APPID       := NASIVA001
CONTENTID   := UP0001-$(APPID)_00-0000000000000000

CFLAGS      := -g -O2 -Wall -Wno-format-truncation -Wno-address -Wno-unused-function -DUSE_NTFS -DUSE_EXFAT -DUSE_STB_TRUETYPE -DUSE_STB_IMAGE -mcpu=cell $(MACHDEP) $(INCLUDE)
CXXFLAGS    := $(CFLAGS)
LDFLAGS     := $(MACHDEP) -L$(PSL1GHT)/ppu/lib -Wl,-Map,$(notdir $@).map

LIBS        := ../lib/libntfs_ext.a ../lib/libfatfs.a -lrsx -lgcm_sys -lsysutil -lio -lsysfs -lsysmodule -llv2 -lm

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT   := $(CURDIR)/$(TARGET)
export LD       := $(CC)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)

CFILES      := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES    := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))

export OFILES   := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o)
export INCLUDE  := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) -I$(CURDIR)/$(BUILD) -I$(PSL1GHT)/ppu/include

.PHONY: $(BUILD) clean pkg

$(BUILD):
	@if [ ! -f include/fatfs/ff.h ] || [ ! -f lib/libfatfs.a ]; then \
		echo "Menyiapkan libfatfs (exFAT + GPT)..."; \
		rm -rf /tmp/fatfs_psx /tmp/fatfs_obj; \
		mkdir -p /tmp/fatfs_psx /tmp/fatfs_obj lib include/fatfs; \
		curl -sL https://github.com/lmirel/fatfs_psx/archive/refs/heads/master.tar.gz | tar xz --strip-components=1 -C /tmp/fatfs_psx; \
		FFCONF=$$(find /tmp/fatfs_psx -name "ffconf.h" | head -n 1); \
		if [ -n "$$FFCONF" ]; then \
			sed -i 's/^#define[[:space:]]\+FF_FS_READONLY.*/#define FF_FS_READONLY 0/' "$$FFCONF"; \
			sed -i 's/^#define[[:space:]]\+FF_FS_MINIMIZE.*/#define FF_FS_MINIMIZE 0/' "$$FFCONF"; \
			sed -i 's/^#define[[:space:]]\+FF_FS_EXFAT.*/#define FF_FS_EXFAT 1/' "$$FFCONF"; \
			sed -i 's/^#define[[:space:]]\+FF_LBA64.*/#define FF_LBA64 1/' "$$FFCONF"; \
		fi; \
		for f in $$(find /tmp/fatfs_psx/source -name "*.c"); do \
			sed -i 's/DWORD sector/LBA_t sector/g' "$$f"; \
		done; \
		find /tmp/fatfs_psx/include /tmp/fatfs_psx/source -name "*.h" -exec cp {} include/fatfs/ \; ; \
		rm -f /tmp/fatfs_psx/libfatfs.a; \
		(cd /tmp/fatfs_psx && env -u MAKEFLAGS -u OUTPUT -u VPATH -u OFILES -u INCLUDE -u DEPSDIR make clean && env -u MAKEFLAGS -u OUTPUT -u VPATH -u OFILES -u INCLUDE -u DEPSDIR make) || ( \
			for f in $$(find /tmp/fatfs_psx/source -name "*.c"); do \
				ppu-gcc -O2 -Wall -I/tmp/fatfs_psx/include -I/tmp/fatfs_psx/source -I"$(PSL1GHT)/ppu/include" -c "$$f" -o "/tmp/fatfs_obj/$$(basename "$$f" .c).o"; \
			done; \
			ppu-ar rcs /tmp/fatfs_psx/libfatfs.a /tmp/fatfs_obj/*.o; \
		); \
		cp /tmp/fatfs_psx/libfatfs.a lib/libfatfs.a; \
	fi
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -fr $(BUILD) $(TARGET).elf $(TARGET).self $(TARGET).pkg pkg

pkg: $(BUILD)
	@mkdir -p pkg/USRDIR/fonts pkg/USRDIR/covers
	@ppu-strip $(TARGET).elf -o pkg/USRDIR/temp.elf && sprxlinker pkg/USRDIR/temp.elf && make_self_npdrm pkg/USRDIR/temp.elf pkg/USRDIR/EBOOT.BIN $(CONTENTID) && rm -f pkg/USRDIR/temp.elf
	@cp ICON0.PNG pkg/ICON0.PNG
	@cp PIC1.PNG pkg/PIC1.PNG
	@if [ -f logo.png ]; then cp logo.png pkg/USRDIR/logo.png; fi
	@if [ -f bg.png ]; then cp bg.png pkg/USRDIR/bg.png; fi
	@cp fonts/DejaVuSans.ttf pkg/USRDIR/fonts/DejaVuSans.ttf
	@cp fonts/DejaVuSans-Bold.ttf pkg/USRDIR/fonts/DejaVuSans-Bold.ttf
	@if [ -f games.conf ]; then cp games.conf pkg/USRDIR/games.conf; fi
	@sfo.py --title "$(TITLE)" --appid "$(APPID)" -f sfo.xml pkg/PARAM.SFO
	@pkg.py --contentid $(CONTENTID) pkg/ $(TARGET).pkg
	@echo "BERHASIL! File siap instal: $(TARGET).pkg"

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).self: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)

-include $(DEPENDS)

endif
