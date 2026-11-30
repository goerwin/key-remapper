#!/bin/zsh
set -euo pipefail

if [[ $# -gt 1 || ( "${1:-}" != "" && "${1:-}" != --no-build ) ]]; then
  echo "Usage: $0 [--no-build]" >&2
  exit 1
fi

root="$(cd "$(dirname "$0")/.." && pwd)"
build="$root/.build/install"
sourceApp="$build/Build/Products/Release/KeyRemapper.app"

if [[ "${1:-}" != --no-build ]]; then
  buildCommand=(
    xcodebuild -quiet
    -project "$root/KeyRemapper.xcodeproj"
    -scheme KeyRemapper
    -configuration Release
    -destination 'platform=macOS'
    -derivedDataPath "$build"
  )
  # Without a chosen certificate, the build is ad-hoc and the installer signs it with
  # the local certificate (see dotfiles' lib/signing.zsh)
  buildCommand+=(CODE_SIGN_STYLE=Manual "CODE_SIGN_IDENTITY=${CODE_SIGN_IDENTITY:--}")
  [[ -n "${CODE_SIGN_IDENTITY:-}" ]] || buildCommand+=(DEVELOPMENT_TEAM=)
  "${buildCommand[@]}" build
fi

source "${DOTFILES_DIR:-$HOME/Projects/dotfiles}/lib/install-mac.zsh"
MAC_APP_NAME="KeyRemapper"
MAC_SOURCE_APP="$sourceApp"
MAC_QUIT_PATTERNS='(^|/)KeyRemapperDaemon$'
[[ -z "${CODE_SIGN_IDENTITY:-}" ]] || MAC_KEEP_SIGNATURE=1
mac_install_app
