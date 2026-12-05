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
MBEDTLS_DIR  := $(DEPS_DIR)/mbedtls

CC           := $(TOOLCHAIN)/arm-none-eabi-gcc
CXX          := $(TOOLCHAIN)/arm-none-eabi-g++
OBJCOPY      := $(TOOLCHAIN)/arm-none-eabi-objcopy
SIZE         := $(TOOLCHAIN)/arm-none-eabi-size

BUILD_DIR    := build
BOOT_ELF     := $(BUILD_DIR)/garadget-boot.elf
BOOT_RAW     := $(BUILD_DIR)/garadget-boot.raw.bin
BOOT_BIN     := $(BUILD_DIR)/garadget-boot.bin
BOOT_MAP     := $(BUILD_DIR)/garadget-boot.map
BOOT_LD      := boot/stm32f205_p1_boot.ld

TARGET_ELF   := $(BUILD_DIR)/garadget-app.elf
TARGET_RAW   := $(BUILD_DIR)/garadget-app.raw.bin
TARGET_OTA   := $(BUILD_DIR)/garadget-ota.bin
TARGET_BIN   := $(BUILD_DIR)/garadget-freertos.bin
TARGET_MAP   := $(BUILD_DIR)/garadget-app.map
LINKER_LD    := linker/stm32f205_p1_app.ld

GARADGET_RELEASE_CHANNEL ?= Stable

CPU_FLAGS    := -mcpu=cortex-m3 -mthumb -mfloat-abi=soft
DEFS         := -DSTM32F205xx -DUSE_HAL_DRIVER -DHSE_VALUE=26000000U \
                -DGARADGET_FREERTOS \
                -DGARADGET_RELEASE_CHANNEL_STR='"$(GARADGET_RELEASE_CHANNEL)"' \
                $(if $(strip $(GARADGET_FW_VERSION)),-DGARADGET_FW_VERSION_STR='"$(GARADGET_FW_VERSION)"',) \
                -DMBEDTLS_CONFIG_FILE='"garadget_mbedtls_config.h"' \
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
    -I$(LWIP_DIR)/src/include \
    -I$(MBEDTLS_DIR)/include \
    -I$(MBEDTLS_DIR)/library

COMMON_FLAGS := $(CPU_FLAGS) $(DEFS) $(INCLUDES) \
                -Os -g -ffunction-sections -fdata-sections \
                -Wall -Wextra

CFLAGS       := $(COMMON_FLAGS) -std=gnu11
CXXFLAGS     := $(COMMON_FLAGS) -std=gnu++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics
ASFLAGS      := $(CPU_FLAGS) -g

LDFLAGS      := $(CPU_FLAGS) -T$(LINKER_LD) -Wl,--gc-sections \
                -Wl,-Map=$(TARGET_MAP) --specs=nano.specs --specs=nosys.specs

# Bare-metal Stage-2 OTA Swap Bootloader (Sector 5 @ 0x08020000, no FreeRTOS)
BOOT_DEFS    := -DSTM32F205xx -DUSE_HAL_DRIVER -DHSE_VALUE=26000000U \
                -DGARADGET_BOOTLOADER -DP1_APP_FLASH_BASE=0x08020000UL
BOOT_INCS    := -Iinclude -I$(CMSIS_CORE)/Include -I$(CMSIS_F2)/Include -I$(HAL_F2)/Inc
BOOT_CFLAGS  := $(CPU_FLAGS) $(BOOT_DEFS) $(BOOT_INCS) -Os -g \
                -ffunction-sections -fdata-sections -Wall -Wextra -std=gnu11
BOOT_LDFLAGS := $(CPU_FLAGS) -T$(BOOT_LD) -Wl,--gc-sections \
                -Wl,-Map=$(BOOT_MAP) --specs=nano.specs --specs=nosys.specs

BOOT_APP_SRCS := \
    boot/boot_main.c \
    src/module_info.c \
    src/sflash_p1.c

