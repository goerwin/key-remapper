// Runtime tests of Windows: feeds keys to the Runtime and checks what it would
// send, without the driver. The time is fake.
// Usage: windowsRuntime <Windows/symbols.json>

#include <fstream>

#include "../Windows/Runtime.hpp"

static nlohmann::json symbols;
static std::map<unsigned short, std::string> names;
static std::string sent;
static double currentTime = 1000;
static int failures = 0;

void add(std::string event) { sent += (sent.empty() ? "" : " ") + event; }

void expect(std::string name, std::string expected) {
  if (sent == expected) {
    Helpers::print("ok: " + name);
  } else {
    failures++;
    Helpers::print("FAIL: " + name + "\n  expected: " + expected +
                   "\n  actual:   " + sent);
  }
  sent = "";
}

void check(std::string name, bool value) {
  if (!value) failures++;
  Helpers::print((value ? "ok: " : "FAIL: ") + name);
}

bool press(Runtime& runtime, std::string key, bool isKeyDown,
           std::string keyboard = "VID_0001&PID_0002") {
  return runtime.handleKey(symbols[key][0], isKeyDown, keyboard);
}

void tap(Runtime& runtime, std::string key) {
  press(runtime, key, true);
  press(runtime, key, false);
}

// Like the keyboards thread, which only wakes up when msUntilTimer is over
void wait(Runtime& runtime, double ms) {
  auto end = currentTime + ms;
  while (true) {
    auto timer = runtime.msUntilTimer();
    if (timer < 0 || currentTime + timer > end) break;
    currentTime += timer;
    runtime.tick();
  }
  currentTime = end;
}

