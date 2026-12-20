#!/usr/bin/env bash
# Stage optional Linux firmware packs from the local host into a DiagnosticsOS
# UEFI image (ESP ::/firmware) without embedding proprietary blobs in the repo
# or inflating LINUX.EFI.
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: tools/stage_firmware.sh <image.img|mounted-esp-dir> [options]

Options:
  --src DIR         Firmware source root (default: /usr/lib/firmware or /lib/firmware)
  --profile NAME    compact (intel+realtek), wide (intel+realtek+mediatek+qualcomm),
                    or comma-separated list: intel,realtek,mediatek,qualcomm
                    (default: compact)
  --dry-run         List matching files and total size without modifying target
  -h, --help        Show this help
EOF
}

if [[ $# -lt 1 ]]; then
    usage >&2
    exit 2
fi

TARGET="$1"
shift

SRC=""
PROFILE="compact"
DRY_RUN=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --src)
            SRC="${2:?missing --src value}"
            shift 2
            ;;
        --profile)
            PROFILE="${2:?missing --profile value}"
            shift 2
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ -z "$SRC" ]]; then
    if [[ -d /usr/lib/firmware ]]; then
        SRC=/usr/lib/firmware
    elif [[ -d /lib/firmware ]]; then
        SRC=/lib/firmware
    else
        echo "No host firmware directory found (/usr/lib/firmware or /lib/firmware). Use --src DIR." >&2
        exit 1
    fi
fi

if [[ ! -d "$SRC" ]]; then
    echo "Firmware source directory not found: $SRC" >&2
    exit 1
fi

case "$PROFILE" in
    compact) FAMILIES="intel,realtek" ;;
    wide)    FAMILIES="intel,realtek,mediatek,qualcomm" ;;
    *)       FAMILIES="$PROFILE" ;;
esac

STAGE_DIR="$(mktemp -d)"
trap 'rm -rf "$STAGE_DIR"' EXIT
mkdir -p "$STAGE_DIR/firmware"

copy_glob() {
    local rel_dir="$1"
    local pattern="$2"
    local base="$SRC"
    [[ -n "$rel_dir" ]] && base="$SRC/$rel_dir"
    [[ -d "$base" ]] || return 0
    while IFS= read -r -d '' f; do
        [[ -f "$f" ]] || continue
        local rel="${f#"$SRC"/}"
        local dst="$STAGE_DIR/firmware/$rel"
        mkdir -p "$(dirname "$dst")"
        cp -L "$f" "$dst"
    done < <(find "$base" -maxdepth 2 \( -type f -o -type l \) -name "$pattern" -print0 2>/dev/null || true)
}

IFS=',' read -r -a fam_list <<< "$FAMILIES"
for fam in "${fam_list[@]}"; do
    case "$fam" in
        intel)
            # Modern Intel Wi-Fi 6 / 6E / 7 (AX200/AX201/AX210/AX211/BE200)
            copy_glob "" "iwlwifi-cc-a0-*.ucode*"
            copy_glob "" "iwlwifi-QuZ-*.ucode*"
            copy_glob "" "iwlwifi-ty-a0-*.ucode*"
            copy_glob "" "iwlwifi-ty-a0-*.pnvm*"
            copy_glob "" "iwlwifi-so-a0-*.ucode*"
            copy_glob "" "iwlwifi-so-a0-*.pnvm*"
            copy_glob "" "iwlwifi-ma-b0-*.ucode*"
            copy_glob "" "iwlwifi-ma-b0-*.pnvm*"
            copy_glob "" "iwlwifi-gl-c0-*.ucode*"
            copy_glob "" "iwlwifi-gl-c0-*.pnvm*"
            ;;
        realtek)
            copy_glob "rtl_nic" "rtl8168*.fw*"
            copy_glob "rtl_nic" "rtl8125*.fw*"
            copy_glob "rtl_nic" "rtl815*.fw*"
            copy_glob "rtw88" "rtw882*.bin*"
            copy_glob "rtw89" "rtw885*.bin*"
            copy_glob "rtw89" "rtw892*.bin*"
            ;;
        mediatek)
            copy_glob "mediatek" "WIFI_MT7922*.bin*"
            copy_glob "mediatek" "WIFI_RAM_CODE_MT7922*.bin*"
            copy_glob "mediatek" "WIFI_MT7961*.bin*"
            copy_glob "mediatek" "WIFI_RAM_CODE_MT7961*.bin*"
            copy_glob "mediatek/mt7925" "*.bin*"
            ;;
        qualcomm)
            copy_glob "ath11k/QCA6390" "*.bin*"
            copy_glob "ath11k/WCN6855" "*.bin*"
            copy_glob "ath12k/WCN7850" "*.bin*"
            ;;
        *)
            echo "Unknown firmware family: $fam" >&2
            exit 2
            ;;
    esac
