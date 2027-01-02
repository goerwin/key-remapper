#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <thread>

#include "./Runtime.hpp"
#include "./vendors/interception/interception.h"

// Takes the keys of all the keyboards with the Interception driver, runs them
// through the Runtime and sends the results back to the driver. While it's
// stopped, and if this process dies, Windows gets the keys directly
class Keyboards {
 public:
  // Called from the keyboards thread. It doesn't keep the keyboards by then,
  // but stop still has to be called
  std::function<void(std::string)> onError = [](std::string) {};
  std::function<void()> onEmergencyQuit = [] {};
  std::function<void(std::string)> onLog = [](std::string) {};
  // It's slow, so it can't be done in the keyboards thread
  std::function<void(int percent)> onBrightness = [](int) {};

  std::atomic<bool> isLogging = false;

  ~Keyboards() { stop(); }

  // config and symbols are JSON, with the config imports already resolved. When
  // it throws it stays as it was, stopped or with the rules it had
  void start(std::string config, std::string symbols, int profileIdx) {
    auto newRuntime = createRuntime(config, symbols, profileIdx);
    if (isRunning) {
      std::lock_guard<std::mutex> lock(mutex);
      nextRuntime = std::move(newRuntime);
      return;
    }

    stop();
    context = interception_create_context();
    if (!context)
      throw std::runtime_error(
          "The Interception driver isn't running. Restart Windows if you just "
          "installed KeyRemapper, or install it again.");

    runtime = std::move(newRuntime);
    nextRuntime = nullptr;
    isRunning = true;
    isDone = false;
    thread = std::thread([this] { run(); });
    watchdog = std::thread([this] { watch(); });
  }

  void stop() {
    isRunning = false;
    if (thread.joinable()) thread.join();
    if (watchdog.joinable()) watchdog.join();
  }

  bool isStarted() { return isRunning; }

 private:
  typedef unsigned short ushort;
  // Codes of the driver
  static constexpr ushort ESC = 1, CTRL_L = 29, SPACE = 57, NUM_LOCK = 69;
  static constexpr ushort EXTENDED = 256;  // as in symbols.json

  std::unique_ptr<Runtime> runtime;
  InterceptionContext context = NULL;
  std::atomic<bool> isRunning = false;
  std::atomic<bool> isDone = true;  // the keyboards thread
  std::atomic<unsigned> heartbeat = 0;
  std::thread thread, watchdog;
  InterceptionDevice keyboard = 0;  // the last one used
  std::map<ushort, InterceptionDevice> heldKeys;  // the ones of the runtime
  std::set<ushort> emergencyKeys;                 // the held ones
  // Windows had them down before starting, so it also needs their release
  std::set<ushort> oldKeys;
  bool isPause = false;
  DWORD appPid = 0;
  std::string appName;
  std::mutex mutex;  // of nextRuntime, which both threads use
  std::unique_ptr<Runtime> nextRuntime;

  static double now() {
    LARGE_INTEGER frequency, counter;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return counter.QuadPart * 1000.0 / frequency.QuadPart;
  }

  std::unique_ptr<Runtime> createRuntime(std::string config,
                                         std::string symbols, int profileIdx) {
    auto result = std::make_unique<Runtime>();
    result->now = now;
    result->sendKey = [this](ushort code, bool isKeyDown) {
      sendKey(code, isKeyDown);
    };
    result->sendText = sendText;
    result->sendClick = [this](Runtime::Button button, bool isDown) {
      sendClick(button, isDown);
    };
    result->changeBrightness = onBrightness;
    readRepeatSettings(*result);
    result->load(config, symbols, profileIdx);
    result->setLogCb([this](std::string log) {
      if (isLogging) onLog(log);
    });
    return result;
  }