int main(int argc, const char* argv[]) {
  if (argc != 2) return 2;
  symbols = Helpers::getJsonFile(argv[1]);
  for (auto& [name, symbol] : symbols.items()) names[symbol[0]] = name;
  auto symbolsJson = symbols.dump();

  std::string config = R"({ "profiles": [{
    "delayUntilRepeat": 100,
    "keyRepeatInterval": 20,
    "holdDelay": 300,
    "remaps": [
      { "from": "PrtScr", "to": "WinL", "keyboard": "VID_0001&PID_0002" }
    ],
    "rules": [
      { "from": ["H"], "modifiers": ["AltL"], "to": "LeftArrow" },
      { "from": ["Y"], "modifiers": ["AltL"], "optional": ["any"], "to": "RightArrow" },
      { "from": ["D"], "to": "Tab delay:60 Tab" },
      { "from": ["T"], "to": "text:á" },
      { "from": ["I"], "tap": "J", "hold": "K" },
      { "from": ["M"], "to": "Mute" },
      { "from": ["B"], "to": "BrightnessUp" },
      { "from": ["C"], "to": "RightClick" },
      { "from": ["W"], "to": "WinL X" },
      { "from": ["G"], "app": "app.exe", "to": "Q" }
    ]
  }] })";

  Runtime runtime;
  runtime.now = [] { return currentTime; };
  runtime.sendKey = [](unsigned short code, bool isKeyDown) {
    add(names[code] + (isKeyDown ? ":down" : ":up"));
  };
  runtime.sendText = [](std::string text) { add("text:" + text); };
  runtime.sendClick = [](Runtime::Button button, bool isDown) {
    add(std::string(button == Runtime::Button::Left ? "left" : "right") +
        (isDown ? ":down" : ":up"));
  };
  runtime.changeBrightness = [](int percent) {
    add("brightness:" + std::to_string(percent));
  };
  runtime.load(config, symbolsJson, 0);

  tap(runtime, "A");
  expect("a key without a rule", "A:down A:up");

  press(runtime, "A", true);
  press(runtime, "A", true);
  wait(runtime, 125);
  press(runtime, "A", false);
  wait(runtime, 200);
  expect("repeats by itself, ignoring the repeats of the keyboard",
         "A:down A:down A:down A:up");

  press(runtime, "A", true);
  press(runtime, "S", true);
  press(runtime, "A", false);
  wait(runtime, 100);
  press(runtime, "S", false);
  expect("only the last key repeats",
         "A:down S:down A:up S:down S:up");

  press(runtime, "ShiftL", true);
  wait(runtime, 500);
  press(runtime, "ShiftL", false);
  tap(runtime, "M");
  expect("modifiers don't repeat", "ShiftL:down ShiftL:up Mute:down Mute:up");

  press(runtime, "A", true);
  currentTime += 60000;
  runtime.tick();
  press(runtime, "A", false);
  expect("the repeats missed during a pause aren't sent",
         "A:down A:down A:up");

  tap(runtime, "AltL");
  expect("Alt alone opens its menu", "AltL:down AltL:up");
  press(runtime, "AltL", true);
  tap(runtime, "H");
  press(runtime, "AltL", false);
  expect("a rule that releases Alt doesn't open its menu",
         "AltL:down CtrlL:down CtrlL:up AltL:up LeftArrow:down LeftArrow:up "
         "AltL:down CtrlL:down CtrlL:up AltL:up");
  press(runtime, "AltL", true);
  tap(runtime, "H");
  tap(runtime, "X");
  press(runtime, "AltL", false);
  expect("a key after the rule already avoids the menu",
         "AltL:down CtrlL:down CtrlL:up AltL:up LeftArrow:down LeftArrow:up "
         "AltL:down X:down X:up AltL:up");
  press(runtime, "CtrlL", true);
  press(runtime, "AltL", true);
  tap(runtime, "Y");
  tap(runtime, "X");
  press(runtime, "AltL", false);
  press(runtime, "CtrlL", false);
  expect("avoiding the menu keeps a held Ctrl",
         "CtrlL:down AltL:down CtrlL:down AltL:up RightArrow:down "
         "RightArrow:up AltL:down X:down X:up AltL:up CtrlL:up");
  press(runtime, "AltL", true);
  tap(runtime, "X");
  tap(runtime, "H");
  press(runtime, "AltL", false);
  sent = "";
  tap(runtime, "W");
  expect("a rule can open the menu", "WinL:down WinL:up X:down X:up");

  press(runtime, "D", true);
  press(runtime, "D", false);
  tap(runtime, "A");
  expect("a delay holds what comes later", "Tab:down Tab:up");
  wait(runtime, 60);
  expect("after the delay", "Tab:down Tab:up A:down A:up");

  press(runtime, "T", true);
  wait(runtime, 500);
  press(runtime, "T", false);
  expect("a text is sent once", "text:á");

  tap(runtime, "I");
  expect("tap", "J:down J:up");
  press(runtime, "I", true);
  for (int i = 0; i < 10; i++) {
    wait(runtime, 33);
    press(runtime, "I", true);
  }
  press(runtime, "I", false);
  expect("hold, with the keyboard repeating the key", "K:down K:up");

  tap(runtime, "C");
  press(runtime, "B", true);
  wait(runtime, 100);
  press(runtime, "B", false);
  expect("clicks and brightness",
         "right:down right:up brightness:10 brightness:10");

  auto changeBrightness = runtime.changeBrightness;
  int changes = 0;
  runtime.changeBrightness = [&](int) {
    currentTime += 30;
    if (++changes < 50) return;
    Helpers::print("FAIL: tick never returns when an action is slow");
    exit(1);
  };
  press(runtime, "B", true);
  currentTime += 100;
  runtime.tick();
  press(runtime, "B", false);
  runtime.changeBrightness = changeBrightness;
  check("tick returns when an action takes longer than the repeat interval",
        changes == 2);

  tap(runtime, "PrtScr");
  press(runtime, "PrtScr", true, "VID_0003&PID_0004");
  press(runtime, "PrtScr", false, "VID_0003&PID_0004");
  expect("a remap of only one keyboard",
         "WinL:down WinL:up PrtScr:down PrtScr:up");

  tap(runtime, "G");
  runtime.setAppName("app.exe");
  tap(runtime, "G");
  expect("a rule of only one app", "G:down G:up Q:down Q:up");

  check("keys without a name aren't handled",
        !runtime.handleKey(999, true, "") && !runtime.handleKey(999, false, ""));
  check("the release of a key held before starting isn't handled",
        !press(runtime, "A", false));
  expect("they send nothing", "");

  press(runtime, "C", true);
  press(runtime, "ShiftL", true);
  check("is holding keys", runtime.isHoldingKeys());
  runtime.release();
  expect("release", "right:down ShiftL:down ShiftL:up right:up");
  check("isn't holding keys", !runtime.isHoldingKeys());
  wait(runtime, 1000);
  expect("nothing is sent after release", "");

  for (std::string invalid :
       {"{}", R"({ "profiles": [] })", R"({ "profiles": [1] })", "{",
        R"({ "profiles": [{ "rules": [{ "from": ["A"], "to": "NoExist" }] }] })"}) {
    bool hasFailed = false;
    try {
      runtime.load(invalid, symbolsJson, 0);
    } catch (const std::exception&) {
      hasFailed = true;
    }
    check("invalid config: " + invalid, hasFailed);
  }

  Helpers::print(failures ? std::to_string(failures) + " FAILED" : "SUCCESS!");
  return failures ? 1 : 0;
}