BOOT_VENDOR_SRCS := \
    $(CMSIS_F2)/Source/Templates/system_stm32f2xx.c \
    $(HAL_F2)/Src/stm32f2xx_hal.c \
    $(HAL_F2)/Src/stm32f2xx_hal_cortex.c \
    $(HAL_F2)/Src/stm32f2xx_hal_flash.c \
    $(HAL_F2)/Src/stm32f2xx_hal_flash_ex.c \
    $(HAL_F2)/Src/stm32f2xx_hal_gpio.c \
    $(HAL_F2)/Src/stm32f2xx_hal_pwr.c \
    $(HAL_F2)/Src/stm32f2xx_hal_rcc.c \
    $(HAL_F2)/Src/stm32f2xx_hal_spi.c

BOOT_OBJS := $(BUILD_DIR)/boot/startup_stm32f205xx.o \
             $(patsubst %.c,$(BUILD_DIR)/boot/app/%.o,$(BOOT_APP_SRCS)) \
             $(patsubst $(DEPS_DIR)/%.c,$(BUILD_DIR)/boot/vendor/%.o,$(BOOT_VENDOR_SRCS))

# Application sources (strict -Werror, linked at 0x08040000)
APP_C_SRCS   := \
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
    src/ota_p1.cpp \
    src/hal_p1_door.cpp \
    src/net/net_p1.cpp \
    src/net/softap_srv_p1.cpp \
    src/net/tls_p1.cpp \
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
    $(LWIP_DIR)/src/netif/ethernet.c \
    $(MBEDTLS_DIR)/library/aes.c \
    $(MBEDTLS_DIR)/library/asn1parse.c \
    $(MBEDTLS_DIR)/library/asn1write.c \
    $(MBEDTLS_DIR)/library/base64.c \
    $(MBEDTLS_DIR)/library/bignum.c \
    $(MBEDTLS_DIR)/library/bignum_core.c \
    $(MBEDTLS_DIR)/library/bignum_mod.c \
    $(MBEDTLS_DIR)/library/bignum_mod_raw.c \
    $(MBEDTLS_DIR)/library/block_cipher.c \
    $(MBEDTLS_DIR)/library/chacha20.c \
    $(MBEDTLS_DIR)/library/chachapoly.c \
    $(MBEDTLS_DIR)/library/cipher.c \
    $(MBEDTLS_DIR)/library/cipher_wrap.c \
    $(MBEDTLS_DIR)/library/constant_time.c \
    $(MBEDTLS_DIR)/library/ctr_drbg.c \
    $(MBEDTLS_DIR)/library/ecdh.c \
    $(MBEDTLS_DIR)/library/ecdsa.c \
    $(MBEDTLS_DIR)/library/ecp.c \
    $(MBEDTLS_DIR)/library/ecp_curves.c \
    $(MBEDTLS_DIR)/library/ecp_curves_new.c \
    $(MBEDTLS_DIR)/library/entropy.c \
    $(MBEDTLS_DIR)/library/entropy_poll.c \
    $(MBEDTLS_DIR)/library/gcm.c \
    $(MBEDTLS_DIR)/library/hkdf.c \
    $(MBEDTLS_DIR)/library/md.c \
    $(MBEDTLS_DIR)/library/mps_reader.c \
    $(MBEDTLS_DIR)/library/oid.c \
    $(MBEDTLS_DIR)/library/pem.c \
    $(MBEDTLS_DIR)/library/pk.c \
    $(MBEDTLS_DIR)/library/pk_ecc.c \
    $(MBEDTLS_DIR)/library/pk_wrap.c \
    $(MBEDTLS_DIR)/library/pkparse.c \
    $(MBEDTLS_DIR)/library/pkwrite.c \
    $(MBEDTLS_DIR)/library/platform.c \
    $(MBEDTLS_DIR)/library/platform_util.c \
    $(MBEDTLS_DIR)/library/poly1305.c \
    $(MBEDTLS_DIR)/library/psa_crypto.c \
    $(MBEDTLS_DIR)/library/psa_crypto_aead.c \
    $(MBEDTLS_DIR)/library/psa_crypto_cipher.c \
    $(MBEDTLS_DIR)/library/psa_crypto_client.c \
    $(MBEDTLS_DIR)/library/psa_crypto_driver_wrappers_no_static.c \
    $(MBEDTLS_DIR)/library/psa_crypto_ecp.c \
    $(MBEDTLS_DIR)/library/psa_crypto_hash.c \
    $(MBEDTLS_DIR)/library/psa_crypto_mac.c \
    $(MBEDTLS_DIR)/library/psa_crypto_random.c \
    $(MBEDTLS_DIR)/library/psa_crypto_rsa.c \
    $(MBEDTLS_DIR)/library/psa_crypto_slot_management.c \
    $(MBEDTLS_DIR)/library/psa_util.c \
    $(MBEDTLS_DIR)/library/rsa.c \
    $(MBEDTLS_DIR)/library/rsa_alt_helpers.c \
    $(MBEDTLS_DIR)/library/sha256.c \
    $(MBEDTLS_DIR)/library/sha512.c \
    $(MBEDTLS_DIR)/library/ssl_ciphersuites.c \
    $(MBEDTLS_DIR)/library/ssl_client.c \
    $(MBEDTLS_DIR)/library/ssl_msg.c \
    $(MBEDTLS_DIR)/library/ssl_ticket.c \
    $(MBEDTLS_DIR)/library/ssl_tls.c \
    $(MBEDTLS_DIR)/library/ssl_tls12_client.c \
    $(MBEDTLS_DIR)/library/ssl_tls12_server.c \
    $(MBEDTLS_DIR)/library/ssl_tls13_client.c \
    $(MBEDTLS_DIR)/library/ssl_tls13_generic.c \
    $(MBEDTLS_DIR)/library/ssl_tls13_keys.c \
    $(MBEDTLS_DIR)/library/ssl_tls13_server.c \
    $(MBEDTLS_DIR)/library/x509.c \
    $(MBEDTLS_DIR)/library/x509_create.c \
    $(MBEDTLS_DIR)/library/x509_crt.c \
    $(MBEDTLS_DIR)/library/x509write.c \
    $(MBEDTLS_DIR)/library/x509write_crt.c

