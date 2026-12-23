#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
PROJECT_NAME="Skalea"
BUNDLE_ID="org.skalea.Skalea"
MODULE_VERSION="1.0.33"
BUILD_DIR="${ROOT_DIR}/build"
MACKERNELSDK_DIR="${ROOT_DIR}/MacKernelSDK"
LILU_KEXT_DIR="${ROOT_DIR}/Lilu.kext"

MACKERNELSDK_REPO="${MACKERNELSDK_REPO:-https://github.com/acidanthera/MacKernelSDK.git}"
LILU_VERSION="${LILU_VERSION:-latest}"
TMP_DIR=""

cleanup() {
	if [ -n "${TMP_DIR}" ] && [ -d "${TMP_DIR}" ]; then
		rm -rf "${TMP_DIR}"
	fi
}
trap cleanup EXIT

log() { printf '[build] %s\n' "$*"; }
die() { printf '[build] ERROR: %s\n' "$*" >&2; exit 1; }

fetch_mackernelsdk() {
	if [ -d "${MACKERNELSDK_DIR}/Headers" ]; then
		log "MacKernelSDK already present"
		return
	fi
	log "Cloning MacKernelSDK..."
	rm -rf "${MACKERNELSDK_DIR}"
	git clone --depth 1 "${MACKERNELSDK_REPO}" "${MACKERNELSDK_DIR}"
}

resolve_lilu_debug_url() {
	if [ "${LILU_VERSION}" != "latest" ]; then
		printf 'https://github.com/acidanthera/Lilu/releases/download/%s/Lilu-%s-DEBUG.zip\n' "${LILU_VERSION}" "${LILU_VERSION}"
		return
	fi
	local api_json url
	api_json="$(curl -fsSL "https://api.github.com/repos/acidanthera/Lilu/releases/latest")"
	url="$(printf '%s\n' "${api_json}" | grep -Eo 'https://github\.com/acidanthera/Lilu/releases/download/[^"]+-DEBUG\.zip' | head -n 1 || true)"
	[ -n "${url}" ] || die "Failed to resolve latest Lilu DEBUG URL"
	printf '%s\n' "${url}"
}

fetch_lilu_debug() {
	if [ -f "${LILU_KEXT_DIR}/Contents/Resources/Headers/kern_api.hpp" ]; then
		log "Debug Lilu.kext already present"
		return
	fi
	local url zip_path
	url="$(resolve_lilu_debug_url)"
	TMP_DIR="$(mktemp -d)"
	zip_path="${TMP_DIR}/Lilu-DEBUG.zip"
	log "Downloading Debug Lilu from ${url}..."
	curl -fsSL "${url}" -o "${zip_path}"
	unzip -q "${zip_path}" -d "${TMP_DIR}/extracted"
	[ -d "${TMP_DIR}/extracted/Lilu.kext" ] || die "Downloaded Lilu archive missing Lilu.kext"
	rm -rf "${LILU_KEXT_DIR}"
	mv "${TMP_DIR}/extracted/Lilu.kext" "${LILU_KEXT_DIR}"
	rm -rf "${TMP_DIR}"
	TMP_DIR=""
}

build_config() {
	local config="$1"
	local out_dir="${BUILD_DIR}/${config}"
	local obj_dir="${BUILD_DIR}/Intermediates/clt-${config}"
	local kext_dir="${out_dir}/${PROJECT_NAME}.kext"
	local macos_dir="${kext_dir}/Contents/MacOS"
	local bin_path="${macos_dir}/${PROJECT_NAME}"
	local info_c="${obj_dir}/${PROJECT_NAME}_info.c"

	plutil -lint "${ROOT_DIR}/Resources/Info.plist" >/dev/null
	fetch_mackernelsdk
	fetch_lilu_debug

	log "Building ${PROJECT_NAME}.kext (${config}, x86_64)..."
	rm -rf "${kext_dir}" "${obj_dir}"
	mkdir -p "${macos_dir}" "${obj_dir}"

	cat > "${info_c}" <<EOF
#include <mach/mach_types.h>

extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);
extern kern_return_t ${PROJECT_NAME}_kern_start(kmod_info_t *ki, void *data);
extern kern_return_t ${PROJECT_NAME}_kern_stop(kmod_info_t *ki, void *data);

