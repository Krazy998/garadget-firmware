#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLCHAIN_DIR="${ROOT_DIR}/.toolchain"
DEVICE_OS_VER="3.3.1"
# Pinned to the verified lightweight tag v3.3.1 commit SHA from:
#   git ls-remote --tags https://github.com/particle-iot/device-os.git v3.3.1 'v3.3.1^{}'
#   -> 754c9cde39c1b0f7fb3b4f7c2cdb97a1ed401a31  refs/tags/v3.3.1
DEVICE_OS_COMMIT="${DEVICE_OS_COMMIT:-754c9cde39c1b0f7fb3b4f7c2cdb97a1ed401a31}"
DEVICE_OS_DIR="${TOOLCHAIN_DIR}/deviceOS/${DEVICE_OS_VER}"
GCC_ARM_DIR="${TOOLCHAIN_DIR}/gcc-arm/10.2.1"
GCC_ARCHIVE_TMP="${TOOLCHAIN_DIR}/gcc-arm-10.2.1.tar.bz2.tmp"
OS_BIN_DIR="${TOOLCHAIN_DIR}/device-os-bins/${DEVICE_OS_VER}"

cleanup() {
  rm -rf "${DEVICE_OS_DIR}.tmp" "${GCC_ARM_DIR}.tmp" "${GCC_ARCHIVE_TMP}" "${OS_BIN_DIR}"/*.tmp
}
trap cleanup EXIT

mkdir -p "$(dirname "${DEVICE_OS_DIR}")" "$(dirname "${GCC_ARM_DIR}")" "${OS_BIN_DIR}"

# 1. Clone official Particle Device OS 3.3.1 source & build system (shallow + submodules)
if [ ! -f "${DEVICE_OS_DIR}/.cloned" ]; then
  rm -rf "${DEVICE_OS_DIR}.tmp"
  echo "==> Cloning Particle Device OS v${DEVICE_OS_VER}..."
  git -c http.sslVersion=tlsv1.2 clone --depth 1 --branch "v${DEVICE_OS_VER}" \
    --recurse-submodules --shallow-submodules \
    https://github.com/particle-iot/device-os.git "${DEVICE_OS_DIR}.tmp"
  if [ -n "${DEVICE_OS_COMMIT}" ]; then
    ACTUAL_SHA="$(git -C "${DEVICE_OS_DIR}.tmp" rev-parse HEAD)"
    if [ "${ACTUAL_SHA}" != "${DEVICE_OS_COMMIT}" ]; then
      echo "Device OS commit mismatch: expected ${DEVICE_OS_COMMIT}, got ${ACTUAL_SHA}" >&2
      exit 1
    fi
  else
    ACTUAL_TAG="$(git -C "${DEVICE_OS_DIR}.tmp" describe --tags --exact-match HEAD 2>/dev/null || true)"
    if [ "${ACTUAL_TAG}" != "v${DEVICE_OS_VER}" ]; then
      echo "Device OS tag mismatch: expected v${DEVICE_OS_VER}, got ${ACTUAL_TAG:-<none>}" >&2
      exit 1
    fi
  fi
  touch "${DEVICE_OS_DIR}.tmp/.cloned"
  rm -rf "${DEVICE_OS_DIR}"
  mv "${DEVICE_OS_DIR}.tmp" "${DEVICE_OS_DIR}"
fi

# 2. Download official Device OS 3.3.1 pre-built P1 system parts + bootloader (for offline DFU flashing)
for ENTRY in \
  "p1-bootloader%403.3.1%2Blto.bin|p1-bootloader@3.3.1+lto.bin|2aa68fd341036fb999ce3c4f2881c252dd874e29ed8b81fbcba59be0bc3ab479" \
  "p1-system-part1%403.3.1.bin|p1-system-part1@3.3.1.bin|88b7c36fbdfabb5fe712e991e7ff17c6a9b858c77baebede62a64c865a6e26eb" \
  "p1-system-part2%403.3.1.bin|p1-system-part2@3.3.1.bin|19f2f39cdacb465fc3021066eb081cf937b167b4cdee30c28c19fd6851b8615c"; do
  IFS='|' read -r URL_NAME OUT_NAME EXPECTED_SHA <<< "${ENTRY}"
  if [ ! -f "${OS_BIN_DIR}/${OUT_NAME}" ]; then
    echo "==> Downloading ${OUT_NAME}..."
    curl -fL --proto '=https' --tlsv1.2 --retry 3 -o "${OS_BIN_DIR}/${OUT_NAME}.tmp" \
      "https://github.com/particle-iot/device-os/releases/download/v${DEVICE_OS_VER}/${URL_NAME}"
    echo "${EXPECTED_SHA}  ${OS_BIN_DIR}/${OUT_NAME}.tmp" | sha256sum -c - >/dev/null
    mv -f "${OS_BIN_DIR}/${OUT_NAME}.tmp" "${OS_BIN_DIR}/${OUT_NAME}"
  fi
  echo "${EXPECTED_SHA}  ${OS_BIN_DIR}/${OUT_NAME}" | sha256sum -c - >/dev/null
done

# 3. Download official GNU Arm Embedded Toolchain 10-2020-q4-major (GCC 10.2.1)
if [ ! -x "${GCC_ARM_DIR}/bin/arm-none-eabi-gcc" ]; then
  ARCH="$(uname -m)"
  if [ "${ARCH}" = "x86_64" ]; then
    GCC_URL="https://developer.arm.com/-/media/Files/downloads/gnu-rm/10-2020q4/gcc-arm-none-eabi-10-2020-q4-major-x86_64-linux.tar.bz2"
    GCC_SHA256="21134caa478bbf5352e239fbc6e2da3038f8d2207e089efc96c3b55f1edcd618"
  elif [ "${ARCH}" = "aarch64" ]; then
    GCC_URL="https://developer.arm.com/-/media/Files/downloads/gnu-rm/10-2020q4/gcc-arm-none-eabi-10-2020-q4-major-aarch64-linux.tar.bz2"
    GCC_SHA256="343d8c812934fe5a904c73583a91edd812b1ac20636eb52de04135bb0f5cf36a"
  else
    echo "Unsupported host architecture: ${ARCH}" >&2
    exit 1
  fi
  echo "==> Downloading GNU Arm Embedded Toolchain 10.2.1 (${ARCH})..."
  curl -fL --proto '=https' --tlsv1.2 --retry 3 -o "${GCC_ARCHIVE_TMP}" "${GCC_URL}"
  echo "${GCC_SHA256}  ${GCC_ARCHIVE_TMP}" | sha256sum -c - >/dev/null
  echo "==> Extracting GCC ARM 10.2.1..."
  rm -rf "${GCC_ARM_DIR}.tmp"
  mkdir -p "${GCC_ARM_DIR}.tmp"
  tar -xjf "${GCC_ARCHIVE_TMP}" -C "${GCC_ARM_DIR}.tmp" --strip-components=1
  "${GCC_ARM_DIR}.tmp/bin/arm-none-eabi-gcc" --version >/dev/null
  rm -rf "${GCC_ARM_DIR}"
  mv "${GCC_ARM_DIR}.tmp" "${GCC_ARM_DIR}"
  rm -f "${GCC_ARCHIVE_TMP}"
fi

echo "==> Toolchain ready!"
echo "    Device OS: ${DEVICE_OS_DIR}"
echo "    GCC ARM:   $("${GCC_ARM_DIR}/bin/arm-none-eabi-gcc" --version | head -n 1)"
echo "    OS Bins:   ${OS_BIN_DIR}"