APP_OBJS     := $(patsubst %.c,$(BUILD_DIR)/app/%.o,$(APP_C_SRCS)) \
                $(patsubst %.cpp,$(BUILD_DIR)/app/%.o,$(APP_CXX_SRCS))
GEN_OBJS     := $(patsubst $(GEN_DIR)/%.c,$(BUILD_DIR)/gen/%.o,$(GEN_C_SRCS))
CORE_OBJS    := $(patsubst $(ROOT_DIR)/src/%.cpp,$(BUILD_DIR)/core/%.o,$(CORE_CXX_SRCS))
VENDOR_OBJS  := $(BUILD_DIR)/vendor/startup_stm32f205xx.o \
                $(patsubst $(DEPS_DIR)/%.c,$(BUILD_DIR)/vendor/%.o,$(VENDOR_C_SRCS))

.PHONY: all deps clean backup-dct flash-dfu ota

all: $(TARGET_BIN) $(TARGET_OTA)

deps:
	"$(ROOT_DIR)/scripts/setup-freertos-deps.sh"

$(GEN_DIR)/bcm43362_fw.c $(GEN_DIR)/bcm43362_nvram.c: scripts/extract-bcm43362-assets.py
	python3 scripts/extract-bcm43362-assets.py "$(ROOT_DIR)" "$(GEN_DIR)"

# Stage-2 OTA Swap Bootloader (Sector 5, packed with Particle CRC32)
$(BOOT_BIN): $(BOOT_ELF) scripts/pack-p1-mono.py
	"$(OBJCOPY)" -O binary "$(BOOT_ELF)" "$(BOOT_RAW)"
	python3 scripts/pack-p1-mono.py "$(BOOT_RAW)" "$(BOOT_BIN)"
	"$(SIZE)" "$(BOOT_ELF)"

$(BOOT_ELF): $(BOOT_OBJS) $(BOOT_LD)
	@mkdir -p "$(dir $@)"
	"$(CC)" $(BOOT_LDFLAGS) -o "$@" $(BOOT_OBJS)

$(BUILD_DIR)/boot/startup_stm32f205xx.o: $(STARTUP_ASM)
	@mkdir -p "$(dir $@)"
	"$(CC)" $(ASFLAGS) -c "$<" -o "$@"

$(BUILD_DIR)/boot/app/%.o: %.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(BOOT_CFLAGS) -Werror -c "$<" -o "$@"

