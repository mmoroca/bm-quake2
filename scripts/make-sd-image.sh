#!/usr/bin/env bash
#
# make-sd-image.sh — Build a self-contained bootable MBR+FAT32 SD card image
# for bm-quake2 (Raspberry Pi 4/400/CM4 and Raspberry Pi 5/500/CM5, AArch64).
#
# Wraps third_party/circle-v3d/scripts/make-sd-image.sh and adds:
#   - /firmware/ with Raspberry Pi 4 / 400 / 5 Broadcom Wi-Fi blobs (by default)
#   - /net.conf.example and /wpa_supplicant.conf.example templates
#   - /baseq2/ (empty by default, or populated with --with-demo / --demo-exe / --baseq2)
#   - Optional --zip packaging with full post-zip verification
#
# Requires no root privileges or loop mounts.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
UPSTREAM_SCRIPT="${REPO_DIR}/third_party/circle-v3d/scripts/make-sd-image.sh"
DEFAULT_WIFI_FW="${REPO_DIR}/third_party/circle-v3d/libs/circle/addon/wlan/firmware"

DEMO_URL="https://deponie.yamagi.org/quake2/idstuff/q2-314-demo-x86.exe"
DEMO_SHA256="7ace5a43983f10d6bdc9d9b6e17a1032ba6223118d389bd170df89b945a04a1e"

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
SIZE_MB=2048
LABEL="BM_QUAKE2"
PI4_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel8-rpi4.img" "${REPO_DIR}/kernel8-rpi4.img")"
PI5_KERNEL="$(pick_kernel "${REPO_DIR}/out/kernel_2712.img" "${REPO_DIR}/kernel_2712.img")"
WIFI_FW_DIR="${DEFAULT_WIFI_FW}"
NO_WIFI_FW=0
BASEQ2_DIR=""
DEMO_EXE=""
WITH_DEMO=0
MAKE_ZIP=0
PASS_ARGS=()

usage() {
	cat <<EOF
Usage: $(basename "$0") [options]

Options:
  --output <path>          Output .img path (default: ${OUTPUT})
  --size-mb <N>            Image size in MiB, >= 64 (default: ${SIZE_MB})
  --firmware-dir <dir>     Directory with RPi boot firmware & DTBs (default: Circle boot/)
  --wifi-firmware <dir>    Directory with Broadcom Wi-Fi blobs brcmfmac4345*
                           (default: Circle addon/wlan/firmware/)
  --no-wifi-firmware       Do not embed Wi-Fi firmware blobs into /firmware/
  --pi4-kernel <file>      Pi 4/400 AArch64 kernel image (default: ${PI4_KERNEL})
  --pi5-kernel <file>      Pi 5 AArch64 kernel image (default: ${PI5_KERNEL})
  --baseq2 <dir>           Copy a local baseq2/ directory into /baseq2/
  --demo-exe <file>        Extract official Quake II v3.14 Shareware Demo (pak0.pak,
                           players/, and license.txt) from local q2-314-demo-x86.exe
  --with-demo              Download official q2-314-demo-x86.exe (SHA-256 verified) and
                           embed the Quake II v3.14 Shareware Demo + license.txt
  --zip                    Also create <output>.zip and verify the image from the zip
  --label <name>           FAT32 volume label, max 11 chars (default: ${LABEL})
  -h, --help               Show this help

Note: When embedding the Quake II v3.14 Shareware Demo (--with-demo / --demo-exe),
id Software's unmodified license.txt is always placed in both /QUAKE2_DEMO_LICENSE.txt
and /baseq2/license.txt as required by Section 3 of the Demo License Agreement.
EOF
}

while [[ $# -gt 0 ]]; do
	case "$1" in
		--output)           OUTPUT="$2"; shift 2 ;;
		--size-mb)          SIZE_MB="$2"; shift 2 ;;
		--label)            LABEL="$2"; shift 2 ;;
		--pi4-kernel)       PI4_KERNEL="$2"; shift 2 ;;
		--pi5-kernel)       PI5_KERNEL="$2"; shift 2 ;;
		--wifi-firmware)    WIFI_FW_DIR="$2"; NO_WIFI_FW=0; shift 2 ;;
		--no-wifi-firmware) NO_WIFI_FW=1; shift ;;
		--baseq2)           BASEQ2_DIR="$2"; shift 2 ;;
		--demo-exe)         DEMO_EXE="$2"; shift 2 ;;
		--with-demo)        WITH_DEMO=1; shift ;;
		--zip)              MAKE_ZIP=1; shift ;;
		--firmware-dir)     PASS_ARGS+=("$1" "$2"); shift 2 ;;
		-h|--help)          usage; exit 0 ;;
		*)                  echo "Unknown option: $1" >&2; usage >&2; exit 1 ;;
	esac
done

if [[ -n "${BASEQ2_DIR}" && ( -n "${DEMO_EXE}" || ${WITH_DEMO} -eq 1 ) ]]; then
	echo "Error: --baseq2 cannot be combined with --demo-exe / --with-demo." >&2
	exit 1
fi

TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