__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(${BUNDLE_ID}, "${MODULE_VERSION}", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = ${PROJECT_NAME}_kern_start;
__private_extern__ kmod_stop_func_t *_antimain = ${PROJECT_NAME}_kern_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
EOF

	local common_flags=(
		-arch x86_64
		-mkernel
		-fno-builtin
		-fno-common
		-DKERNEL
		-DKERNEL_PRIVATE
		-DDRIVER_PRIVATE
		-DAPPLE
		-DNeXT
		-DMODULE_VERSION="${MODULE_VERSION}"
		-DPRODUCT_NAME="${PROJECT_NAME}"
		-DLILU_CUSTOM_IOKIT_INIT=1
		-mmacosx-version-min=26.0
		-isystem "${MACKERNELSDK_DIR}/Headers"
		-isystem "${LILU_KEXT_DIR}/Contents/Resources"
		-I "${ROOT_DIR}/src"
		-Wall
		-Wextra
		-Wno-unused-parameter
		-Werror
	)

	local mode_flags=()
	if [ "${config}" = "Debug" ]; then
		mode_flags=(-DDEBUG=1 -O0 -g)
	else
		mode_flags=(-Os)
	fi

	local objs=()
	local info_obj="${obj_dir}/${PROJECT_NAME}_info.o"
	clang -std=gnu11 "${common_flags[@]}" "${mode_flags[@]}" -c "${info_c}" -o "${info_obj}"
	objs+=("${info_obj}")

	local cpp_sources=(
		"${LILU_KEXT_DIR}/Contents/Resources/Library/plugin_start.cpp"
		"${ROOT_DIR}/src/kern_start.cpp"
		"${ROOT_DIR}/src/kern_plugin.cpp"
	)

	local src base obj
	for src in "${cpp_sources[@]}"; do
		base="$(basename "${src}" .cpp)"
		obj="${obj_dir}/${base}.o"
		clang++ -std=gnu++14 -fapple-kext -fno-exceptions -fno-rtti "${common_flags[@]}" "${mode_flags[@]}" -c "${src}" -o "${obj}"
		objs+=("${obj}")
	done

	clang++ \
		-arch x86_64 \
		-mkernel \
		-nostdlib \
		-Xlinker -kext \
		-L"${MACKERNELSDK_DIR}/Library/x86_64" \
		-mmacosx-version-min=26.0 \
		"${objs[@]}" \
		-lkmod \
		-o "${bin_path}"

	if [ "${config}" = "Release" ]; then
		strip -x "${bin_path}"
	fi

	sed \
		-e "s/\$(EXECUTABLE_NAME)/${PROJECT_NAME}/g" \
		-e "s/\$(PRODUCT_BUNDLE_IDENTIFIER)/${BUNDLE_ID}/g" \
		-e "s/\$(PRODUCT_NAME:rfc1034identifier)/${PROJECT_NAME}/g" \
		-e "s/\$(PRODUCT_NAME)/${PROJECT_NAME}/g" \
		-e "s/\$(MODULE_VERSION)/${MODULE_VERSION}/g" \
		"${ROOT_DIR}/Resources/Info.plist" > "${kext_dir}/Contents/Info.plist"

	plutil -lint "${kext_dir}/Contents/Info.plist" >/dev/null
	log "Built ${kext_dir}"
}

cmd="${1:-Release}"
case "${cmd}" in
	debug|Debug) build_config "Debug" ;;
	release|Release) build_config "Release" ;;
	all) build_config "Debug"; build_config "Release" ;;
	*) die "Usage: $0 [Debug|Release|all]" ;;
esac