  // The ones in the keyboard settings of Windows
  static void readRepeatSettings(Runtime& runtime) {
    int delay;    // 0 to 3, 250ms to 1s
    DWORD speed;  // 0 to 31, 2.5 to 30 per second
    if (SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &delay, 0))
      runtime.defaultDelayUntilRepeat = (delay + 1) * 250;
    if (SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &speed, 0))
      runtime.defaultKeyRepeatInterval =
          (int)(1000 / (2.5 + speed * 27.5 / 31));
  }

  void run() {
    std::string error;
    bool isEmergency = false;

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    heldKeys.clear();
    emergencyKeys.clear();
    isPause = false;
    interception_set_filter(context, interception_is_keyboard,
                            INTERCEPTION_FILTER_KEY_ALL);
    readOldKeys();

    try {
      while (isRunning && !isEmergency) {
        heartbeat++;
        useNextRuntime();
        const int maxWait = 100;  // to notice stop
        auto timer = runtime->msUntilTimer();
        auto start = now();
        auto device = interception_wait_with_timeout(
            context, timer < 0 ? maxWait : (std::min)(timer, maxWait));

        InterceptionKeyStroke stroke;
        if (interception_is_keyboard(device) &&
            interception_receive(context, device, (InterceptionStroke*)&stroke,
                                 1) > 0)
          isEmergency = handleStroke(device, stroke);
        // It answers at once when it fails
        else if (timer != 0 && now() - start < 1)
          Sleep(1);

        releaseUnpluggedKeys();
        runtime->tick();
      }
    } catch (const std::exception& err) {
      error = err.what();
    } catch (...) {
      error = "Unknown error";
    }

    runtime->release();
    interception_destroy_context(context);
    isRunning = false;
    isDone = true;

    if (isEmergency) onEmergencyQuit();
    if (!error.empty()) onError(error);
  }

  // If the keyboards thread hangs nobody can type, so it kills this process.
  // It counts its own turns because the whole process is paused during sleep
  void watch() {
    unsigned lastHeartbeat = heartbeat;
    for (int turns = 0; !isDone && turns < 30; turns++) {
      Sleep(100);
      if (heartbeat != lastHeartbeat) turns = 0;
      lastHeartbeat = heartbeat;
    }
    if (!isDone) TerminateProcess(GetCurrentProcess(), 1);
  }

  // The held keys belong to the rules that got them, so it waits for their
  // release
  void useNextRuntime() {
    std::lock_guard<std::mutex> lock(mutex);
    if (!nextRuntime || runtime->isHoldingKeys()) return;
    runtime->release();
    runtime = std::move(nextRuntime);
  }

  void readOldKeys() {
    oldKeys.clear();
    for (ushort code = 1; code < 2 * EXTENDED; code++) {
      auto vkCode = MapVirtualKeyW(
          code % EXTENDED + (code >= EXTENDED ? 0xE000 : 0),
          MAPVK_VSC_TO_VK_EX);
      if (vkCode && GetAsyncKeyState(vkCode) & 0x8000) oldKeys.insert(code);
    }
  }

  // The key ups of a keyboard unplugged with held keys never come
  void releaseUnpluggedKeys() {
    std::set<InterceptionDevice> devices;
    for (auto& [_, device] : heldKeys) devices.insert(device);
    for (auto device : devices) {
      if (!getHardwareId(device).empty()) continue;
      for (auto it = heldKeys.begin(); it != heldKeys.end();) {
        auto [code, keyDevice] = *it;
        if (keyDevice != device) {
          it++;
          continue;
        }
        it = heldKeys.erase(it);
        emergencyKeys.erase(code);
        runtime->handleKey(code, false, "");
      }
    }
  }

  // True when the keys to quit are held: left Ctrl + Space + Esc
  bool handleStroke(InterceptionDevice device, InterceptionKeyStroke stroke) {
    keyboard = device;
    bool isKeyDown = !(stroke.state & INTERCEPTION_KEY_UP);
    ushort code = stroke.code;
    if (stroke.state & INTERCEPTION_KEY_E0) code += EXTENDED;

    if (code == ESC || code == CTRL_L || code == SPACE) {
      if (isKeyDown)
        emergencyKeys.insert(code);
      else
        emergencyKeys.erase(code);
      if (emergencyKeys.size() == 3) return true;
    }

    // Pause is Ctrl with its own flag and then NumLock
    bool isPauseEnd = isPause && code == NUM_LOCK;
    isPause = stroke.state & INTERCEPTION_KEY_E1;
    bool isOldKey = oldKeys.count(code);
    if (!isKeyDown) oldKeys.erase(code);
    if (isPauseEnd || isOldKey) {
      interception_send(context, device, (InterceptionStroke*)&stroke, 1);
      return false;
    }

    // Keyboards wrap some keys in these fake shifts
    if (code == 42 + EXTENDED || code == 54 + EXTENDED) return false;
    // PrtScr sends another code with Alt
    if (code == 84) code = 55 + EXTENDED;

    runtime->setAppName(getAppName());

    // Other flags are for keys without a name (eg. Pause)
    bool isPlain =
        !(stroke.state & ~(INTERCEPTION_KEY_UP | INTERCEPTION_KEY_E0));
    if (!isPlain || !runtime->handleKey(code, isKeyDown, getId(device)))
      interception_send(context, device, (InterceptionStroke*)&stroke, 1);
    else if (isKeyDown)
      heldKeys.emplace(code, device);
    else
      heldKeys.erase(code);
    return false;
  }

  // The one with the focus. Windows has events for its changes, but after
  // Alt + Tab the last one is for the app switcher (explorer.exe)
  std::string getAppName() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid == appPid) return appName;

    appPid = pid;
    wchar_t path[1024] = {};
    DWORD size = 1024;
    auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
      QueryFullProcessImageNameW(process, 0, path, &size);
      CloseHandle(process);
    }
    std::wstring name = path;
    return appName = toUtf8(name.substr(name.find_last_of(L'\\') + 1));
  }

  // Empty when there's nothing connected there
  std::string getHardwareId(InterceptionDevice device) {
    wchar_t id[512] = {};
    auto size =
        interception_get_hardware_id(context, device, id, sizeof(id) - 2);
    // It's a list, the first one is the most specific
    return size ? toUtf8(id) : "";
  }

  // "VID_0B05&PID_19B6", or the whole hardware id for keyboards without it
  std::string getId(InterceptionDevice device) {
    static const std::regex idRegex("VID_[0-9A-F]{4}&PID_[0-9A-F]{4}");
    auto hardwareId = getHardwareId(device);
    std::smatch match;
    return std::regex_search(hardwareId, match, idRegex) ? match.str()
                                                         : hardwareId;
  }

  void sendKey(ushort code, bool isKeyDown) {
    // The driver drops what's sent to an unplugged keyboard
    for (int i = 0; i < INTERCEPTION_MAX_KEYBOARD; i++)
      if (getHardwareId(keyboard).empty()) keyboard = INTERCEPTION_KEYBOARD(i);

    if (getHardwareId(keyboard).empty()) {
      INPUT input = {};
      input.type = INPUT_KEYBOARD;
      input.ki.wScan = code % EXTENDED;
      input.ki.dwFlags = KEYEVENTF_SCANCODE |
                         (isKeyDown ? 0 : KEYEVENTF_KEYUP) |
                         (code >= EXTENDED ? KEYEVENTF_EXTENDEDKEY : 0);
      SendInput(1, &input, sizeof(INPUT));
      return;
    }

    InterceptionKeyStroke stroke = {};
    stroke.code = code % EXTENDED;
    stroke.state = (isKeyDown ? INTERCEPTION_KEY_DOWN : INTERCEPTION_KEY_UP) |
                   (code >= EXTENDED ? INTERCEPTION_KEY_E0 : 0);
    interception_send(context, keyboard, (InterceptionStroke*)&stroke, 1);
  }

  void sendClick(Runtime::Button button, bool isDown) {
    bool isLeft = button == Runtime::Button::Left;

    for (int i = 0; i < INTERCEPTION_MAX_MOUSE; i++) {
      auto mouse = INTERCEPTION_MOUSE(i);
      if (getHardwareId(mouse).empty()) continue;
      InterceptionMouseStroke stroke = {};
      stroke.state = isLeft ? (isDown ? INTERCEPTION_MOUSE_LEFT_BUTTON_DOWN
                                      : INTERCEPTION_MOUSE_LEFT_BUTTON_UP)
                            : (isDown ? INTERCEPTION_MOUSE_RIGHT_BUTTON_DOWN
                                      : INTERCEPTION_MOUSE_RIGHT_BUTTON_UP);
      interception_send(context, mouse, (InterceptionStroke*)&stroke, 1);
      return;
    }

    // Without a mouse. It doesn't reach the apps opened as administrator
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags =
        isLeft ? (isDown ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP)
               : (isDown ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP);
    SendInput(1, &input, sizeof(INPUT));
  }

  static void sendText(std::string text) {
    std::vector<INPUT> inputs;
    for (auto character : toUtf16(text)) {
      INPUT input = {};
      input.type = INPUT_KEYBOARD;
      input.ki.wScan = character;
      input.ki.dwFlags = KEYEVENTF_UNICODE;
      inputs.push_back(input);
      input.ki.dwFlags |= KEYEVENTF_KEYUP;
      inputs.push_back(input);
    }
    SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT));
  }

 public:
  static std::string toUtf8(const std::wstring& str) {
    int size = WideCharToMultiByte(CP_UTF8, 0, str.c_str(), (int)str.size(),
                                   NULL, 0, NULL, NULL);
    std::string result(size, 0);
    WideCharToMultiByte(CP_UTF8, 0, str.c_str(), (int)str.size(), &result[0],
                        size, NULL, NULL);
    return result;
  }

  static std::wstring toUtf16(const std::string& str) {
    int size =
        MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), NULL, 0);
    std::wstring result(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), &result[0],
                        size);
    return result;
  }
};