if (( WITH_DEMO == 1 )) && [[ -z "${DEMO_EXE}" ]]; then
	for tool in curl unzip sha256sum; do
		if ! command -v "$tool" >/dev/null 2>&1; then
			echo "Error: required tool '$tool' not found in PATH." >&2
			exit 1
		fi
	done
	DEMO_EXE="${TMP_WORK}/q2-314-demo-x86.exe"
	echo "Downloading official Quake II v3.14 Shareware Demo..."
	curl -fL --retry 2 -o "${DEMO_EXE}" "${DEMO_URL}"
fi

if [[ -n "${DEMO_EXE}" ]]; then
	if [[ ! -f "${DEMO_EXE}" ]]; then
		echo "Error: demo archive not found: ${DEMO_EXE}" >&2
		exit 1
	fi
	actual_sha="$(sha256sum "${DEMO_EXE}" | awk '{print $1}')"
	if [[ "${actual_sha}" != "${DEMO_SHA256}" ]]; then
		echo "Error: SHA-256 mismatch for ${DEMO_EXE}!" >&2
		echo "  expected: ${DEMO_SHA256}" >&2
		echo "  actual:   ${actual_sha}" >&2
		exit 1
	fi
	echo "Verified q2-314-demo-x86.exe SHA-256: ${actual_sha}"
	if (( SIZE_MB < 128 )); then
		echo "Error: --size-mb must be at least 128 MiB when embedding the Quake II Shareware Demo." >&2
		exit 1
	fi
	mkdir -p "${TMP_WORK}/demo_extract"
	unzip -q "${DEMO_EXE}" \
		'Install/Data/baseq2/pak0.pak' \
		'Install/Data/baseq2/players/*' \
		'Install/Data/DOCS/license.txt' \
		-d "${TMP_WORK}/demo_extract"
	cp "${TMP_WORK}/demo_extract/Install/Data/DOCS/license.txt" \
		"${TMP_WORK}/demo_extract/Install/Data/baseq2/license.txt"
fi

"${UPSTREAM_SCRIPT}" \
	--output "${OUTPUT}" \
	--size-mb "${SIZE_MB}" \
	--label "${LABEL}" \
	--pi4-kernel "${PI4_KERNEL}" \
	--pi5-kernel "${PI5_KERNEL}" \
	"${PASS_ARGS[@]}"

PART_OFFSET_BYTES=$(( 2048 * 512 ))
IMG_PART="${OUTPUT}@@${PART_OFFSET_BYTES}"

# Create /baseq2/ and copy network configuration templates
mmd -i "${IMG_PART}" "::/baseq2"
for tmpl in net.conf.example wpa_supplicant.conf.example; do
	if [[ -f "${REPO_DIR}/sd/${tmpl}" ]]; then
		mcopy -i "${IMG_PART}" "${REPO_DIR}/sd/${tmpl}" "::/${tmpl}"
	fi
done

# Embed Broadcom Wi-Fi firmware blobs for Pi 4 / Pi 400 / Pi 5
if (( NO_WIFI_FW == 0 )) && [[ -n "${WIFI_FW_DIR}" && -d "${WIFI_FW_DIR}" ]]; then
	shopt -s nullglob
	blobs=( "${WIFI_FW_DIR}"/brcmfmac4345* )
	shopt -u nullglob
	if (( ${#blobs[@]} > 0 )); then
		mmd -i "${IMG_PART}" "::/firmware"
		for b in "${blobs[@]}"; do
			mcopy -i "${IMG_PART}" "${b}" "::/firmware/$(basename "${b}")"
		done
		echo "Embedded ${#blobs[@]} Wi-Fi firmware blobs into /firmware/."
	fi
fi

# Populate /baseq2/ if --demo-exe / --with-demo or --baseq2 was specified
if [[ -n "${DEMO_EXE}" ]]; then
	echo "Copying Quake II v3.14 Shareware Demo (pak0.pak, players/, license.txt) into /baseq2/..."
	mcopy -s -i "${IMG_PART}" \
		"${TMP_WORK}/demo_extract/Install/Data/baseq2/"* \
		"::/baseq2/"
	mcopy -i "${IMG_PART}" \
		"${TMP_WORK}/demo_extract/Install/Data/DOCS/license.txt" \
		"::/QUAKE2_DEMO_LICENSE.txt"
elif [[ -n "${BASEQ2_DIR}" ]]; then
	if [[ ! -d "${BASEQ2_DIR}" ]]; then
		echo "Error: baseq2 directory not found: ${BASEQ2_DIR}" >&2
		exit 1
	fi
	echo "Copying ${BASEQ2_DIR} into /baseq2/..."
	mcopy -s -i "${IMG_PART}" "${BASEQ2_DIR}/"* "::/baseq2/"
fi

echo "Final bm-quake2 SD image ready: ${OUTPUT}"
echo "FAT32 /baseq2/ contents:"
mdir -i "${IMG_PART}" "::/baseq2"
sha256sum "${OUTPUT}"

if (( MAKE_ZIP == 1 )); then
	if ! command -v zip >/dev/null 2>&1; then
		echo "Error: 'zip' command not found in PATH." >&2
		exit 1
	fi
	ZIP_PATH="${OUTPUT}.zip"
	rm -f "${ZIP_PATH}"
	(cd "$(dirname "${OUTPUT}")" && zip -9 -q "$(basename "${ZIP_PATH}")" "$(basename "${OUTPUT}")")
	echo "Created compressed image archive: ${ZIP_PATH}"
	ls -lh "${ZIP_PATH}"
	sha256sum "${ZIP_PATH}"
fi
