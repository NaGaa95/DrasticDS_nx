#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
# SWITCH2=1 builds for the Switch 2 (kaiHEN), with libounce and Drako3D.
ifeq ($(SWITCH2),1)
include $(DEVKITPRO)/libounce/switch2_rules
else
include $(DEVKITPRO)/libnx/switch_rules
endif

#---------------------------------------------------------------------------------
TARGET		:=	$(if $(filter 1,$(SWITCH2)),DrasticDS_nx2,DrasticDS_nx)
APP_TITLE	:=	Drastic DS
APP_AUTHOR	:=	naga
APP_VERSION	:=	1.3.4
BUILD		:=	$(if $(filter 1,$(SWITCH2)),build-switch2,build)
SOURCES		:=	source source/hooks source/switch
DATA		:=	data
INCLUDES	:=	source source/switch
DFX_GENERATED ?=
ifneq ($(strip $(DFX_GENERATED)),)
DATA		+=	$(DFX_GENERATED)/data
INCLUDES	+=	$(DFX_GENERATED)/include
endif
STORAGE_BUILD ?= $(TOPDIR)/launcher/dependencies/build
LIBSMB2_INCLUDE ?= $(STORAGE_BUILD)/_deps/libsmb2-src/include
LIBUSBHSFS_INCLUDE ?= $(STORAGE_BUILD)/_deps/libusbhsfs-src/include
MESA_SDK ?= $(TOPDIR)/../mesa-switch-unified-sdk
DEKO_DEPS ?= $(TOPDIR)/.drasticds-nx-cache/deko-deps
DEKO_LIBS := $(DEKO_DEPS)/lsfg/liblsfg.a \
			 $(DEKO_DEPS)/lsfg-shared/liblsfg-shared.a \
			 $(DEKO_DEPS)/lsfg/liblsfg_spirv_cross.a
ifeq ($(SWITCH2),1)
DEKO_LIBS += $(DEKO_DEPS)/libuam_bridge.a $(MESA_SDK)/lib/libuam2rt.a
SOURCES += source/nx2
INCLUDES += source/nx2 source/nx2/drako3d
# Neither CPU faults nor SaltyNX reach a program on the Switch 2.
EXCLUDED := crash.c exc_entry.s saltynx.cpp
else
DEKO_LIBS += $(DEKO_DEPS)/uam-generated/uam_isolated.o
endif
INCLUDES += third_party/lsfg-deko3d/include $(DEKO_DEPS)/lsfg/include
RCHEEVOS := third_party/rcheevos
SOURCES += $(RCHEEVOS)/src $(RCHEEVOS)/src/rapi $(RCHEEVOS)/src/rcheevos $(RCHEEVOS)/src/rhash
INCLUDES += $(RCHEEVOS)/include $(RCHEEVOS)/src

#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
ifeq ($(SWITCH2),1)
ARCH	:=	$(SWITCH2_CPU) -mtp=soft -fPIE
else
ARCH	:=	-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
endif
# -flto=auto can miss cores: it finds one on an ARM PC
LTO_JOBS ?= $(or $(shell nproc 2>/dev/null),auto)
OPTIMIZATION := -O3 -flto=$(LTO_JOBS)

DEFINES	:=	-D__SWITCH__ -DDRASTIC_NX_VERSION='"$(APP_VERSION)"'
# drastic_cheevos.c does the locking, and only .nds files are identified.
DEFINES	+=	-DRC_NO_THREADS -DRC_CLIENT_SUPPORTS_HASH \
			-DRC_HASH_NO_DISC -DRC_HASH_NO_ENCRYPTED -DRC_HASH_NO_ZIP

# --- unified renderer host --------------------------------------------------
# The Horizon Mesa SDK provides native NVC0 OpenGL, Zink-on-NVK and loaderless
# Vulkan in one coherent static build.  All renderer implementations are linked
# once and the host selects Vulkan or EGL at runtime from drastic.ini.
DEFINES	+=	-DUSE_VULKAN -DUSE_OPENGL -DVK_USE_PLATFORM_VI_NN
VULKAN_INCLUDE ?= $(MESA_SDK)/include
SOURCES	+=	source/lsfg \
			third_party/lsfg-vk/lsfg-vk-common/src/helpers \
			third_party/lsfg-vk/lsfg-vk-common/src/vulkan \
			third_party/lsfg-vk/lsfg-vk-backend/src \
			third_party/lsfg-vk/lsfg-vk-backend/src/extraction \
			third_party/lsfg-vk/lsfg-vk-backend/src/helpers \
			third_party/lsfg-vk/lsfg-vk-backend/src/shaderchains
INCLUDES	+=	source/lsfg \
			third_party/lsfg-vk/lsfg-vk-common/include \
			third_party/lsfg-vk/lsfg-vk-backend/include \
			third_party/lsfg-shared/public \
			third_party/lsfg-vk/lsfg-vk-backend/src \
			$(VULKAN_INCLUDE)

CFLAGS	:=	-Wall -Wextra $(OPTIMIZATION) -DNDEBUG -ffunction-sections -fdata-sections \
			-fno-ident -ffile-prefix-map=$(CURDIR)=. \
			-fmacro-prefix-map=$(CURDIR)=. $(ARCH) $(DEFINES)
CFLAGS	+=	$(INCLUDE)
CXXFLAGS	:= $(CFLAGS) -Wno-missing-field-initializers -std=gnu++20

