# Standalone FreeRTOS V11.3.3 build for Particle P1 (STM32F205RGY6)
# Boots cleanly behind Particle's untouched USB DFU bootloader at 0x08000000.

ROOT_DIR     := ..
TOOLCHAIN    := $(ROOT_DIR)/.toolchain/gcc-arm/10.2.1/bin
DEPS_DIR     := $(ROOT_DIR)/.toolchain/freertos

FREERTOS_DIR := $(DEPS_DIR)/FreeRTOS-Kernel
CMSIS_CORE   := $(DEPS_DIR)/cmsis-core
CMSIS_F2     := $(DEPS_DIR)/cmsis-device-f2
HAL_F2       := $(DEPS_DIR)/stm32f2xx-hal-driver
TINYUSB_DIR  := $(DEPS_DIR)/tinyusb
LITTLEFS_DIR := $(DEPS_DIR)/littlefs
LWIP_DIR     := $(DEPS_DIR)/lwip

CC           := $(TOOLCHAIN)/arm-none-eabi-gcc
CXX          := $(TOOLCHAIN)/arm-none-eabi-g++
OBJCOPY      := $(TOOLCHAIN)/arm-none-eabi-objcopy
SIZE         := $(TOOLCHAIN)/arm-none-eabi-size

BUILD_DIR    := build
TARGET_ELF   := $(BUILD_DIR)/garadget-freertos.elf
TARGET_RAW   := $(BUILD_DIR)/garadget-freertos.raw.bin
TARGET_BIN   := $(BUILD_DIR)/garadget-freertos.bin
TARGET_MAP   := $(BUILD_DIR)/garadget-freertos.map
LINKER_LD    := linker/stm32f205_p1_dfu.ld

CPU_FLAGS    := -mcpu=cortex-m3 -mthumb -mfloat-abi=soft
DEFS         := -DSTM32F205xx -DUSE_HAL_DRIVER -DHSE_VALUE=26000000U \
                -DGARADGET_FREERTOS \
                -DLFS_NO_MALLOC -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR

INCLUDES     := \
    -Iinclude \
    -I$(ROOT_DIR)/src \
    -I$(CMSIS_CORE)/Include \
    -I$(CMSIS_F2)/Include \
    -I$(HAL_F2)/Inc \
    -I$(FREERTOS_DIR)/include \
    -I$(FREERTOS_DIR)/portable/GCC/ARM_CM3 \
    -I$(TINYUSB_DIR)/src \
    -I$(LITTLEFS_DIR) \
    -I$(LWIP_DIR)/src/include

COMMON_FLAGS := $(CPU_FLAGS) $(DEFS) $(INCLUDES) \
                -Os -g -ffunction-sections -fdata-sections \
                -Wall -Wextra

CFLAGS       := $(COMMON_FLAGS) -std=gnu11
CXXFLAGS     := $(COMMON_FLAGS) -std=gnu++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics
ASFLAGS      := $(CPU_FLAGS) -g

LDFLAGS      := $(CPU_FLAGS) -T$(LINKER_LD) -Wl,--gc-sections \
                -Wl,-Map=$(TARGET_MAP) --specs=nano.specs --specs=nosys.specs

# Application sources (strict -Werror)
APP_C_SRCS   := \
    src/module_info.c \
    src/system_p1.c \
    src/sflash_p1.c \
    src/usb_descriptors.c \
    src/wifi/bcm43362_sdio.c \
    src/wifi/bcm43362_wifi.c \
    src/net/sys_arch.c

GEN_DIR      := $(BUILD_DIR)/generated
GEN_C_SRCS   := \
    $(GEN_DIR)/bcm43362_fw.c \
    $(GEN_DIR)/bcm43362_nvram.c

APP_CXX_SRCS := \
    src/fs_p1.cpp \
    src/hal_p1_door.cpp \
    src/net/net_p1.cpp \
    src/net/mqtt_transport_lwip.cpp \
    src/net/wifi_manager_freertos.cpp \
    src/net/web_server_p1.cpp \
    src/main.cpp