$(BUILD_DIR)/boot/vendor/%.o: $(DEPS_DIR)/%.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(BOOT_CFLAGS) -Wno-unused-parameter -c "$<" -o "$@"

# Combined USB DFU image (boot + app) & wireless HTTPS OTA package (garadget-ota.bin)
$(TARGET_BIN): $(BOOT_BIN) $(TARGET_ELF) scripts/pack-p1-ota.py $(ROOT_DIR)/src/version.h
	"$(OBJCOPY)" -O binary "$(TARGET_ELF)" "$(TARGET_RAW)"
	python3 scripts/pack-p1-ota.py "$(BOOT_BIN)" "$(TARGET_RAW)" "$(ROOT_DIR)/src/version.h" "$(TARGET_OTA)" "$(TARGET_BIN)"
	"$(SIZE)" "$(TARGET_ELF)"

$(TARGET_OTA): $(TARGET_BIN)
	@test -f "$(TARGET_OTA)"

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

# Compile hot-path mbedTLS crypto primitives with -O3 for 2-3x faster Cortex-M3 TLS handshakes
CRYPTO_FAST_OBJS := \
    $(BUILD_DIR)/vendor/mbedtls/library/bignum.o \
    $(BUILD_DIR)/vendor/mbedtls/library/bignum_core.o \
    $(BUILD_DIR)/vendor/mbedtls/library/bignum_mod.o \
    $(BUILD_DIR)/vendor/mbedtls/library/bignum_mod_raw.o \
    $(BUILD_DIR)/vendor/mbedtls/library/ecp.o \
    $(BUILD_DIR)/vendor/mbedtls/library/ecp_curves.o \
    $(BUILD_DIR)/vendor/mbedtls/library/ecp_curves_new.o \
    $(BUILD_DIR)/vendor/mbedtls/library/ecdh.o \
    $(BUILD_DIR)/vendor/mbedtls/library/ecdsa.o \
    $(BUILD_DIR)/vendor/mbedtls/library/chacha20.o \
    $(BUILD_DIR)/vendor/mbedtls/library/poly1305.o \
    $(BUILD_DIR)/vendor/mbedtls/library/chachapoly.o \
    $(BUILD_DIR)/vendor/mbedtls/library/sha256.o \
    $(BUILD_DIR)/vendor/mbedtls/library/sha512.o

$(CRYPTO_FAST_OBJS): $(BUILD_DIR)/vendor/%.o: $(DEPS_DIR)/%.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(subst -Os,-O3,$(CFLAGS)) -Wno-unused-parameter -c "$<" -o "$@"

$(BUILD_DIR)/vendor/%.o: $(DEPS_DIR)/%.c
	@mkdir -p "$(dir $@)"
	"$(CC)" $(CFLAGS) -Wno-unused-parameter -c "$<" -o "$@"

backup-dct:
	@mkdir -p "$(BUILD_DIR)"
	dfu-util -d 2b04:d008 -a 0 -s 0x08004000:0x8000 -U "$(BUILD_DIR)/p1-dct-backup.bin"
	@echo "==> Saved P1 DCT backup to $(BUILD_DIR)/p1-dct-backup.bin"

flash-dfu: $(TARGET_BIN)
	dfu-util -d 2b04:d008 -a 0 -s 0x08020000:leave -D "$(TARGET_BIN)"

ifeq ($(filter ota,$(MAKECMDGOALS)),ota)
  ifeq ($(strip $(HOST)),)
    $(error Usage: make -C freertos ota HOST=<ip> [GARADGET_OTA_PASS=<pw> or interactive prompt])
  endif
  ifneq ($(strip $(PASS)),)
    export GARADGET_OTA_PASS := $(PASS)
  endif
endif

ota: $(TARGET_OTA)
	@test -n "$(HOST)" || (echo "Usage: make -C freertos ota HOST=<ip> (prompts securely for password, or set GARADGET_OTA_PASS)" && exit 1)
	@echo "==> Streaming $(TARGET_OTA) over HTTPS to https://$(HOST)/api/ota/* ..."
	@python3 scripts/ota-upload.py "$(HOST)" "$(TARGET_OTA)"

clean:
	rm -rf "$(BUILD_DIR)"