ASFLAGS	:=	$(ARCH)
LDFLAGS	=	-specs=$(LIBNX)/switch.specs $(ARCH) $(OPTIMIZATION) -Wl,-Map,$(notdir $*.map) \
			-Wl,--gc-sections -Wl,--build-id=sha1

STORAGE_LIBS := $(STORAGE_BUILD)/_deps/libsmb2-build/lib/libsmb2.a \
				$(STORAGE_BUILD)/_deps/libusbhsfs-build/liblibusbhsfs.a \
				$(PORTLIBS)/lib/libntfs-3g.a
ifeq ($(SWITCH2),1)
# (nx2_platform.h)
LDFLAGS += -Wl,--wrap=hidInitializeKeyboard -Wl,--wrap=hidInitializeMouse \
			-Wl,--wrap=hidInitializeTouchScreen -Wl,--wrap=__syscall_thread_create
endif

# nx supplies audren, HID, applet, and filesystem services. DraStic's OpenSL ES
# ABI is implemented directly by the audren-backed source/opensles.c layer.
# Unified EGL embeds both NVC0 and Zink, while the Vulkan renderer calls the
# same loaderless NVK archive directly. Keep the complete static dependency set
# in one rescan group so both runtime paths resolve from a single executable.
LIBDIRS	:= $(MESA_SDK) $(PORTLIBS) $(LIBNX)
ifeq ($(SWITCH2),1)
# (the Switch 2 Mesa SDK's libEGL.a is a linker script for all of Mesa)
LIBS	:= -pthread -Wl,--start-group $(STORAGE_LIBS) $(DEKO_LIBS) -lminizip -lcurl \
		$(MESA_SDK)/lib/libEGL.a \
		-lSDL2_image -lSDL2 -lfreetype -lharfbuzz -lpng16 -ljpeg -lwebp -lbz2 \
		-lexpat -lzstd -lz -ldrako3d -lkaihen -lnx -lstdc++ -lm \
		-Wl,--end-group
else
LIBS	:= -Wl,-u,vk_icdGetInstanceProcAddr \
		-Wl,-u,vk_icdNegotiateLoaderICDInterfaceVersion -pthread \
		-Wl,--start-group $(STORAGE_LIBS) $(DEKO_LIBS) -lminizip -lcurl \
		-l:libGLESv2.a -l:libEGL.a -l:libvulkan.a -l:libglapi.a \
		-l:libmesa_util_c11.a -l:libblake3.a -l:libmesa_util.a \
		-l:libmesa_util_simd.a -l:libxmlconfig.a \
		`$(PREFIX)pkg-config --libs SDL2_image freetype2` \
		-lelf -lexpat -lzstd -lz -ldeko3d -lnx -lstdc++ -lm \
		-Wl,--end-group
endif

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)

absolute_or_local = $(if $(filter /%,$(1)),$(1),$(CURDIR)/$(1))
export VPATH	:=	$(foreach dir,$(SOURCES),$(call absolute_or_local,$(dir))) \
			$(foreach dir,$(DATA),$(call absolute_or_local,$(dir)))

export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(filter-out $(EXCLUDED),$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c))))
CPPFILES	:=	$(filter-out $(EXCLUDED),$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp))))
SFILES		:=	$(filter-out $(EXCLUDED),$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s))))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

#---------------------------------------------------------------------------------
# link with g++ so mesa's C++ EGL/GLES pulls in libstdc++
export LD	:=	$(CXX)

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES 	:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(call absolute_or_local,$(dir))) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(LIBSMB2_INCLUDE) -I$(LIBUSBHSFS_INCLUDE) \
			-I$(PORTLIBS)/include/freetype2 \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

ifeq ($(strip $(ICON)),)
	icons := $(wildcard *.jpg)
	ifneq (,$(findstring $(TARGET).jpg,$(icons)))
		export APP_ICON := $(TOPDIR)/$(TARGET).jpg
	else
		ifneq (,$(findstring icon.jpg,$(icons)))
			export APP_ICON := $(TOPDIR)/icon.jpg
		endif
	endif
else
	export APP_ICON := $(TOPDIR)/$(ICON)
endif

ifeq ($(strip $(NO_ICON)),)
	export NROFLAGS += --icon=$(APP_ICON)
endif

ifeq ($(strip $(NO_NACP)),)
	export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
endif

ifneq ($(APP_TITLEID),)
	export NACPFLAGS += --titleid=$(APP_TITLEID)
endif

.PHONY: $(BUILD) clean all

#---------------------------------------------------------------------------------
all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

#---------------------------------------------------------------------------------
clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf $(if $(filter 1,$(SWITCH2)),DrasticDS-NX2.nro,DrasticDS.nro)
	@rm -f *.o

#---------------------------------------------------------------------------------
else
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

#---------------------------------------------------------------------------------
all	:	$(OUTPUT).nro

ifeq ($(strip $(NO_NACP)),)
$(OUTPUT).nro	:	$(OUTPUT).elf $(OUTPUT).nacp
else
$(OUTPUT).nro	:	$(OUTPUT).elf
endif

# Relink when the prebuilt storage archives change, not only on source edits.
$(OUTPUT).elf	:	$(OFILES) $(STORAGE_LIBS) $(DEKO_LIBS)

# Its -Wl,--wrap functions have to stay outside LTO.
nx2_platform.o	:	CFLAGS += -fno-lto

$(OFILES_SRC)	: $(HFILES_BIN)

%.bin.o	%_bin.h :	%.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------------