done

FILE_COUNT="$(find "$STAGE_DIR/firmware" -type f | wc -l | tr -d ' ')"
TOTAL_BYTES="$(du -sb "$STAGE_DIR/firmware" | awk '{print $1}')"
TOTAL_MIB="$(( (TOTAL_BYTES + 1048575) / 1048576 ))"

echo "Staged firmware profile '$PROFILE' ($FAMILIES): $FILE_COUNT files, ~$TOTAL_MIB MiB ($TOTAL_BYTES bytes)"
if [[ "$FILE_COUNT" -eq 0 ]]; then
    echo "Warning: no matching firmware files found under $SRC." >&2
    exit 1
fi

printf 'profile=%s\nfamilies=%s\nfiles=%s\nbytes=%s\n' \
    "$PROFILE" "$FAMILIES" "$FILE_COUNT" "$TOTAL_BYTES" \
    > "$STAGE_DIR/firmware/MANIFEST.TXT"

if [[ "$DRY_RUN" -eq 1 ]]; then
    find "$STAGE_DIR/firmware" -type f | sed "s|$STAGE_DIR/||" | sort
    exit 0
fi

if [[ -d "$TARGET" ]]; then
    mkdir -p "$TARGET/firmware"
    cp -r "$STAGE_DIR/firmware/." "$TARGET/firmware/"
    echo "Copied firmware pack into directory $TARGET/firmware"
elif [[ -f "$TARGET" ]]; then
    ESP="$TARGET@@1M"
    # Verify mtools is available and ESP has enough free bytes.
    FREE_BYTES="$(mdir -i "$ESP" ::/ | awk '/bytes free/{gsub(/[^0-9]/,"",$1); print $1}' | tail -n 1)"
    if [[ -n "$FREE_BYTES" ]] && (( TOTAL_BYTES + 2097152 > FREE_BYTES )); then
        echo "Error: ESP free space ($FREE_BYTES bytes) is too small for staged firmware ($TOTAL_BYTES bytes)." >&2
        echo "Try --profile compact or select specific families (e.g. --profile intel,realtek)." >&2
        exit 1
    fi
    mmd -D s -i "$ESP" ::/firmware >/dev/null 2>&1 || true
    while IFS= read -r -d '' d; do
        rel="${d#"$STAGE_DIR"/}"
        [[ "$rel" == "firmware" ]] && continue
        mmd -D s -i "$ESP" "::/$rel" >/dev/null 2>&1 || true
    done < <(find "$STAGE_DIR/firmware" -type d -print0 | sort -z)
    while IFS= read -r -d '' f; do
        rel="${f#"$STAGE_DIR"/}"
        mcopy -o -i "$ESP" "$f" "::/$rel"
    done < <(find "$STAGE_DIR/firmware" -type f -print0 | sort -z)
    echo "Installed firmware pack into $TARGET (ESP ::/firmware)"
else
    echo "Target not found: $TARGET" >&2
    exit 1
fi
