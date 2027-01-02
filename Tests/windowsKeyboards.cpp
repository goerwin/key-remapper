// Tests of the keyboards thread of Windows with a fake driver, so they don't
// touch the real keyboards. They run in real time.
// Usage: windowsKeyboards <Windows/symbols.json>

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>

static SHORT WINAPI fakeGetAsyncKeyState(int vkCode);
static UINT WINAPI fakeSendInput(UINT size, LPINPUT inputs, int);
static HWND foreground = NULL;
static HWND WINAPI fakeGetForegroundWindow() { return foreground; }
#define GetAsyncKeyState fakeGetAsyncKeyState
#define GetForegroundWindow fakeGetForegroundWindow
#define SendInput fakeSendInput
#define INTERCEPTION_STATIC
#include "../Windows/Keyboards.hpp"

#pragma comment(lib, "user32.lib")

typedef unsigned short ushort;
typedef InterceptionKeyStroke Stroke;

// Keys go to the app while it has the driver, or else directly to Windows
static std::mutex mutex;
static std::condition_variable hasStrokes;
static bool isOpen = false;
static std::set<int> connected;
static std::deque<std::pair<int, Stroke>> strokes;
// What Windows gets
static std::map<ushort, std::string> names;
static std::string got;
static std::set<ushort> down;

static void send(Stroke stroke) {
  ushort code = stroke.code + (stroke.state & INTERCEPTION_KEY_E0 ? 256 : 0);
  bool isUp = stroke.state & INTERCEPTION_KEY_UP;
  isUp ? (void)down.erase(code) : (void)down.insert(code);
  auto name = stroke.state & INTERCEPTION_KEY_E1 ? "E1" : names[code];
  got += (got.empty() ? "" : " ") + name + (isUp ? ":up" : ":down");
}

static SHORT WINAPI fakeGetAsyncKeyState(int vkCode) {
  std::lock_guard<std::mutex> lock(mutex);
  for (auto code : down)
    if ((int)MapVirtualKeyW(code % 256 + (code > 255 ? 0xE000 : 0),
                            MAPVK_VSC_TO_VK_EX) == vkCode)
      return (SHORT)0x8000;
  return 0;
}

static UINT WINAPI fakeSendInput(UINT size, LPINPUT inputs, int) {
  std::lock_guard<std::mutex> lock(mutex);
  for (UINT i = 0; i < size; i++) {
    auto& ki = inputs[i].ki;
    if (inputs[i].type != INPUT_KEYBOARD || !(ki.dwFlags & KEYEVENTF_SCANCODE))
      continue;
    int state = (ki.dwFlags & KEYEVENTF_KEYUP ? INTERCEPTION_KEY_UP : 0) |
                (ki.dwFlags & KEYEVENTF_EXTENDEDKEY ? INTERCEPTION_KEY_E0 : 0);
    send({ki.wScan, (ushort)state, 0});
  }
  return size;
}

