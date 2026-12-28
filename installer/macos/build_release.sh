#!/bin/bash
#
# Builds the macOS artifacts for distribution out of already-built bundles:
#
#   aspia-host-<version>-arm64.pkg
#   aspia-client-<version>-arm64.pkg
#
# Usage:
#   installer/macos/build_release.sh <release-dir> [--output <dir>]
#
# The release directory contains the built bundles (for example, builds/local-mac-arm64/Release).
#
# Signing comes from the environment. An artifact that was not notarized is rejected by Gatekeeper
# on every Mac except the one that signed it, so a release needs all three:
#
#   APP_SIGN_IDENTITY          "Developer ID Application: ..."
#   INSTALLER_SIGN_IDENTITY    "Developer ID Installer: ..."
#   NOTARIZE_KEYCHAIN_PROFILE  notarytool keychain profile (xcrun notarytool store-credentials)
#
# codesign reaches the private key without asking only while the keychain that holds it is unlocked.
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

HOST_APP_NAME="aspia_host.app"
CLIENT_APP_NAME="aspia_client.app"

#--------------------------------------------------------------------------------------------------
die() { echo "error: $*" >&2; exit 1; }

#--------------------------------------------------------------------------------------------------
# Arguments and environment.
#--------------------------------------------------------------------------------------------------
RELEASE_DIR=""
OUTPUT_DIR=""

while [ $# -gt 0 ]; do
    case "$1" in
        --output) OUTPUT_DIR="$2"; shift 2 ;;
        -*) die "unknown option: $1" ;;
        *) RELEASE_DIR="$1"; shift ;;
    esac
done

[ -n "$RELEASE_DIR" ] || die "usage: $(basename "$0") <release-dir> [--output <dir>]"
[ -d "$RELEASE_DIR/$HOST_APP_NAME" ] || die "bundle not found: $RELEASE_DIR/$HOST_APP_NAME"
[ -d "$RELEASE_DIR/$CLIENT_APP_NAME" ] || die "bundle not found: $RELEASE_DIR/$CLIENT_APP_NAME"

[ -n "${APP_SIGN_IDENTITY:-}" ] || die "APP_SIGN_IDENTITY is not set"
[ -n "${INSTALLER_SIGN_IDENTITY:-}" ] || die "INSTALLER_SIGN_IDENTITY is not set"
export APP_SIGN_IDENTITY INSTALLER_SIGN_IDENTITY
[ -z "${NOTARIZE_KEYCHAIN_PROFILE:-}" ] || export NOTARIZE_KEYCHAIN_PROFILE

[ -n "$OUTPUT_DIR" ] || OUTPUT_DIR="$(pwd)"
mkdir -p "$OUTPUT_DIR"
OUTPUT_DIR="$(cd "$OUTPUT_DIR" && pwd)"

VERSION="$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" \
    "$RELEASE_DIR/$HOST_APP_NAME/Contents/Info.plist")"

HOST_PKG="$OUTPUT_DIR/aspia-host-${VERSION}-arm64.pkg"
CLIENT_PKG="$OUTPUT_DIR/aspia-client-${VERSION}-arm64.pkg"

#--------------------------------------------------------------------------------------------------
# Package, sign and notarize.
#--------------------------------------------------------------------------------------------------
echo
"$SCRIPT_DIR/build_host_pkg.sh" "$RELEASE_DIR/$HOST_APP_NAME" --output "$HOST_PKG"
echo
"$SCRIPT_DIR/build_client_pkg.sh" "$RELEASE_DIR/$CLIENT_APP_NAME" --output "$CLIENT_PKG"

#--------------------------------------------------------------------------------------------------
# Check the artifacts the way Gatekeeper does on the machine that receives them.
#--------------------------------------------------------------------------------------------------
echo
if [ -n "${NOTARIZE_KEYCHAIN_PROFILE:-}" ]; then
    xcrun stapler validate "$HOST_PKG"
    xcrun stapler validate "$CLIENT_PKG"
    spctl --assess --type install --verbose=2 "$HOST_PKG"
    spctl --assess --type install --verbose=2 "$CLIENT_PKG"
else
    echo "WARNING: NOTARIZE_KEYCHAIN_PROFILE was not set, the artifacts are not notarized and"
    echo "         Gatekeeper rejects them on every Mac except this one."
fi

echo
echo "Done:"
echo "  $HOST_PKG"
echo "  $CLIENT_PKG"
