# nano.mk — build rules for nano7 images (relocatable HRL1 .hbapp blobs).
#
#   NAME  := nanonet          image name
#   KIND  := service | app    service: plain blob, entry payload_entry(op, arg)
#                             app: LVGL surface app (hb_lv_surface runtime)
#   SRCS  := ...              image sources (absolute or relative)
#   DEFS  := -DFOO            extra defines/includes for this image
#   FP_SRCS := ...            sources built ARM-state with VFPv3-D16 (softfp ABI);
#                             only call these from tasks that ran nano_fpu_attach()
#   OUT   := $(CURDIR)/build     output directory (default: ./build)
#   include <NanoNET>/platform/mk/nano.mk
#
# Output: $(OUT)/$(NAME).hbapp. Objects mirror their absolute source path
# under $(OUT)/obj, so sources may live anywhere.

include $(dir $(lastword $(MAKEFILE_LIST)))paths.mk
SDK      := $(NANOAPPS)/sdk
OUT      ?= $(CURDIR)/build
OBJ      := $(OUT)/obj

CC      := arm-none-eabi-gcc
AR      := arm-none-eabi-ar
SIZE    := arm-none-eabi-size
# NanoApps' own virtualenv when present (./start setup creates it), else python3
PYTHON  ?= $(firstword $(wildcard $(NANOAPPS)/.venv/bin/python) python3)

ARCH    := -mcpu=cortex-a8 -mthumb -mfloat-abi=soft -mfpu=neon
# retailos 1.1.2 traps Thumb-state VFP in its undefined-instruction path (the
# device locks up) and its lazy switcher saves d0-d15 only: FP code must be ARM
# state, VFPv3-D16, no NEON (see NanoApps sdk/hb_sdk.h, "Lazy VFP/NEON").
FPARCH  := -mcpu=cortex-a8 -marm -mfloat-abi=softfp -mfpu=vfpv3-d16
OPT     ?= -Os

BASE_CFLAGS := -fno-pic -ffreestanding -nostdlib -fno-common -fno-exceptions \
    -fno-jump-tables -mword-relocations -fdata-sections -ffunction-sections \
    -fno-strict-aliasing -fno-tree-loop-distribute-patterns $(OPT) \
    -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -I$(PLATFORM)/libc/include -I$(PLATFORM)/os \
    -I$(SDK) -I$(SDK)/freestanding -I$(TP)/tlsf -I$(TP)/printf/src \
    -ffile-prefix-map=$(abspath $(NANONET_ROOT)/..)/= -ffile-prefix-map=$(TP)/=third_party/ \
    -DNANO7 $(DEFS)

LIBC_SRCS := $(PLATFORM)/libc/src/string.c $(PLATFORM)/libc/src/stdlib.c \
             $(PLATFORM)/libc/src/malloc.c $(PLATFORM)/libc/src/stdio.c \
             $(TP)/tlsf/tlsf.c $(PLATFORM)/os/os.c

LIBGCC := $(shell $(CC) $(ARCH) -print-libgcc-file-name)