extern "C" {
InterceptionContext interception_create_context() {
  std::lock_guard<std::mutex> lock(mutex);
  isOpen = true;
  return &isOpen;
}
void interception_destroy_context(InterceptionContext) {
  std::lock_guard<std::mutex> lock(mutex);
  isOpen = false;
  for (auto& [_, stroke] : strokes) send(stroke);
  strokes.clear();
}
void interception_set_filter(InterceptionContext, InterceptionPredicate,
                             InterceptionFilter) {}
InterceptionDevice interception_wait_with_timeout(InterceptionContext,
                                                  unsigned long ms) {
  std::unique_lock<std::mutex> lock(mutex);
  hasStrokes.wait_for(lock, std::chrono::milliseconds(ms),
                      [] { return !strokes.empty(); });
  return strokes.empty() ? 0 : strokes.front().first;
}
int interception_receive(InterceptionContext, InterceptionDevice,
                         InterceptionStroke* stroke, unsigned int) {
  std::lock_guard<std::mutex> lock(mutex);
  if (strokes.empty()) return 0;
  *(Stroke*)stroke = strokes.front().second;
  strokes.pop_front();
  return 1;
}
// The driver drops what's sent to an unplugged keyboard
int interception_send(InterceptionContext, InterceptionDevice device,
                      const InterceptionStroke* stroke, unsigned int) {
  std::lock_guard<std::mutex> lock(mutex);
  if (connected.count(device)) send(*(const Stroke*)stroke);
  return 1;
}
unsigned int interception_get_hardware_id(InterceptionContext,
                                          InterceptionDevice device, void* id,
                                          unsigned int size) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!connected.count(device)) return 0;
  auto str = L"HID\\VID_000" + std::to_wstring(device) + L"&PID_0001";
  wcscpy_s((wchar_t*)id, size / 2, str.c_str());
  return (unsigned int)str.size() * 2;
}
int interception_is_keyboard(InterceptionDevice device) {
  return device >= 1 && device <= 10;
}
}

static nlohmann::json symbols;
static int failures = 0;

void press(int device, Stroke stroke) {
  std::lock_guard<std::mutex> lock(mutex);
  if (!isOpen) return send(stroke);
  strokes.push_back({device, stroke});
  hasStrokes.notify_all();
}

void press(int device, std::string key, bool isKeyDown) {
  int code = symbols[key][0];
  press(device, {(ushort)(code % 256),
                 (ushort)((isKeyDown ? 0 : INTERCEPTION_KEY_UP) |
                          (code > 255 ? INTERCEPTION_KEY_E0 : 0)),
                 0});
}

// Like a held key of a keyboard
void repeat(int device, std::string key, int ms) {
  for (int i = 0; i < ms / 20; i++) {
    press(device, key, true);
    Sleep(20);
  }
}

void check(std::string name, std::string expected, bool onlyEnd = false) {
  Sleep(60);
  std::lock_guard<std::mutex> lock(mutex);
  std::string stuck;
  for (auto code : down) stuck += " " + names[code];
  bool ok = stuck.empty() && (onlyEnd || got == expected);
  if (!ok) failures++;
  std::cout << (ok ? "ok: " : "FAIL: ") << name << std::endl;
  if (!ok)
    std::cout << "  expected: " << expected << "\n  actual:   " << got
              << "\n  left down:" << stuck << std::endl;
  got = "";
  down.clear();
}

