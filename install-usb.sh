#!/usr/bin/env bash
# Compatibility wrapper for the USB-focused installation command.
#
# Usage:
#   sudo ./install-usb.sh [queue-name]
#
# install.sh now performs USB detection and immediate queue registration itself,
# so keeping a second implementation here would make the two installers drift.

set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
QUEUE="${1:-RicohSPC240SF}"

exec "${SRC_DIR}/install.sh" "" "${QUEUE}"
