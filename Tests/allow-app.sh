#!/usr/bin/env bash
set -euo pipefail

#
# Allows the installed app like a user does the first time, for Tests/app.sh on GitHub: Accessibility,
# Input Monitoring and its background service. It lowers the security of the Mac, so it only runs on
# GitHub's machines, which are thrown away.
# Usage: Tests/allow-app.sh
#

if [[ "${RUNNER_ENVIRONMENT:-}" != github-hosted ]]; then
  echo "This changes the privacy settings, so it only runs on GitHub's machines" >&2
  exit 1
fi

root=$(cd "$(dirname "$0")/.." && pwd)
bundleId=co.goerwin.KeyRemapper

csrutil status
for service in Accessibility ListenEvent PostEvent; do
  sudo sqlite3 "/Library/Application Support/com.apple.TCC/TCC.db" "INSERT OR REPLACE INTO access
    (service, client, client_type, auth_value, auth_reason, auth_version, indirect_object_identifier)
    VALUES ('kTCCService$service', '$bundleId', 0, 2, 4, 1, 'UNUSED')"
done
sudo killall tccd || true

# Turning on the service would ask for the password
sudo security authorizationdb write com.apple.backgroundtaskmanagement.manage-daemons allow

open /Applications/KeyRemapper.app --args -configFolder "$root/Tests/app"

osascript - <<'EOF'
on waitForAlert()
  repeat 60 times
    tell application "System Events"
      if exists process "KeyRemapper" then
        if exists (first window of process "KeyRemapper" whose subrole is "AXDialog") then return
      end if
    end tell
    delay 0.5
  end repeat
  error "KeyRemapper didn't ask to be allowed"
end waitForAlert

-- The switch in the same row as the name of the app
on findSwitch()
  set nameY to missing value
  set switches to {}
  tell application "System Events"
    set elements to entire contents of window 1 of process "System Settings"
    repeat with element in elements
      try
        set elementRole to role of element
        if elementRole is "AXStaticText" and nameY is missing value then
          if value of element is "KeyRemapper" or name of element is "KeyRemapper" then set nameY to item 2 of (get position of element)
        else if elementRole is "AXCheckBox" then
          set end of switches to {contents of element, item 2 of (get position of element)}
        end if
      end try
    end repeat
  end tell
  if nameY is missing value then return missing value
  repeat with candidate in switches
    set distance to (item 2 of candidate) - nameY
    if distance > -20 and distance < 20 then return item 1 of candidate
  end repeat
  return missing value
end findSwitch

my waitForAlert()
tell application "System Events" to click button "OK" of (first window of process "KeyRemapper" whose subrole is "AXDialog")
repeat 20 times
  try
    set appSwitch to my findSwitch()
    if appSwitch is not missing value then
      tell application "System Events" to click appSwitch
      return "Turned on KeyRemapper"
    end if
  end try
  delay 0.5
end repeat
error "KeyRemapper isn't in Login Items & Extensions"
EOF

for _ in {1..40}; do
  if pgrep -f 'MacOS/KeyRemapperDaemon' >/dev/null; then
    pkill -x "System Settings" || true
    echo "The daemon runs"
    exit 0
  fi
  sleep 0.5
done
echo "The daemon didn't start" >&2
exit 1