int main(int argc, const char* argv[]) {
  if (argc != 2) return 2;
  symbols = Helpers::getJsonFile(argv[1]);
  for (auto& [name, symbol] : symbols.items()) names[symbol[0]] = name;
  auto symbolsJson = symbols.dump();
  auto getConfig = [](std::string rules) {
    return R"({ "profiles": [{ "delayUntilRepeat": 5000, "rules": [)" + rules +
           "] }] }";
  };
  auto config = getConfig(R"(
    { "from": ["AltL"], "optional": ["any"], "to": "CtrlL" },
    { "from": ["WinL"], "optional": ["any"] },
    { "from": ["Q"], "app": "explorer.exe", "to": "X" },
    { "from": ["NumLock"], "to": "Backspace" })");

  Keyboards keyboards;
  std::atomic<int> quits = 0;
  keyboards.onEmergencyQuit = [&] { quits++; };
  auto reset = [&] {
    keyboards.stop();
    connected = {1, 2};
    keyboards.start(config, symbolsJson, 0);
    Sleep(50);
    got = "";
  };

  reset();
  press(1, "AltL", true);
  press(1, "C", true);
  press(1, "C", false);
  press(1, "AltL", false);
  check("rules", "CtrlL:down C:down C:up CtrlL:up");

  // The desktop is a window of explorer.exe, this one is of this program
  foreground = GetShellWindow();
  auto ownWindow = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, NULL, NULL,
                                   NULL, NULL);
  if (foreground) {
    press(1, "Q", true);
    press(1, "Q", false);
    check("the app with the focus", "X:down X:up");
  }
  foreground = ownWindow;
  press(1, "Q", true);
  press(1, "Q", false);
  check("another app gets the focus", "Q:down Q:up");

  press(1, "WinL", true);
  std::thread holdWin([] { repeat(1, "WinL", 300); });
  keyboards.start(config, symbolsJson, 0);
  holdWin.join();
  press(1, "WinL", false);
  check("a silent key held while the config reloads", "");

  press(1, "AltL", true);
  press(1, "S", true);
  std::thread holdS([] { repeat(1, "S", 300); });
  keyboards.start(getConfig(R"({ "from": ["A"], "to": "B" })"), symbolsJson, 0);
  holdS.join();
  press(1, "S", false);
  press(1, "AltL", false);
  Sleep(200);
  press(1, "A", true);
  press(1, "A", false);
  check("a shortcut held while the config reloads, and then the new rules",
        "CtrlL:down S:down S:up CtrlL:up B:down B:up");

  reset();
  bool hasFailed = false;
  try {
    keyboards.start(getConfig(R"({ "from": ["NoExist"] })"), symbolsJson, 0);
  } catch (const std::exception&) {
    hasFailed = true;
  }
  press(1, "AltL", true);
  press(1, "AltL", false);
  check(hasFailed ? "a wrong config keeps the rules it had" : "no error",
        "CtrlL:down CtrlL:up");

  keyboards.stop();
  press(1, "WinL", true);
  keyboards.start(config, symbolsJson, 0);
  Sleep(50);
  repeat(1, "WinL", 100);
  press(1, "WinL", false);
  check("a key held since before starting is released", "", true);

  reset();
  press(1, "AltL", true);
  Sleep(50);
  { std::lock_guard<std::mutex> lock(mutex); connected = {2}; }
  Sleep(200);
  press(2, "A", true);
  press(2, "A", false);
  check("unplugging with a key held", "CtrlL:down CtrlL:up A:down A:up");

  reset();
  press(1, "AltL", true);
  press(2, "A", true);
  press(2, "A", false);
  Sleep(50);
  { std::lock_guard<std::mutex> lock(mutex); connected = {2}; }
  Sleep(200);
  check("unplugging with a key held, after using another keyboard",
        "CtrlL:down A:down A:up CtrlL:up");

  reset();
  press(1, "AltL", true);
  Sleep(50);
  { std::lock_guard<std::mutex> lock(mutex); connected = {}; }
  Sleep(200);
  check("unplugging the only keyboard with a key held", "CtrlL:down CtrlL:up");

  reset();
  press(1, {29, INTERCEPTION_KEY_E1, 0});
  press(1, {69, 0, 0});
  press(1, {29, INTERCEPTION_KEY_E1 | INTERCEPTION_KEY_UP, 0});
  press(1, {69, INTERCEPTION_KEY_UP, 0});
  check("Pause isn't NumLock", "E1:down NumLock:down E1:up NumLock:up");
  press(1, "NumLock", true);
  press(1, "NumLock", false);
  check("NumLock after Pause", "Backspace:down Backspace:up");

  press(1, "CtrlL", true);
  press(1, "Space", true);
  press(1, "Esc", true);
  Sleep(100);
  press(1, "Esc", false);
  press(1, "Space", false);
  press(1, "CtrlL", false);
  press(1, "AltL", true);
  press(1, "AltL", false);
  check(quits == 1 ? "the emergency keys give the keyboards back"
                   : "the emergency keys didn't quit",
        "CtrlL:down Space:down Space:up CtrlL:up Esc:up Space:up CtrlL:up "
        "AltL:down AltL:up");
  keyboards.stop();

  std::cout << (failures ? std::to_string(failures) + " FAILED" : "SUCCESS!")
            << std::endl;
  return failures ? 1 : 0;
}
