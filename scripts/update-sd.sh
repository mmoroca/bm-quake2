#!/usr/bin/env bash
#
# update-sd.sh — Deploy or update bm-quake2 kernels (Pi 4/400 & Pi 5) and
# optional boot firmware / Wi-Fi blobs onto a mounted FAT32 SD card.
#
# Wraps third_party/circle-v3d/scripts/update-sd.sh with bm-quake2 defaults.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
UPSTREAM_SCRIPT="${REPO_DIR}/third_party/circle-v3d/scripts/update-sd.sh"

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

SD_MOUNT="/run/media/${USER}/disk"
PI4_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel8-rpi4.img" "${REPO_DIR}/kernel8-rpi4.img")"
PI5_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel_2712.img" "${REPO_DIR}/kernel_2712.img")"
WIFI_FW_DIR=""
DRY_RUN=0
PASS_ARGS=()

usage() {
	cat <<EOF
Usage: $(basename "$0") [options]

Options:
  --sd <mountpoint>        Mounted SD card path (default: ${SD_MOUNT})
  --init                   Install full RPi boot firmware, DTBs, overlays, config.txt & kernels
                           (auto-enabled if start4.elf or config.txt is missing on the SD card)
  --with-config            Also overwrite config.txt and cmdline.txt during kernel-only update
  --firmware-dir <dir>     Directory with RPi boot firmware & DTBs (default: Circle boot/)
  --wifi-firmware <dir>    Optional directory containing Broadcom Wi-Fi blobs (brcmfmac4345*)
                           to copy into <sd>/firmware/
  --pi4-kernel <file>      Pi 4/400 AArch64 kernel image (default: ${PI4_KERNEL})
  --pi5-kernel <file>      Pi 5 AArch64 kernel image (default: ${PI5_KERNEL})
  --dry-run                Show what would be copied without modifying the SD card
  --force                  Skip mountpoint check (allow staging into an ordinary directory)
  -h, --help               Show this help
EOF
}

while [[ $# -gt 0 ]]; do
	case "$1" in
		--sd)            SD_MOUNT="$2"; shift 2 ;;
		--pi4-kernel)    PI4_KERNEL="$2"; shift 2 ;;
		--pi5-kernel)    PI5_KERNEL="$2"; shift 2 ;;
		--wifi-firmware) WIFI_FW_DIR="$2"; shift 2 ;;
		--dry-run)       DRY_RUN=1; PASS_ARGS+=("--dry-run"); shift ;;
		--init|--with-config|--force)
		                 PASS_ARGS+=("$1"); shift ;;
		--firmware-dir)  PASS_ARGS+=("$1" "$2"); shift 2 ;;
		-h|--help)       usage; exit 0 ;;
		*)               echo "Unknown option: $1" >&2; usage >&2; exit 1 ;;
	esac
done

"${UPSTREAM_SCRIPT}" \
	--sd "${SD_MOUNT}" \
	--pi4-kernel "${PI4_KERNEL}" \
	--pi5-kernel "${PI5_KERNEL}" \
	"${PASS_ARGS[@]}"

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
	if (( DRY_RUN == 1 )); then
		echo "  [dry-run] mkdir -p ${SD_MOUNT}/firmware"
		for b in "${blobs[@]}"; do
			echo "  [dry-run] cp ${b} -> ${SD_MOUNT}/firmware/$(basename "${b}")"
		done
	else
		mkdir -p "${SD_MOUNT}/firmware"
		cp -f "${blobs[@]}" "${SD_MOUNT}/firmware/"
		sync
		echo "Copied ${#blobs[@]} Wi-Fi firmware blobs into ${SD_MOUNT}/firmware/."
	fi
fi

if (( DRY_RUN == 0 )); then
	if [[ ! -f "${SD_MOUNT}/baseq2/pak0.pak" ]]; then
		echo "Reminder: copy Quake II baseq2/pak0.pak (retail or shareware demo) into ${SD_MOUNT}/baseq2/."
	elif [[ ! -f "${SD_MOUNT}/baseq2/players/male/tris.md2" ]]; then
		echo "Note: ${SD_MOUNT}/baseq2/players/ not found (copy retail baseq2/players/ for multiplayer player models)."
	fi
fi
