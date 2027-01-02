#pragma once

#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "../Common/Config.hpp"
#include "../Engine/Helpers.hpp"
#include "../Engine/KeyRemapper.hpp"

// Applies the KeyRemapper rules to the keys it's given and sends the results.
// It has no threads or timers: its owner calls handleKey, and tick when
// msUntilTimer is over
class Runtime {
  typedef unsigned short ushort;

 public:
  enum class Button { Left, Right };

  // What reaches Windows. Replaceable for the tests
  std::function<void(ushort code, bool isKeyDown)> sendKey;
  std::function<void(std::string text)> sendText;
  std::function<void(Button button, bool isDown)> sendClick;
  std::function<void(int percent)> changeBrightness;
  std::function<double()> now;  // in ms

  // In ms, for the profiles that don't set them
  int defaultDelayUntilRepeat = 250;
  int defaultKeyRepeatInterval = 25;

  // Throws on invalid JSON or profiles
  void load(std::string configJson, std::string symbolsJson, int profileIdx) {
    auto profile = Config::getProfile(configJson, profileIdx);
    auto symbols = nlohmann::json::parse(symbolsJson, nullptr, true, true);

    auto newKeyRemapper = std::make_unique<KeyRemapper>(profile, symbols);
    newKeyRemapper->now = now;
    delayUntilRepeat =
        profile.value("delayUntilRepeat", defaultDelayUntilRepeat);
    // At least 1, or it would never stop repeating
    keyRepeatInterval = (std::max)(
        1, profile.value("keyRepeatInterval", defaultKeyRepeatInterval));

    codes.clear();
    for (auto& [name, symbol] : symbols.items()) codes[name] = symbol[0];
    knownCodes.clear();
    for (auto& [_, code] : codes) knownCodes.insert(code);

    keyRemapper = std::move(newKeyRemapper);
    heldKeys.clear();
    sentKeys.clear();
    clearTimers();
  }

  void setAppName(std::string appName) { keyRemapper->setAppName(appName); }

  void setLogCb(std::function<void(std::string)> onLog) {
    keyRemapper->setApplyKeysCb([onLog](std::string appName, std::string kbId,
                                        std::string, std::string keys) {
      onLog("App: " + appName + "\nKeyboard: " + kbId + "\nKeys: " + keys);
    });
  }

  // False when the key has to reach Windows untouched: it has no name, or it
  // was already held before the remapper started
  bool handleKey(ushort code, bool isKeyDown, std::string keyboard) {
    if (!knownCodes.count(code)) return false;
    if (!isKeyDown && !heldKeys.erase(code)) return false;
    // A held keyboard key keeps sending key downs
    if (isKeyDown && !heldKeys.insert(code).second) return true;

    keyRemapper->setKeyboard(keyboard, "");
    holdTime = NEVER;
    isSendingUp = !isKeyDown;
    menuKey = (isKeyDown || isLastKeyRestored) && isMenuKey(lastKey) ? lastKey : 0;

    sendKeyEvents(keyRemapper->applyKeys({{"", code, isKeyDown}}));

    auto holdDelay = keyRemapper->getHoldDelay();
    if (holdDelay >= 0) holdTime = now() + holdDelay;
    return true;
  }

  // ms until tick has something to do, -1 for never
  int msUntilTimer() {
    auto time = nextTimer();
    if (time == NEVER) return -1;
    return (int)(std::max)(0.0, std::ceil(time - now()));
  }

  void tick() {
    // Not the current time of each turn, or it would never end when sending
    // takes longer than the repeat interval
    auto end = now();
    for (auto time = nextTimer(); time <= end; time = nextTimer()) {
      if (time == delayTime) {
        delayTime = NEVER;
        sendKeyEvents({});
      } else if (time == holdTime) {
        holdTime = NEVER;
        menuKey = 0;
        sendKeyEvents(keyRemapper->applyHold());
      } else {
        // After a pause (eg. sleep) the missed repeats aren't sent
        repeatTime += keyRepeatInterval;
        if (repeatTime < now()) repeatTime = now() + keyRepeatInterval;
        sendDown(repeatKey.code);
      }
    }
  }

  // Releases everything that's still down and forgets the held keys
  void release() {
    if (!keyRemapper) return;
    clearTimers();
    for (auto it = sentKeys.rbegin(); it != sentKeys.rend(); it++)
      sendUp(*it);
    sentKeys.clear();
    heldKeys.clear();
    keyRemapper->reset();
  }

  bool isHoldingKeys() { return !heldKeys.empty(); }

 private:
  static constexpr double NEVER = 1e300;