# Shared portable Garadget core & MQTT/HA C++17 engine (reused directly from ../src/)
CORE_CXX_SRCS := \
    $(ROOT_DIR)/src/core/json_utils.cpp \
    $(ROOT_DIR)/src/core/timezone.cpp \
    $(ROOT_DIR)/src/core/config.cpp \
    $(ROOT_DIR)/src/core/door_controller.cpp \
    $(ROOT_DIR)/src/core/alert_engine.cpp \
    $(ROOT_DIR)/src/net/mqtt_client.cpp \
    $(ROOT_DIR)/src/net/ha_mqtt.cpp

# Upstream vendor sources
STARTUP_ASM  := $(CMSIS_F2)/Source/Templates/gcc/startup_stm32f205xx.s

VENDOR_C_SRCS := \
    $(CMSIS_F2)/Source/Templates/system_stm32f2xx.c \
    $(HAL_F2)/Src/stm32f2xx_hal.c \
    $(HAL_F2)/Src/stm32f2xx_hal_adc.c \
    $(HAL_F2)/Src/stm32f2xx_hal_cortex.c \
    $(HAL_F2)/Src/stm32f2xx_hal_dma.c \
    $(HAL_F2)/Src/stm32f2xx_hal_flash.c \
    $(HAL_F2)/Src/stm32f2xx_hal_gpio.c \
    $(HAL_F2)/Src/stm32f2xx_hal_iwdg.c \
    $(HAL_F2)/Src/stm32f2xx_hal_pwr.c \
    $(HAL_F2)/Src/stm32f2xx_hal_rcc.c \
    $(HAL_F2)/Src/stm32f2xx_hal_rng.c \
    $(HAL_F2)/Src/stm32f2xx_hal_rtc.c \
    $(HAL_F2)/Src/stm32f2xx_hal_spi.c \
    $(HAL_F2)/Src/stm32f2xx_hal_tim.c \
    $(HAL_F2)/Src/stm32f2xx_hal_tim_ex.c \
    $(FREERTOS_DIR)/tasks.c \
    $(FREERTOS_DIR)/queue.c \
    $(FREERTOS_DIR)/list.c \
    $(FREERTOS_DIR)/timers.c \
    $(FREERTOS_DIR)/event_groups.c \
    $(FREERTOS_DIR)/stream_buffer.c \
    $(FREERTOS_DIR)/portable/GCC/ARM_CM3/port.c \
    $(FREERTOS_DIR)/portable/MemMang/heap_4.c \
    $(TINYUSB_DIR)/src/tusb.c \
    $(TINYUSB_DIR)/src/common/tusb_fifo.c \
    $(TINYUSB_DIR)/src/device/usbd.c \
    $(TINYUSB_DIR)/src/class/cdc/cdc_device.c \
    $(TINYUSB_DIR)/src/portable/synopsys/dwc2/dcd_dwc2.c \
    $(TINYUSB_DIR)/src/portable/synopsys/dwc2/dwc2_common.c \
    $(LITTLEFS_DIR)/lfs.c \
    $(LITTLEFS_DIR)/lfs_util.c \
    $(LWIP_DIR)/src/core/init.c \
    $(LWIP_DIR)/src/core/def.c \
    $(LWIP_DIR)/src/core/dns.c \
    $(LWIP_DIR)/src/core/inet_chksum.c \
    $(LWIP_DIR)/src/core/ip.c \
    $(LWIP_DIR)/src/core/mem.c \
    $(LWIP_DIR)/src/core/memp.c \
    $(LWIP_DIR)/src/core/netif.c \
    $(LWIP_DIR)/src/core/pbuf.c \
    $(LWIP_DIR)/src/core/raw.c \
    $(LWIP_DIR)/src/core/stats.c \
    $(LWIP_DIR)/src/core/sys.c \
    $(LWIP_DIR)/src/core/tcp.c \
    $(LWIP_DIR)/src/core/tcp_in.c \
    $(LWIP_DIR)/src/core/tcp_out.c \
    $(LWIP_DIR)/src/core/timeouts.c \
    $(LWIP_DIR)/src/core/udp.c \
    $(LWIP_DIR)/src/core/ipv4/acd.c \
    $(LWIP_DIR)/src/core/ipv4/dhcp.c \
    $(LWIP_DIR)/src/core/ipv4/etharp.c \
    $(LWIP_DIR)/src/core/ipv4/icmp.c \
    $(LWIP_DIR)/src/core/ipv4/ip4.c \
    $(LWIP_DIR)/src/core/ipv4/ip4_addr.c \
    $(LWIP_DIR)/src/core/ipv4/ip4_frag.c \
    $(LWIP_DIR)/src/api/api_lib.c \
    $(LWIP_DIR)/src/api/api_msg.c \
    $(LWIP_DIR)/src/api/err.c \
    $(LWIP_DIR)/src/api/netbuf.c \
    $(LWIP_DIR)/src/api/netdb.c \
    $(LWIP_DIR)/src/api/netifapi.c \
    $(LWIP_DIR)/src/api/sockets.c \
    $(LWIP_DIR)/src/api/tcpip.c \
    $(LWIP_DIR)/src/netif/ethernet.c

