#!/usr/bin/env bash
#
# make-sd-image.sh — Build a self-contained bootable MBR+FAT32 SD card image
# for bm-quake2 (Raspberry Pi 4/400/CM4 and Raspberry Pi 5/500/CM5, AArch64).
#
# Wraps third_party/circle-v3d/scripts/make-sd-image.sh and creates /baseq2
# (plus optional /firmware Wi-Fi blobs) inside the FAT32 partition without root.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
UPSTREAM_SCRIPT="${REPO_DIR}/third_party/circle-v3d/scripts/make-sd-image.sh"

if [[ ! -x "${UPSTREAM_SCRIPT}" ]]; then
	echo "Error: missing ${UPSTREAM_SCRIPT}. Run: git submodule update --init --recursive" >&2
	exit 1
fi

pick_kernel() {
	local out_path="$1"
	local root_path="$2"
	if [[ -f "${out_path}" ]]; then
		printf '%s\n' "${out_path}"
	else
		printf '%s\n' "${root_path}"
	fi
}

OUTPUT="${REPO_DIR}/out/bm-quake2-sd.img"
SIZE_MB=128
LABEL="BM_QUAKE2"
PI4_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel8-rpi4.img" "${REPO_DIR}/kernel8-rpi4.img")"
PI5_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel_2712.img" "${REPO_DIR}/kernel_2712.img")"
WIFI_FW_DIR=""
PASS_ARGS=()

usage() {
	cat <<EOF
Usage: $(basename "$0") [options]

Options:
  --output <path>          Output .img path (default: ${OUTPUT})
  --size-mb <N>            Image size in MiB, >= 64 (default: ${SIZE_MB})
  --firmware-dir <dir>     Directory with RPi boot firmware & DTBs (default: Circle boot/)
  --wifi-firmware <dir>    Optional directory containing Broadcom Wi-Fi blobs (brcmfmac4345*)
                           to embed into /firmware/
  --pi4-kernel <file>      Pi 4/400 AArch64 kernel image (default: ${PI4_KERNEL})
  --pi5-kernel <file>      Pi 5 AArch64 kernel image (default: ${PI5_KERNEL})
  --label <name>           FAT32 volume label, max 11 chars (default: ${LABEL})
  -h, --help               Show this help

Note: Game assets (baseq2/pak0.pak, baseq2/players/, optional baseq2/music/*.ogg)
are NOT bundled and must be copied into /baseq2/ on the SD card after flashing.
EOF
}

while [[ $# -gt 0 ]]; do
	case "$1" in
		--output)        OUTPUT="$2"; shift 2 ;;
		--size-mb)       SIZE_MB="$2"; shift 2 ;;
		--label)         LABEL="$2"; shift 2 ;;
		--pi4-kernel)    PI4_KERNEL="$2"; shift 2 ;;
		--pi5-kernel)    PI5_KERNEL="$2"; shift 2 ;;
		--wifi-firmware) WIFI_FW_DIR="$2"; shift 2 ;;
		--firmware-dir)  PASS_ARGS+=("$1" "$2"); shift 2 ;;
		-h|--help)       usage; exit 0 ;;
		*)               echo "Unknown option: $1" >&2; usage >&2; exit 1 ;;
	esac
done

"${UPSTREAM_SCRIPT}" \
	--output "${OUTPUT}" \
	--size-mb "${SIZE_MB}" \
	--label "${LABEL}" \
	--pi4-kernel "${PI4_KERNEL}" \
	--pi5-kernel "${PI5_KERNEL}" \
	"${PASS_ARGS[@]}"

PART_OFFSET_BYTES=$(( 2048 * 512 ))
mmd -i "${OUTPUT}@@${PART_OFFSET_BYTES}" "::/baseq2"

if [[ -n "${WIFI_FW_DIR}" ]]; then
	if [[ ! -d "${WIFI_FW_DIR}" ]]; then
		echo "Error: Wi-Fi firmware directory not found: ${WIFI_FW_DIR}" >&2
		exit 1
	fi
	shopt -s nullglob
	blobs=( "${WIFI_FW_DIR}"/brcmfmac4345* )
	shopt -u nullglob
	if (( ${#blobs[@]} == 0 )); then
		echo "Error: no brcmfmac4345* blobs found in ${WIFI_FW_DIR}" >&2
		exit 1
	fi
	mmd -i "${OUTPUT}@@${PART_OFFSET_BYTES}" "::/firmware"
	for b in "${blobs[@]}"; do
		mcopy -i "${OUTPUT}@@${PART_OFFSET_BYTES}" "${b}" "::/firmware/$(basename "${b}")"
	done
	echo "Embedded ${#blobs[@]} Wi-Fi firmware blobs into /firmware/."
fi

echo "Final bm-quake2 SD image ready: ${OUTPUT}"
sha256sum "${OUTPUT}"
