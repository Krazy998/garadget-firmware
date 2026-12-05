#!/usr/bin/env bash
# Downloads pinned, upstream FreeRTOS V11.3.3 + STM32F2 CMSIS/HAL + TinyUSB
# dependencies into .toolchain/freertos/ (gitignored).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DEPS_DIR="${ROOT_DIR}/.toolchain/freertos"

# Pinned latest upstream releases & verified 40-char commit SHAs
FREERTOS_TAG="V11.3.3"
FREERTOS_COMMIT="89592801dd8b73329a7583719b7e3567b50910e5"

CMSIS_CORE_TAG="v5.9.0_20250520"
CMSIS_CORE_COMMIT="b7487de1303e2eb77c402432e368691e9dcfb5f0"

CMSIS_F2_TAG="v2.2.6"
CMSIS_F2_COMMIT="30e6e50fb0bfc4456a468d74fc87b36465abaa5b"

HAL_F2_TAG="v1.2.9"
HAL_F2_COMMIT="e8036d4ebb349a8d8df3da2b5f78ee52ff8ebcd6"

TINYUSB_TAG="0.21.0"
TINYUSB_COMMIT="dae3f9a366bfcddbf9dcf1b48d7500286a849539"

LITTLEFS_TAG="v2.11.3"
LITTLEFS_COMMIT="6cb4e86540eca0d9ba62500a298385c9d863c8be"

LWIP_TAG="STABLE-2_2_1_RELEASE"
LWIP_COMMIT="77dcd25a72509eb83f72b033d219b1d40cd8eb95"

MBEDTLS_TAG="v3.6.8"
MBEDTLS_COMMIT="82e69999f91126589a28b70dd75b69fbcabe2711"

TMP_DIRS=()
cleanup() {
    for d in "${TMP_DIRS[@]:-}"; do
        if [[ -n "${d}" && -d "${d}" ]]; then
            rm -rf "${d}"
        fi
    done
}
trap cleanup EXIT

mkdir -p "${DEPS_DIR}"

clone_pinned() {
    local name="$1"
    local url="$2"
    local tag="$3"
    local expected_commit="$4"
    local dest="${DEPS_DIR}/${name}"
    local marker="${dest}/.cloned_${expected_commit}"

    if [[ -f "${marker}" ]]; then
        echo "==> ${name} (${tag}) already present"
        return 0
    fi

    echo "==> Fetching ${name} ${tag} (${expected_commit:0:12})..."
    local tmp="${dest}.tmp.$$"
    TMP_DIRS+=("${tmp}")
    rm -rf "${tmp}"

    git -c http.sslVersion=tlsv1.2 clone --depth 1 --branch "${tag}" --single-branch "${url}" "${tmp}"
    local actual_commit
    actual_commit="$(git -C "${tmp}" rev-parse HEAD)"
    if [[ "${actual_commit}" != "${expected_commit}" ]]; then
        echo "ERROR: ${name} ${tag} commit mismatch: got ${actual_commit}, expected ${expected_commit}" >&2
        exit 1
    fi

    touch "${tmp}/.cloned_${expected_commit}"
    rm -rf "${dest}"
    mv "${tmp}" "${dest}"
    echo "==> Verified ${name} ${tag} (${actual_commit})"
}

clone_pinned "FreeRTOS-Kernel"     "https://github.com/FreeRTOS/FreeRTOS-Kernel.git"              "${FREERTOS_TAG}"   "${FREERTOS_COMMIT}"
clone_pinned "cmsis-core"          "https://github.com/STMicroelectronics/cmsis-core.git"         "${CMSIS_CORE_TAG}" "${CMSIS_CORE_COMMIT}"
clone_pinned "cmsis-device-f2"     "https://github.com/STMicroelectronics/cmsis-device-f2.git"    "${CMSIS_F2_TAG}"   "${CMSIS_F2_COMMIT}"
clone_pinned "stm32f2xx-hal-driver" "https://github.com/STMicroelectronics/stm32f2xx-hal-driver.git" "${HAL_F2_TAG}"  "${HAL_F2_COMMIT}"
clone_pinned "tinyusb"             "https://github.com/hathach/tinyusb.git"                       "${TINYUSB_TAG}"    "${TINYUSB_COMMIT}"
clone_pinned "littlefs"            "https://github.com/littlefs-project/littlefs.git"             "${LITTLEFS_TAG}"   "${LITTLEFS_COMMIT}"
clone_pinned "lwip"                "https://github.com/lwip-tcpip/lwip.git"                       "${LWIP_TAG}"       "${LWIP_COMMIT}"
clone_pinned "mbedtls"             "https://github.com/Mbed-TLS/mbedtls.git"                      "${MBEDTLS_TAG}"    "${MBEDTLS_COMMIT}"

echo ""
echo "==> FreeRTOS dependencies ready in ${DEPS_DIR}"
echo "    Build Phase 0 firmware with: make -C freertos"
