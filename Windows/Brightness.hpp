#pragma once

#include <windows.h>

// After windows.h
#include <powersetting.h>
#include <powrprof.h>

#include <algorithm>

#pragma comment(lib, "powrprof.lib")

// Of the built-in screen, saved in the active power plan
namespace Brightness {
inline void change(int percent) {
  auto group = GUID_VIDEO_SUBGROUP;
  auto setting = GUID_DEVICE_POWER_POLICY_VIDEO_BRIGHTNESS;

  GUID* plan;
  if (PowerGetActiveScheme(NULL, &plan) != ERROR_SUCCESS) return;

  SYSTEM_POWER_STATUS power;
  bool isPluggedIn = GetSystemPowerStatus(&power) && power.ACLineStatus == 1;
  DWORD value;
  auto result =
      isPluggedIn
          ? PowerReadACValueIndex(NULL, plan, &group, &setting, &value)
          : PowerReadDCValueIndex(NULL, plan, &group, &setting, &value);

  if (result == ERROR_SUCCESS) {
    value = (DWORD)std::clamp((int)value + percent, 0, 100);
    PowerWriteACValueIndex(NULL, plan, &group, &setting, value);
    PowerWriteDCValueIndex(NULL, plan, &group, &setting, value);
    PowerSetActiveScheme(NULL, plan);
  }
  LocalFree(plan);
}
}  // namespace Brightness