  std::unique_ptr<KeyRemapper> keyRemapper;
  std::map<std::string, ushort> codes;  // key name -> code
  std::set<ushort> knownCodes;
  std::set<ushort> heldKeys;     // physically
  std::vector<ushort> sentKeys;  // sent down that are still down, in order
  // Waiting for a delay to be over
  std::deque<KeyRemapper::KeyEvent> pendingKeyEvents;
  int delayUntilRepeat = 250;
  int keyRepeatInterval = 25;
  double holdTime = NEVER;
  double delayTime = NEVER;
  double repeatTime = NEVER;
  KeyRemapper::KeyEvent repeatKey;
  ushort lastKey = 0;  // the last one sent, 0 if it was released
  // Pressed by the release of another key, which doesn't count as pressing it
  bool isLastKeyRestored = false;
  bool isSendingUp = false;
  ushort menuKey = 0;

  double nextTimer() {
    return (std::min)({holdTime, delayTime, repeatTime});
  }

  void clearTimers() {
    holdTime = delayTime = repeatTime = NEVER;
    pendingKeyEvents.clear();
    lastKey = menuKey = 0;
  }

  // Windows opens a menu when one of them is pressed and released alone
  bool isMenuKey(ushort code) {
    for (auto name : {"AltL", "AltR", "WinL", "WinR"})
      if (codes[name] == code) return true;
    return false;
  }

  // With any other key. A Ctrl that's held only repeats, it can't be released
  void avoidMenu() {
    for (auto name : {"CtrlL", "CtrlR"})
      if (std::count(sentKeys.begin(), sentKeys.end(), codes[name]))
        return sendKey(codes[name], true);
    sendKey(codes["CtrlL"], true);
    sendKey(codes["CtrlL"], false);
  }

  static bool isRepeating(const std::string& name) {
    static const std::set<std::string> others = {
        "WinL",      "WinR",       "AltL",       "AltR",   "CtrlL",
        "CtrlR",     "ShiftL",     "ShiftR",     "Caps",   "NumLock",
        "PrtScr",    "ScrollLock", "Rewind",     "Mute",   "PlayPause",
        "LeftClick", "RightClick", "FastForward"};
    return !others.count(name);
  }

  // In order. A delay holds the events after it, also the ones that come
  // later, until it's over
  void sendKeyEvents(const KeyRemapper::KeyEvents& keyEvents) {
    pendingKeyEvents.insert(pendingKeyEvents.end(), keyEvents.begin(),
                            keyEvents.end());

    while (delayTime == NEVER && !pendingKeyEvents.empty()) {
      auto keyEvent = pendingKeyEvents.front();
      pendingKeyEvents.pop_front();

      if (keyEvent.name == "delay")
        delayTime = now() + keyEvent.delay;
      else if (keyEvent.name == "text")
        sendText(keyEvent.text);
      else
        sendKeyEvent(keyEvent);
    }
  }

  void sendKeyEvent(const KeyRemapper::KeyEvent& keyEvent) {
    auto code = keyEvent.code;

    if (!keyEvent.isKeyDown) {
      // The user didn't press it alone, so it shouldn't open its menu
      if (menuKey && code == menuKey) avoidMenu();
      menuKey = 0;
      if (repeatKey.code == code) repeatTime = NEVER;
      sentKeys.erase(std::remove(sentKeys.begin(), sentKeys.end(), code),
                     sentKeys.end());
      return sendUp(code);
    }

    menuKey = 0;
    lastKey = code;
    isLastKeyRestored = isSendingUp;
    sentKeys.erase(std::remove(sentKeys.begin(), sentKeys.end(), code),
                   sentKeys.end());
    sentKeys.push_back(code);
    sendDown(code);

    // Like a keyboard, only the last key repeats
    repeatKey = keyEvent;
    repeatTime = keyEvent.repeats && isRepeating(keyEvent.name)
                     ? now() + delayUntilRepeat
                     : NEVER;
  }

  void sendDown(ushort code) {
    if (code == codes["LeftClick"])
      sendClick(Button::Left, true);
    else if (code == codes["RightClick"])
      sendClick(Button::Right, true);
    else if (code == codes["BrightnessDown"])
      changeBrightness(-10);
    else if (code == codes["BrightnessUp"])
      changeBrightness(10);
    else
      sendKey(code, true);
  }

  void sendUp(ushort code) {
    lastKey = 0;
    if (code == codes["LeftClick"])
      sendClick(Button::Left, false);
    else if (code == codes["RightClick"])
      sendClick(Button::Right, false);
    else if (code != codes["BrightnessDown"] && code != codes["BrightnessUp"])
      sendKey(code, false);
  }
};
