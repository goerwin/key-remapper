#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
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

  // config and symbols are JSON, with the config imports already resolved. It
  // stays stopped when it throws
  void start(std::string config, std::string symbols, int profileIdx) {
    stop();

    runtime.now = now;
    runtime.sendKey = [this](ushort code, bool isKeyDown) {
      sendKey(code, isKeyDown);
    };
    runtime.sendText = sendText;
    runtime.sendClick = [this](Runtime::Button button, bool isDown) {
      sendClick(button, isDown);
    };
    runtime.changeBrightness = onBrightness;
    readRepeatSettings();
    runtime.load(config, symbols, profileIdx);
    runtime.setLogCb([this](std::string log) {
      if (isLogging) onLog(log);
    });

    context = interception_create_context();
    if (!context)
      throw std::runtime_error(
          "The Interception driver isn't running. Restart Windows if you just "
          "installed KeyRemapper, or install it again.");

    isRunning = true;
    thread = std::thread([this] { run(); });
    watchdog = std::thread([this] { watch(); });
  }

  void stop() {
    isRunning = false;
    if (thread.joinable()) thread.join();
    if (watchdog.joinable()) watchdog.join();
  }

  void setAppName(std::string name) {
    std::lock_guard<std::mutex> lock(appNameMutex);
    appName = name;
  }

 private:
  typedef unsigned short ushort;
  // Codes of the driver
  static constexpr ushort ESC = 1, CTRL_L = 29, SPACE = 57;
  static constexpr ushort EXTENDED = 256;  // as in symbols.json

  Runtime runtime;
  InterceptionContext context = NULL;
  std::atomic<bool> isRunning = false;
  std::atomic<unsigned> heartbeat = 0;
  std::thread thread, watchdog;
  InterceptionDevice keyboard = 0;  // the last one used
  std::set<ushort> emergencyKeys;   // the held ones
  std::mutex appNameMutex;
  std::string appName;

  static double now() {
    LARGE_INTEGER frequency, counter;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return counter.QuadPart * 1000.0 / frequency.QuadPart;
  }

  // The ones in the keyboard settings of Windows
  void readRepeatSettings() {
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
    emergencyKeys.clear();
    interception_set_filter(context, interception_is_keyboard,
                            INTERCEPTION_FILTER_KEY_ALL);

    try {
      while (isRunning && !isEmergency) {
        heartbeat++;
        const int maxWait = 100;  // to notice stop
        auto timer = runtime.msUntilTimer();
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

        // The key ups of a keyboard unplugged with held keys never come
        if (runtime.isHoldingKeys() && getHardwareId(keyboard).empty())
          runtime.release();
        runtime.tick();
      }
    } catch (const std::exception& err) {
      error = err.what();
    } catch (...) {
      error = "Unknown error";
    }

    runtime.release();
    interception_destroy_context(context);
    isRunning = false;

    if (isEmergency) onEmergencyQuit();
    if (!error.empty()) onError(error);
  }

  // If the keyboards thread hangs nobody can type, so it kills this process.
  // It counts its own turns because the whole process is paused during sleep
  void watch() {
    unsigned lastHeartbeat = heartbeat;
    for (int turns = 0; isRunning && turns < 30; turns++) {
      Sleep(100);
      if (heartbeat != lastHeartbeat) turns = 0;
      lastHeartbeat = heartbeat;
    }
    if (isRunning) TerminateProcess(GetCurrentProcess(), 1);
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

    // Keyboards wrap some keys in these fake shifts
    if (code == 42 + EXTENDED || code == 54 + EXTENDED) return false;
    // PrtScr sends another code with Alt
    if (code == 84) code = 55 + EXTENDED;

    {
      std::lock_guard<std::mutex> lock(appNameMutex);
      runtime.setAppName(appName);
    }

    // Other flags are for keys without a name (eg. Pause)
    bool isPlain =
        !(stroke.state & ~(INTERCEPTION_KEY_UP | INTERCEPTION_KEY_E0));
    if (!isPlain || !runtime.handleKey(code, isKeyDown, getId(device)))
      interception_send(context, device, (InterceptionStroke*)&stroke, 1);
    return false;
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