# ---- LVGL (apps only) ------------------------------------------------------
ifeq ($(KIND),app)
  LVGL      := $(NANOAPPS)/lvgl
  LV_CONF   ?= $(PLATFORM)/lv_conf.h
  LVGL_CFLAGS := -DLV_CONF_INCLUDE_SIMPLE -DLV_CONF_PATH=\"$(LV_CONF)\" \
                 -I$(LVGL) -I$(LVGL)/include -I$(LVGL)/src \
                 -DHB_LV_SURFACE_APP -DHB_LV_RELOC \
                 -Wno-maybe-uninitialized -Wno-implicit-fallthrough \
                 -Wno-unused-variable -Wno-stringop-overread -Wno-unused-function
  BASE_CFLAGS += $(LVGL_CFLAGS)
  # app heap (LVGL + app): small pools on demand, all returned before unload
  BASE_CFLAGS += -DNANO_MALLOC_POOL=262144u -DNANO_MALLOC_GROW=262144u \
                 -DNANO_MALLOC_OS_RESERVE=524288u
  LVGL_DIRS := core display draw font indev layouts misc others stdlib themes tick widgets
  LVGL_SRCS := $(foreach d,$(LVGL_DIRS),$(wildcard $(LVGL)/src/$(d)/*.c $(LVGL)/src/$(d)/*/*.c \
                 $(LVGL)/src/$(d)/*/*/*.c $(LVGL)/src/$(d)/*/*/*/*.c)) \
               $(LVGL)/src/lv_init.c $(LVGL)/src/libs/qrcode/lv_qrcode.c \
               $(LVGL)/src/libs/qrcode/qrcodegen.c $(LVGL)/src/libs/bin_decoder/lv_bin_decoder.c \
               $(LVGL)/src/osal/lv_os.c $(LVGL)/src/osal/lv_os_none.c
  LVGL_OUT  ?= $(NANONET_ROOT)/build/lvgl
  LVGL_OBJS := $(patsubst $(LVGL)/%.c,$(LVGL_OUT)/%.o,$(LVGL_SRCS))
  LVGL_AR   := $(LVGL_OUT)/liblvgl.a
  APP_SDK_SRCS := $(SDK)/hb_lv_surface.c $(SDK)/hb_surface_input.c $(SDK)/hb_glyph.c \
      $(SDK)/generated/hb_glyphs.c $(SDK)/hb_mipi.c $(SDK)/hb_gpu.c $(SDK)/hb_touch.c \
      $(SDK)/hb_touch_mb.c $(SDK)/hb_button.c $(SDK)/hb_fs.c $(SDK)/hb_audio.c \
      $(SDK)/hb_brightness.c $(SDK)/hb_rtc.c $(SDK)/hb_battery.c $(SDK)/hb_prefs.c \
      $(SDK)/hb_heap.c $(SDK)/hb_sysfx.c $(SDK)/hb_trace.c $(SDK)/hb_shared.c \
      $(SDK)/hb_time.c $(SDK)/hb_fpu.c $(SDK)/hb_silver_app.c $(SDK)/hb_silver_res.c \
      $(SDK)/hb_silver_uitask.c $(SDK)/hb_silver_icon.c $(SDK)/hb_silver_gfx.c \
      $(SDK)/hb_compositor.c $(SDK)/gl.c $(SDK)/hb_reloc.c $(SDK)/hb_reloc_file.c \
      $(SDK)/hb_app_bundle.c $(SDK)/hb_status_bar.c $(SDK)/hb_media.c $(SDK)/hb_orientation.c \
      $(SDK)/hb_accel.c $(SDK)/hb_image.c $(SDK)/hb_record.c $(SDK)/hb_font.c $(SDK)/hb_text.c
  ALL_SRCS := $(SRCS) $(APP_SDK_SRCS) $(LIBC_SRCS)
else
  SVC_SDK_SRCS := $(SDK)/hb_fs.c $(SDK)/hb_heap.c $(SDK)/hb_trace.c $(SDK)/hb_shared.c \
      $(SDK)/hb_fpu.c $(SDK)/hb_rtc.c $(SDK)/hb_time.c
  ALL_SRCS := $(SRCS) $(SVC_SDK_SRCS) $(LIBC_SRCS)
  LVGL_AR :=
endif

objpath = $(patsubst %.c,$(OBJ)%.o,$(abspath $(1)))
OBJS    := $(call objpath,$(ALL_SRCS))
FP_OBJS := $(call objpath,$(FP_SRCS))
DEPS    := $(OBJS:.o=.d) $(FP_OBJS:.o=.d)

.PHONY: all clean size
all: $(OUT)/$(NAME).hbapp

$(OBJ)/%.o: /%.c
	@mkdir -p $(dir $@)
	@echo "  CC  $(notdir $<)"
	@$(CC) $(ARCH) $(BASE_CFLAGS) -MMD -MP -c -o $@ $<

$(FP_OBJS): $(OBJ)/%.o: /%.c
	@mkdir -p $(dir $@)
	@echo "  CC* $(notdir $<)"
	@$(CC) $(FPARCH) $(BASE_CFLAGS) -O2 -MMD -MP -c -o $@ $<

ifeq ($(KIND),app)
$(LVGL_OUT)/%.o: $(LVGL)/%.c $(LV_CONF)
	@mkdir -p $(dir $@)
	@echo "  CC  lvgl/$(notdir $<)"
	@$(CC) $(ARCH) $(BASE_CFLAGS) -c -o $@ $<

$(LVGL_AR): $(LVGL_OBJS)
	@rm -f $@
	@$(AR) crs $@ $^
endif

$(OUT)/$(NAME).reloc.elf: $(OBJS) $(FP_OBJS) $(LVGL_AR)
	@echo "  LD  $@"
	@$(CC) $(ARCH) -nostdlib -Wl,--gc-sections -Wl,--build-id=none -Wl,-q \
	    -Wl,-e,payload_entry -Wl,-Ttext,0 -Wl,-Map,$(OUT)/$(NAME).map \
	    -o $@ $(OBJS) $(FP_OBJS) $(LVGL_AR) $(LIBGCC)
	@$(SIZE) $@

$(OUT)/$(NAME).hbapp: $(OUT)/$(NAME).reloc.elf
	@$(PYTHON) $(NANOAPPS)/tools/mkrelocapp.py $< $@ payload_entry
	@ls -l $@ | awk '{print "  ==> " $$9 " " $$5 " bytes"}'

clean:
	rm -rf $(OUT)

-include $(DEPS)
