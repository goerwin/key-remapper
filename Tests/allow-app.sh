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
sudo security authorizationdb write com.apple.servicemanagement.daemons.modify allow

open /Applications/KeyRemapper.app --args -configFolder "$root/Tests/app"

osascript - <<'EOF'
on waitForAlert()
  tell application "System Events"
    repeat 60 times
      if exists process "KeyRemapper" then
        if exists (first window of process "KeyRemapper" whose subrole is "AXDialog") then return
      end if
      delay 0.5
    end repeat
  end tell
  error "KeyRemapper didn't ask to be allowed"
end waitForAlert

my waitForAlert()
tell application "System Events"
  click button "OK" of (first window of process "KeyRemapper" whose subrole is "AXDialog")
  repeat 60 times
    try
      repeat with element in (entire contents of window 1 of process "System Settings")
        if role of element is "AXCheckBox" and (name of element contains "KeyRemapper" or description of element contains "KeyRemapper") then
          if value of element is 0 then click element
          return "Turned on KeyRemapper"
        end if
      end repeat
    end try
    delay 0.5
  end repeat
end tell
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
