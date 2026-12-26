#!/usr/bin/env bash
set -euo pipefail

#
# Smoke test of the installed app: builds and installs the signed app, then drives its menu with
# UI scripting and checks that the daemon keeps running. It uses its own config (Tests/app), never
# yours. The terminal app needs Accessibility.
# Usage: [SCREENSHOTS=<folder for the failed checks>] Tests/app.sh [--no-build]
#

process='application process "KeyRemapper"'
menu="menu 1 of menu bar item 1 of menu bar 2 of $process"
alerts="every window of $process whose subrole is \"AXDialog\""
root=$(cd "$(dirname "$0")/.." && pwd)
app=/Applications/KeyRemapper.app
fixture="$root/Tests/app/config.json"
configFolder=$(cd "$(mktemp -d)" && pwd -P)
config="$configFolder/config.json"
failures=0

ui() { osascript -e "tell application \"System Events\" to $1"; }
menuItems() { ui "get name of every menu item of $menu" | sed 's/, /\n/g'; }
menuHas() { menuItems | grep -qx "$1"; }
# Profiles are the menu items under the "Profiles" header, until the next separator
profileItems() { menuItems | awk '/^Profiles$/ { p = 1; next } /^missing value$/ { p = 0 } p'; }
profilesAre() { [[ "$(profileItems)" == "$1" ]]; }
# The active profile has a checkmark
isChecked() { [[ "$(ui "get value of attribute \"AXMenuItemMarkChar\" of menu item \"$1\" of $menu")" == "✓" ]]; }
clickMenu() {
  ui "click menu item \"$1\" of $menu" >/dev/null || true
  sleep 1
}
daemonPid() { pgrep -f 'MacOS/KeyRemapperDaemon' || true; }
daemonIs() { [[ "$(daemonPid)" == "$1" ]]; }
daemonRuns() { [[ -n "$(daemonPid)" ]]; }
hasWindow() { ui "exists window \"$1\" of $process" | grep -q true; }
hasNoWindow() { ! hasWindow "$1"; }
# Alerts have no title, so they're counted
hasNoAlerts() { [[ "$(ui "count ($alerts)")" == 0 ]]; }
hasAlert() { ! hasNoAlerts; }
dismissAlert() { ui "click button \"OK\" of item 1 of ($alerts)" >/dev/null || true; sleep 1; }
daemonNotInDock() { ! lsappinfo list | grep -A4 '"co.goerwin.KeyRemapperDaemon"' | grep -q Foreground; }

check() {
  local name=$1
  shift
  if "$@"; then
    echo "ok: $name"
  else
    echo "FAIL: $name"
    failures=$((failures + 1))
    [[ -z "${SCREENSHOTS:-}" ]] || screencapture -x "$SCREENSHOTS/failure-$failures.png" || true
  fi
}

waitFor() {
  for _ in $(seq 1 20); do
    "$@" && return 0
    sleep 0.5
  done
  return 1
}

isClosed() { ! pgrep -x KeyRemapper >/dev/null && ! daemonRuns; }
# The daemon quits with the app
closeApp() {
  pkill -x KeyRemapper || true
  waitFor isClosed
}
# Leaves the app as it was, with the real config
cleanUp() {
  closeApp || true
  rm -rf "$configFolder"
  if ((wasRunning)); then open "$app"; fi
}

frontApp=$(lsappinfo info -only bundleid "$(lsappinfo front)" | cut -d'"' -f4) || true
[[ -n "$frontApp" && "$frontApp" != com.apple.finder ]] || frontApp=com.apple.calculator
wasRunning=0
if pgrep -x KeyRemapper >/dev/null; then wasRunning=1; fi

cp "$fixture" "$config"
trap cleanUp EXIT
# Closed before the install, which would open it again with the real config
closeApp || { echo "KeyRemapper didn't quit" >&2; exit 1; }
"$root/Scripts/install.sh" "$@"
open "$app" --args -configFolder "$configFolder"

check "starts the daemon" waitFor daemonRuns
pid=$(daemonPid)
check "starts remapping" waitFor menuHas Pause
check "shows no alerts" hasNoAlerts
check "keeps the daemon out of the Dock" daemonNotInDock

clickMenu Pause
check "pauses" menuHas Resume
open -a Finder && sleep 0.5 && open -b "$frontApp" && sleep 0.5
check "survives switching apps while paused" daemonIs "$pid"
clickMenu Resume
check "resumes" menuHas Pause

profiles=$'Test 1\nTest 2'
check "lists the profiles of the config" profilesAre "$profiles"
check "starts with the first profile" isChecked "Test 1"
while read -r name; do
  clickMenu "$name"
  check "switches to profile \"$name\"" isChecked "$name"
done <<< "$profiles"
clickMenu "Test 1"
check "survives switching profiles" daemonIs "$pid"

{ echo '// A comment'; cat "$fixture"; } > "$config"
sleep 1.5
check "lists the profiles of a config with comments" waitFor profilesAre "$profiles"
check "keeps remapping with comments in the config" menuHas Pause
check "shows no alerts with comments in the config" hasNoAlerts

echo '{' > "$config"
check "reloads the config when it's saved, reporting errors" waitFor hasAlert
dismissAlert
check "stops remapping with an invalid config" menuHas Resume
cp "$fixture" "$config"
check "resumes when the config is fixed" waitFor menuHas Pause
echo '{ "profiles": {} }' > "$config"
check "reports the errors of the daemon" waitFor hasAlert
dismissAlert
check "stops remapping on errors of the daemon" menuHas Resume
cp "$fixture" "$config"
check "resumes when the config is fixed again" waitFor menuHas Pause
check "shows no alerts after fixing the config" hasNoAlerts
clickMenu Pause
touch "$config" && sleep 1.5
check "stays paused when the config is saved" menuHas Resume
clickMenu Resume

clickMenu Logger
check "opens the Logger" hasWindow Logger
ui "click button 1 of window \"Logger\" of $process" >/dev/null
sleep 1
check "closes the Logger" hasNoWindow Logger
check "shows no alerts at the end" hasNoAlerts
check "keeps the same daemon running" daemonIs "$pid"

echo
if ((failures)); then
  echo "$failures FAILED"
  exit 1
fi
echo "SUCCESS!"
