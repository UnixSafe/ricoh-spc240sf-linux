#!/usr/bin/env bash
# One-shot installer for the Ricoh Aficio SP C240SF printer driver.
#
# On Zorin OS / Ubuntu / Debian:
#   sudo ./install.sh                       # build + install + auto-detect
#   sudo ./install.sh socket://IP:9100      # build + install + register queue
#
# Without arguments, the script detects the connected USB printer and creates
# or refreshes the CUPS queue immediately. The udev helper remains available
# for later reconnects, but installation no longer depends on a new event.

set -euo pipefail

if [[ $EUID -ne 0 ]]; then
    echo "Please run as root: sudo $0 $*" >&2
    exit 1
fi

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
URI="${1:-}"
QUEUE="${2:-RicohSPC240SF}"

step() { echo; echo "==> $*"; }
warn() { echo "  ! $*" >&2; }

step "Installing build & runtime dependencies"
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y --no-install-recommends \
    build-essential pkg-config \
    cups cups-filters \
    libcups2-dev libcupsimage2-dev \
    libjbig-dev libjbig0

systemctl enable --now cups >/dev/null 2>&1 || true

step "Building rastertoddst (multi-threaded C filter)"
make -C "${SRC_DIR}" clean
make -C "${SRC_DIR}"

PPD_NAME="Ricoh-Aficio_SP_C240SF-rastertoddst.ppd"
PPD="/usr/share/cups/model/${PPD_NAME}"

if command -v cupstestppd >/dev/null 2>&1; then
    cupstestppd "${SRC_DIR}/${PPD_NAME}"
fi

step "Installing filter, PPD and udev rule"
make -C "${SRC_DIR}" install

if ! cmp -s "${SRC_DIR}/rastertoddst" /usr/lib/cups/filter/rastertoddst; then
    echo "Installed CUPS filter does not match the freshly built binary." >&2
    exit 1
fi

if [[ -z "${URI}" ]]; then
    step "Detecting the USB-connected Ricoh SP C240SF"
    for _attempt in {1..15}; do
        URI="$(lpinfo -v 2>/dev/null \
            | awk '/^direct +usb:/ && toupper($2) ~ /C240/ {print $2; exit}' \
            || true)"
        [[ -n "${URI}" ]] && break
        sleep 2
    done

    # Some CUPS backends expose a generic URI without the model name. Accept
    # that only when there is exactly one USB printer, never by guessing among
    # several devices.
    if [[ -z "${URI}" ]]; then
        mapfile -t usb_uris < <(lpinfo -v 2>/dev/null \
            | awk '/^direct +usb:/ {print $2}' || true)
        if [[ ${#usb_uris[@]} -eq 1 ]]; then
            URI="${usb_uris[0]}"
            warn "Using the only USB printer found: ${URI}"
        fi
    fi

    if [[ -z "${URI}" ]]; then
        warn "The driver is installed, but no Ricoh USB URI was detected."
        echo "Available USB printers:" >&2
        lpinfo -v 2>/dev/null | awk '/^direct +usb:/ {print "  " $2}' >&2 || true
        echo "Connect and power on the printer, then re-run sudo ./install.sh" >&2
        exit 1
    fi
fi

step "Creating or refreshing CUPS queue '${QUEUE}' → '${URI}'"
lpadmin -p "${QUEUE}" -E -v "${URI}" -P "${PPD}" \
    -o printer-is-shared=false \
    -o printer-error-policy=retry-current-job
cupsenable "${QUEUE}" 2>/dev/null || true
cupsaccept "${QUEUE}" 2>/dev/null || true

# Set it as default only when the system does not already have one.
if ! LC_ALL=C lpstat -d 2>/dev/null | grep -q '^system default destination:'; then
    lpadmin -d "${QUEUE}" || true
fi

step "Verifying the installed queue"
lpstat -p "${QUEUE}" -v "${QUEUE}"
echo "Default options:"
lpoptions -p "${QUEUE}" || true

# Point out stale auto-created queues using a generic PostScript driver. Do not
# remove them automatically because they may contain user configuration.
while IFS= read -r line; do
    other="${line#device for }"
    other="${other%%:*}"
    if [[ "${other}" != "${QUEUE}" && "${line}" == *"${URI}"* ]]; then
        warn "Another queue uses this device: ${other}. Prefer ${QUEUE}."
    fi
done < <(LC_ALL=C lpstat -v 2>/dev/null || true)

step "Installation complete"
echo
echo "Test print:"
echo "    lp -d ${QUEUE} /usr/share/cups/data/testprint"
echo
echo "Speed knob (per-job): RASTERTODDST_THREADS=0 disables parallel JBIG."

if [[ -t 0 && -r /usr/share/cups/data/testprint ]]; then
    read -r -p "Print a test page now? [y/N] " answer
    case "${answer}" in
        [yY]|[yY][eE][sS])
            lp -d "${QUEUE}" /usr/share/cups/data/testprint
            echo "Test page submitted." ;;
        *) echo "Test skipped." ;;
    esac
fi
