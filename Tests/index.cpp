#include <filesystem>
#include <iostream>

#include "../Engine/Helpers.hpp"
#include "../Engine/KeyRemapper.hpp"
#include "../Engine/TestHelpers.hpp"
#include "../Engine/vendors/json.hpp"

using json = nlohmann::json;

void expect(bool value, std::string errorMsg) {
  if (value) return;

  Helpers::print("Error: " + errorMsg);
  exit(1);
}

bool throws(std::function<void()> fn) {
  try {
    fn();
  } catch (const std::runtime_error &) {
    return true;
  }
  return false;
}

int main(int argc, const char *argv[]) {
  auto dirPath = std::filesystem::path(argv[0]).parent_path().generic_string();

  auto symbols = Helpers::getJsonFile(
      dirPath + "/../KeyRemapper/Resources/symbols.json");

  auto windowsSymbols =
      Helpers::getJsonFile(dirPath + "/../Windows/symbols.json");

  for (std::string name : {"to", "modifiers", "clicks", "conditions",
                           "variables", "taps", "holds", "keys", "vim",
                           "windows"}) {
    auto profile = Helpers::getJsonFile(dirPath + "/" + name + ".json");
    auto results = TestHelpers::runTests(
        profile["tests"], profile, name == "windows" ? windowsSymbols : symbols);

    expect(!results.is_null() && int(results["testsSize"]) > 0,
           name + ".json: no tests ran");
    Helpers::print(name + ".json: " + std::string(results["message"]));
    expect(bool(results["ok"]), results["message"]);
  }

  // Key events from and to strings

  KeyRemapper keyRemapper(json::object(), symbols);
  auto keyEvents = keyRemapper.getKeyEventsFromString(
      "A CmdL+B:down CmdL+B:up delay:25 NoExist");
  expect(keyRemapper.stringifyKeyEvents(keyEvents) ==
             "A:down A:up CmdL:down B:down B:up CmdL:up delay:25 Unknown:down "
             "Unknown:up",
         "getKeyEventsFromString/stringifyKeyEvents");
  expect(keyEvents[2].code == 227 && keyEvents[2].isKeyDown &&
             keyEvents[3].code == 5 && !keyEvents[4].isKeyDown &&
             keyEvents[6].delay == 25,
         "getKeyEventsFromString codes, states and delays");

  // Key codes without a symbol are dropped

  expect(keyRemapper.applyKeys({{"", 999, true}, {"", 4, true}}).size() ==
             1,
         "applyKeys with an unknown key code");

  // Only the keys of a hold don't repeat

  KeyRemapper holdKeyRemapper(
      json::parse(R"({ "rules": [{ "from": ["A"], "to": "B", "hold": "C" }] })"),
      symbols);
  auto toEvents = holdKeyRemapper.applyKeys(
      holdKeyRemapper.getKeyEventsFromString("A:down"));
  auto holdEvents = holdKeyRemapper.applyHold();
  expect(holdKeyRemapper.stringifyKeyEvents(toEvents) == "B:down" &&
             toEvents[0].repeats &&
             holdKeyRemapper.stringifyKeyEvents(holdEvents) == "C:down" &&
             !holdEvents[0].repeats,
         "repeats of to and hold");

  Helpers::print("Key events tests passed");

  for (std::string modifier : {"AltL", "AltR", "CmdL", "CmdR", "CtrlL",
                               "CtrlR", "ShiftL", "ShiftR", "Fn"}) {
    auto profile = json::parse(R"({"rules": [
      {"from": ["AltL"], "optional": ["any"], "to": "AltL set:mode", "afterKeyUp": "unset:mode"},
      {"from": ["C"], "optional": ["any"], "if": "mode", "to": "AltL:up LeftClick"}
    ]})");
    profile["rules"][0]["from"] = {modifier};
    profile["rules"][0]["to"] = modifier + " set:mode";
    profile["rules"][1]["to"] = modifier + ":up LeftClick";
    auto results = TestHelpers::runTests(
        json::array({json::array({modifier + ":down C " + modifier + ":up",
                                 modifier + ":down " + modifier + ":up LeftClick"})}),
        profile, symbols);
    expect(bool(results["ok"]), modifier + ": " + std::string(results["message"]));
  }
  Helpers::print("Variable click modes passed for all modifiers");

  // Invalid profiles fail when they load

  for (auto profile : {
           R"({ "keybindings": [] })",
           R"({ "tapDelay": "100" })",
           R"({ "rules": {} })",
           R"({ "rules": [{ "to": "A" }] })",
           R"({ "rules": [{ "from": [] }] })",
           R"({ "rules": [{ "from": ["NoExist"] }] })",
           R"({ "rules": [{ "keys": ["A"] }] })",
           R"({ "rules": [{ "from": ["A"], "send": "B" }] })",
           R"({ "rules": [{ "from": ["A"], "modifiers": ["NoExist"] }] })",
           R"({ "rules": [{ "from": ["A"], "optional": ["NoExist"] }] })",
           R"({ "rules": [{ "from": ["A"], "app": 1 }] })",
           R"({ "rules": [{ "from": ["A"], "to": "NoExist" }] })",
           R"({ "rules": [{ "from": ["A"], "to": "B:down" }] })",
           R"({ "rules": [{ "from": ["A"], "to": "B:repeat" }] })",
           R"({ "rules": [{ "from": ["A"], "tap": "delay:x" }] })",
           R"({ "rules": [{ "from": ["A"], "to": "text:" }] })",
           R"({ "rules": [{ "from": ["A", "B"], "hold": ["C"] }] })",
           R"({ "rules": [{ "from": ["A"], "to": ["C", 1] }] })",
           R"({ "rules": [{ "from": ["A"], "set": "a" }] })",
           R"({ "rules": [{ "from": ["A"], "to": "set:" }] })",
           R"({ "rules": [{ "from": ["A"], "afterKeyUp": "unset:F18" }] })",
           R"({ "rules": [{ "from": ["A"], "afterKeyUp": "B:down" }] })",
           R"({ "rules": [{ "from": ["A"], "if": ["F18"] }] })",
           R"({ "rules": [{ "from": ["A"], "unless": "" }] })",
           R"({ "rules": [{ "from": ["A"], "unless": { "a": true } }] })",
           R"({ "remaps": [{ "from": "A" }] })",
           R"({ "remaps": [{ "from": "A", "to": "NoExist" }] })",
           R"({ "remaps": [{ "from": "A", "to": "B", "if": {} }] })",
       }) {
    expect(throws([&] { KeyRemapper(json::parse(profile), symbols); }),
           std::string("no error for the profile ") + profile);
  }

  expect(!throws([&] {
           KeyRemapper(json::parse(R"({
             "name": "Profile",
             "tapDelay": 100,
             "holdDelay": 300,
             "remaps": [{ "from": "A", "to": "B", "app": ["com.app"] }],
             "rules": [{
               "from": ["A", "B"],
               "modifiers": ["CmdL", "F"],
               "optional": ["any"],
               "keyboard": "1",
               "if": ["b", "c"],
               "unless": "d",
               "to": ["CmdL+C delay:5 currentKey set:a", "D"],
               "afterKeyUp": "unset:a E"
             }]
           })"),
                       symbols);
         }),
         "error for a valid profile");

  Helpers::print("Profile validation tests passed");

  // Imports

  expect(Helpers::getJsonFile(dirPath + "/imports.json") ==
             Helpers::getJsonFile(dirPath + "/importsExpected.json"),
         "imports.json and importsExpected.json didn't match");
  expect(throws([&] { Helpers::getJsonFile(dirPath + "/noExist.json"); }),
         "no error for a missing file");

  Helpers::print("Imports tests passed");

  Helpers::print("SUCCESS!");
  return 0;
}
