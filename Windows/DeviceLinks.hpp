#pragma once

#include <windows.h>
#include <winternl.h>

#include <string>

#pragma comment(lib, "ntdll.lib")

// Not in the headers of the SDK
extern "C" NTSTATUS NTAPI NtCreateSymbolicLinkObject(
    PHANDLE link, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
    PUNICODE_STRING target);

// Interception only works with the keyboards and mice that Windows numbers from
// 0 to 9, but every reconnection gets a new number, so they die after some.
// A link from N to N % 10 makes Windows reuse the free numbers. The links are
// gone after a restart and creating them needs the SYSTEM account.
// https://github.com/oblitum/Interception/issues/25, the idea comes from
// https://github.com/hygorostrowskij/interception-driver-fix
namespace DeviceLinks {
const int MAX_DEVICES = 10;  // that Interception works with
const int LINKS = 1000;

inline bool create() {
  const ACCESS_MASK QUERY = 1;
  const ULONG PERMANENT = 0x10;  // kept after this process exits
  const NTSTATUS ALREADY_LINKED = (NTSTATUS)0xC0000035;
  const NTSTATUS IS_DEVICE = (NTSTATUS)0xC0000024;  // the number is in use
  bool ok = true;

  for (std::wstring device :
       {L"\\Device\\KeyboardClass", L"\\Device\\PointerClass"}) {
    for (int i = MAX_DEVICES; i < LINKS; i++) {
      auto link = device + std::to_wstring(i);
      auto target = device + std::to_wstring(i % MAX_DEVICES);
      UNICODE_STRING linkStr, targetStr;
      RtlInitUnicodeString(&linkStr, link.c_str());
      RtlInitUnicodeString(&targetStr, target.c_str());
      OBJECT_ATTRIBUTES attributes;
      InitializeObjectAttributes(&attributes, &linkStr, PERMANENT, NULL, NULL);

      HANDLE handle;
      auto status =
          NtCreateSymbolicLinkObject(&handle, QUERY, &attributes, &targetStr);
      if (status == 0)
        CloseHandle(handle);
      else if (status != ALREADY_LINKED && status != IS_DEVICE)
        ok = false;
    }
  }

  return ok;
}
}  // namespace DeviceLinks