APP_OBJS     := $(patsubst %.c,$(BUILD_DIR)/app/%.o,$(APP_C_SRCS)) \
                $(patsubst %.cpp,$(BUILD_DIR)/app/%.o,$(APP_CXX_SRCS))
GEN_OBJS     := $(patsubst $(GEN_DIR)/%.c,$(BUILD_DIR)/gen/%.o,$(GEN_C_SRCS))
CORE_OBJS    := $(patsubst $(ROOT_DIR)/src/%.cpp,$(BUILD_DIR)/core/%.o,$(CORE_CXX_SRCS))
VENDOR_OBJS  := $(BUILD_DIR)/vendor/startup_stm32f205xx.o \
                $(patsubst $(DEPS_DIR)/%.c,$(BUILD_DIR)/vendor/%.o,$(VENDOR_C_SRCS))

.PHONY: all deps clean backup-dct flash-dfu

all: $(TARGET_BIN)

deps:
	"$(ROOT_DIR)/scripts/setup-freertos-deps.sh"

$(GEN_DIR)/bcm43362_fw.c $(GEN_DIR)/bcm43362_nvram.c: scripts/extract-bcm43362-assets.py
	python3 scripts/extract-bcm43362-assets.py "$(ROOT_DIR)" "$(GEN_DIR)"

$(TARGET_BIN): $(TARGET_ELF) scripts/pack-p1-mono.py
	"$(OBJCOPY)" -O binary "$(TARGET_ELF)" "$(TARGET_RAW)"
	python3 scripts/pack-p1-mono.py "$(TARGET_RAW)" "$(TARGET_BIN)"
	"$(SIZE)" "$(TARGET_ELF)"

$(TARGET_ELF): $(APP_OBJS) $(GEN_OBJS) $(CORE_OBJS) $(VENDOR_OBJS) $(LINKER_LD)
	@mkdir -p "$(dir $@)"
	"$(CXX)" $(LDFLAGS) -o "$@" $(APP_OBJS) $(GEN_OBJS) $(CORE_OBJS) $(VENDOR_OBJS)

$(BUILD_DIR)/gen/%.o: $(GEN_DIR)/%.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(CFLAGS) -c "$<" -o "$@"

$(BUILD_DIR)/app/%.o: %.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(CFLAGS) -Werror -c "$<" -o "$@"

$(BUILD_DIR)/app/%.o: %.cpp
	@mkdir -p "$(dir $@)"
	"$(CXX)" $(CXXFLAGS) -Werror -c "$<" -o "$@"

$(BUILD_DIR)/core/%.o: $(ROOT_DIR)/src/%.cpp
	@mkdir -p "$(dir $@)"
	"$(CXX)" $(CXXFLAGS) -Werror -c "$<" -o "$@"

$(BUILD_DIR)/vendor/startup_stm32f205xx.o: $(STARTUP_ASM)
	@mkdir -p "$(dir $@)"
	"$(CC)" $(ASFLAGS) -c "$<" -o "$@"

$(BUILD_DIR)/vendor/%.o: $(DEPS_DIR)/%.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(CFLAGS) -Wno-unused-parameter -c "$<" -o "$@"

backup-dct:
	@mkdir -p "$(BUILD_DIR)"
	dfu-util -d 2b04:d008 -a 0 -s 0x08004000:0x8000 -U "$(BUILD_DIR)/p1-dct-backup.bin"
	@echo "==> Saved P1 DCT backup to $(BUILD_DIR)/p1-dct-backup.bin"

flash-dfu: $(TARGET_BIN)
	dfu-util -d 2b04:d008 -a 0 -s 0x08020000:leave -D "$(TARGET_BIN)"

clean:
	rm -rf "$(BUILD_DIR)"
