// The tray app. Options:
//   --config-folder <path>  instead of the keyRemapperWin folder of the user
//   --link-devices          only runs DeviceLinks, for the startup task
//   --launch-at-login       only turns it on, for the installer

#include <windows.h>

#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>

#include <filesystem>
#include <fstream>
#include <optional>

#include "../Common/Config.hpp"
#include "./Brightness.hpp"
#include "./DeviceLinks.hpp"
#include "./Keyboards.hpp"
#include "./resources.h"
#include "version.h"  // written by build.ps1

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace fs = std::filesystem;

const auto APP_NAME = L"KeyRemapper";
const auto RELEASES_URL =
    L"https://github.com/goerwin/key-remapper/releases/latest";
const auto RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Windows notes here the ones turned off in its settings
const auto RUN_STATE_KEY =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
    L"\\StartupApproved\\Run";

enum Message : UINT {
  WM_TRAY = WM_APP + 1,
  WM_LOG,             // lParam: std::string*
  WM_KEYBOARDS_ERROR,  // lParam: std::string*
  WM_BRIGHTNESS        // wParam: int, percent to add
};

enum Command : UINT {
  ID_TOGGLE = 1,
  ID_OPEN_CONFIG,
  ID_LOGGER,
  ID_LAUNCH_AT_LOGIN,
  ID_UPDATES,
  ID_UNINSTALL,
  ID_QUIT,
  ID_PROFILE = 1000  // + its index
};

class App {
 public:
  explicit App(fs::path configFolder) : configFolder(configFolder) {}

  int run() {
    createWindow();
    WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION);
    addTrayIcon();

    keyboards.onError = [this](std::string error) {
      PostMessageW(window, WM_KEYBOARDS_ERROR, 0,
                   (LPARAM) new std::string(error));
    };
    keyboards.onEmergencyQuit = [this] {
      PostMessageW(window, WM_CLOSE, 0, 0);
    };
    keyboards.onLog = [this](std::string log) {
      PostMessageW(window, WM_LOG, 0, (LPARAM) new std::string(log));
    };

    keyboards.onBrightness = [this](int percent) {
      PostMessageW(window, WM_BRIGHTNESS, percent, 0);
    };

    try {
      createConfigIfMissing();
      auto config = nlohmann::json::parse(readConfig());
      profileIdx = config.value("activeProfileIdx", 0);
    } catch (const std::exception&) {
      // start shows it
    }
    watchConfig();
    start();

    return loop();
  }

  // Launch at login

  static std::wstring getExePath() {
    wchar_t path[1024];
    GetModuleFileNameW(NULL, path, 1024);
    return path;
  }

  static std::wstring getLaunchCommand() { return L"\"" + getExePath() + L"\""; }

  static bool launchesAtLogin() {
    wchar_t value[1024] = {};
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, RRF_RT_REG_SZ,
                        NULL, value, &size) == ERROR_SUCCESS &&
           value == getLaunchCommand() && !isTurnedOffInWindows();
  }

  static bool isTurnedOffInWindows() {
    BYTE state[64] = {};
    DWORD size = sizeof(state);
    return RegGetValueW(HKEY_CURRENT_USER, RUN_STATE_KEY, APP_NAME,
                        RRF_RT_REG_BINARY, NULL, state,
                        &size) == ERROR_SUCCESS &&
           state[0] & 1;
  }

  static void setLaunchAtLogin(bool isOn) {
    if (!isOn) {
      RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME);
      return;
    }
    RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_STATE_KEY, APP_NAME);
    auto command = getLaunchCommand();
    RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, REG_SZ,
                    command.c_str(),
                    (DWORD)((command.size() + 1) * sizeof(wchar_t)));
  }

 private:
  static constexpr UINT TRAY_ID = 1;
  static constexpr UINT_PTR RELOAD_TIMER = 1, WATCH_TIMER = 2;

  fs::path configFolder;
  Keyboards keyboards;
  HWND window = NULL;
  HWND logWindow = NULL;
  HANDLE configChange = INVALID_HANDLE_VALUE;
  UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  bool isPaused = false;
  bool isRemapping = false;
  bool isAway = false;  // another user is using the PC
  bool isShowingError = false;
  int profileIdx = 0;
  std::string loadedConfig;

  // Remapping

  // With an error, it goes on with the rules it had
  bool start() {
    isPaused = false;
    std::string error;
    try {
      loadedConfig = "";
      loadedConfig = readConfig();
      keyboards.start(loadedConfig, getResource(IDR_SYMBOLS), profileIdx);
    } catch (const std::exception& err) {
      error = err.what();
    }
    isRemapping = keyboards.isStarted();
    updateTrayIcon();
    if (!error.empty()) showError(error);
    return error.empty();
  }

  void pause() {
    keyboards.stop();
    isPaused = true;
    isRemapping = false;
    updateTrayIcon();
  }

  // The driver is shared by all the users, so it only remaps for the one who
  // is using the PC
  void onSessionChange(WPARAM change) {
    if (change == WTS_CONSOLE_DISCONNECT) {
      isAway = true;
      keyboards.stop();
    } else if (change == WTS_CONSOLE_CONNECT && isAway) {
      isAway = false;
      if (!isPaused) start();
    }
  }

  void onKeyboardsError(std::string error) {
    keyboards.stop();
    isRemapping = false;
    updateTrayIcon();
    showError(error);
  }

  // Config

  std::string getConfigPath() {
    return (configFolder / "config.json").generic_string();
  }

  std::string readConfig() {
    if (!fs::exists(getConfigPath()))
      throw std::runtime_error(getConfigPath() + " doesn't exist");
    return Config::resolve(getConfigPath());
  }

  void createConfigIfMissing() {
    if (fs::exists(getConfigPath())) return;
    fs::create_directories(configFolder);
    std::ofstream(getConfigPath(), std::ios::binary) << getResource(IDR_CONFIG);
  }

  // Tries again until it can, the folder may have been deleted
  void watchConfig() {
    configChange = FindFirstChangeNotificationW(
        configFolder.c_str(), TRUE,
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    if (configChange == INVALID_HANDLE_VALUE)
      SetTimer(window, WATCH_TIMER, 1000, NULL);
    else
      KillTimer(window, WATCH_TIMER);
  }

  // Only when something the config uses changed. Fixing an error resumes it
  void onConfigChange() {
    if (isPaused || isAway) return;
    try {
      if (isRemapping && readConfig() == loadedConfig) return;
    } catch (const std::exception&) {
      // start shows it
    }
    start();
  }

  static std::string getResource(int id) {
    auto resource = FindResourceW(NULL, MAKEINTRESOURCEW(id), RT_RCDATA);
    auto data = (const char*)LockResource(LoadResource(NULL, resource));
    return std::string(data, SizeofResource(NULL, resource));
  }

  // Inno Setup leaves it next to the app
  static fs::path getUninstallerPath() {
    return fs::path(getExePath()).parent_path() / "unins000.exe";
  }

  // Tray

  NOTIFYICONDATAW getTrayIcon() {
    NOTIFYICONDATAW icon = {sizeof(icon)};
    icon.hWnd = window;
    icon.uID = TRAY_ID;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    icon.uCallbackMessage = WM_TRAY;
    // Gray whenever it isn't remapping (paused, errors)
    icon.hIcon = (HICON)LoadImageW(
        GetModuleHandleW(NULL),
        MAKEINTRESOURCEW(isRemapping ? IDI_TRAY : IDI_TRAY_PAUSED), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_SHARED);
    wcscpy_s(icon.szTip, isRemapping ? L"KeyRemapper" : L"KeyRemapper (paused)");
    return icon;
  }

  void addTrayIcon() {
    auto icon = getTrayIcon();
    Shell_NotifyIconW(NIM_ADD, &icon);
    icon.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &icon);
  }

  void updateTrayIcon() {
    auto icon = getTrayIcon();
    Shell_NotifyIconW(NIM_MODIFY, &icon);
  }

  void showMenu(int x, int y) {
    auto menu = CreatePopupMenu();
    auto add = [&](UINT id, std::wstring title, UINT flags = 0) {
      AppendMenuW(menu, MF_STRING | flags, id, title.c_str());
    };
    auto addSeparator = [&] { AppendMenuW(menu, MF_SEPARATOR, 0, NULL); };

    add(0, L"KeyRemapper " VERSION_W, MF_DISABLED);
    addSeparator();
    add(ID_TOGGLE, isRemapping ? L"Pause" : L"Resume");

    auto names = getProfileNames();
    if (!names.empty()) addSeparator();
    for (size_t i = 0; i < names.size(); i++)
      add(ID_PROFILE + (UINT)i, names[i],
          (int)i == profileIdx ? MF_CHECKED : 0);

    addSeparator();
    add(ID_OPEN_CONFIG, L"Open Config Folder");
    add(ID_LOGGER, L"Logger");
    add(ID_LAUNCH_AT_LOGIN, L"Start with Windows",
        launchesAtLogin() ? MF_CHECKED : 0);
    addSeparator();
    add(ID_UPDATES, L"Check for Updates…");
    add(ID_UNINSTALL, L"Uninstall KeyRemapper…",
        fs::exists(getUninstallerPath()) ? 0 : MF_GRAYED);
    add(ID_QUIT, L"Quit");

    // Or it doesn't close when clicking outside
    SetForegroundWindow(window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, x, y, 0, window, NULL);
    DestroyMenu(menu);
  }

  std::vector<std::wstring> getProfileNames() {
    std::vector<std::wstring> names;
    try {
      auto config = nlohmann::json::parse(readConfig());
      for (auto& profile : config["profiles"]) {
        auto name = profile.value(
            "name", "Profile " + std::to_string(names.size() + 1));
        names.push_back(Keyboards::toUtf16(name));
      }
    } catch (const std::exception&) {
      // Without profiles in the menu
    }
    return names;
  }

  void onCommand(UINT id) {
    if (id >= ID_PROFILE) {
      auto previousIdx = profileIdx;
      profileIdx = id - ID_PROFILE;
      if (!start()) profileIdx = previousIdx;
      return;
    }

    switch (id) {
      case ID_TOGGLE:
        if (isRemapping) return pause();
        start();
        return;
      case ID_OPEN_CONFIG:
        return open(configFolder.wstring());
      case ID_LOGGER:
        return showLogger();
      case ID_LAUNCH_AT_LOGIN:
        return setLaunchAtLogin(!launchesAtLogin());
      case ID_UPDATES:
        return open(RELEASES_URL);
      case ID_UNINSTALL:
        // It asks for confirmation and closes this app
        return open(getUninstallerPath().wstring());
      case ID_QUIT:
        DestroyWindow(window);
    }
  }

  void open(std::wstring target) {
    ShellExecuteW(window, L"open", target.c_str(), NULL, NULL, SW_SHOWDEFAULT);
  }

  void showError(std::string error) {
    // Saving a broken config several times shows it once
    if (isShowingError) return;
    isShowingError = true;
    MessageBoxW(NULL, Keyboards::toUtf16(error).c_str(), APP_NAME,
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    isShowingError = false;
  }

  // Logger

  void showLogger() {
    if (!IsWindow(logWindow)) {
      auto dpi = GetDpiForSystem();
      logWindow = CreateWindowExW(
          0, L"EDIT", L"KeyRemapper Logger",
          WS_OVERLAPPEDWINDOW | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
              ES_AUTOVSCROLL,
          CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(640, dpi, 96),
          MulDiv(480, dpi, 96), NULL, NULL, GetModuleHandleW(NULL), NULL);
      SendMessageW(logWindow, WM_SETFONT,
                   (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    }
    SetWindowTextW(logWindow, L"Press some keys…\r\n");
    ShowWindow(logWindow, SW_SHOWNORMAL);
    SetForegroundWindow(logWindow);
    keyboards.isLogging = true;
  }

  void log(std::string text) {
    if (!IsWindow(logWindow)) {
      keyboards.isLogging = false;
      return;
    }
    std::wstring lines = L"\r\n";
    for (auto character : Keyboards::toUtf16(text))
      lines += character == L'\n' ? L"\r\n" : std::wstring(1, character);
    lines += L"\r\n";

    // It has a limit of 30000 characters
    if (GetWindowTextLengthW(logWindow) > 20000) SetWindowTextW(logWindow, L"");
    auto end = GetWindowTextLengthW(logWindow);
    SendMessageW(logWindow, EM_SETSEL, end, end);
    SendMessageW(logWindow, EM_REPLACESEL, FALSE, (LPARAM)lines.c_str());
  }

  // Windows

  static inline App* instance = nullptr;

  void createWindow() {
    instance = this;
    WNDCLASSW windowClass = {};
    windowClass.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
      return instance->onMessage(hwnd, message, wParam, lParam);
    };
    windowClass.hInstance = GetModuleHandleW(NULL);
    windowClass.lpszClassName = APP_NAME;
    RegisterClassW(&windowClass);
    // Never shown, it receives the messages of the tray icon
    window = CreateWindowExW(0, APP_NAME, APP_NAME, 0, 0, 0, 0, 0, NULL, NULL,
                             windowClass.hInstance, NULL);
  }

  LRESULT onMessage(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    // Explorer restarted
    if (message == taskbarCreated) addTrayIcon();

    switch (message) {
      case WM_TRAY:
        if (LOWORD(lParam) == WM_CONTEXTMENU || LOWORD(lParam) == NIN_SELECT ||
            LOWORD(lParam) == NIN_KEYSELECT)
          showMenu((short)LOWORD(wParam), (short)HIWORD(wParam));
        return 0;
      case WM_COMMAND:
        onCommand(LOWORD(wParam));
        return 0;
      case WM_TIMER:
        if (wParam == WATCH_TIMER) {
          watchConfig();
          if (configChange == INVALID_HANDLE_VALUE) return 0;
        }
        KillTimer(window, RELOAD_TIMER);
        onConfigChange();
        return 0;
      case WM_WTSSESSION_CHANGE:
        onSessionChange(wParam);
        return 0;
      case WM_LOG: {
        std::unique_ptr<std::string> text((std::string*)lParam);
        log(*text);
        return 0;
      }
      case WM_KEYBOARDS_ERROR: {
        std::unique_ptr<std::string> error((std::string*)lParam);
        onKeyboardsError(*error);
        return 0;
      }
      case WM_BRIGHTNESS: {
        // All the waiting ones at once, or it would go on after the release
        int percent = (int)wParam;
        MSG next;
        while (PeekMessageW(&next, window, WM_BRIGHTNESS, WM_BRIGHTNESS,
                            PM_REMOVE))
          percent += (int)next.wParam;
        Brightness::change(percent);
        return 0;
      }
      case WM_DESTROY: {
        keyboards.stop();
        auto icon = getTrayIcon();
        Shell_NotifyIconW(NIM_DELETE, &icon);
        PostQuitMessage(0);
        return 0;
      }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
  }

  int loop() {
    while (true) {
      DWORD count = configChange == INVALID_HANDLE_VALUE ? 0 : 1;
      auto result = MsgWaitForMultipleObjects(count, &configChange, FALSE,
                                              INFINITE, QS_ALLINPUT);
      if (count && result == WAIT_OBJECT_0) {
        // Editors save in several steps
        SetTimer(window, RELOAD_TIMER, 300, NULL);
        if (!FindNextChangeNotification(configChange)) {
          FindCloseChangeNotification(configChange);
          watchConfig();
        }
      }

      MSG message;
      while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) return (int)message.wParam;
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
    }
  }
};

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
  std::optional<fs::path> configFolder;
  int argc;
  auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; i++) {
    std::wstring arg = argv[i];
    if (arg == L"--link-devices") return DeviceLinks::create() ? 0 : 1;
    if (arg == L"--launch-at-login") {
      App::setLaunchAtLogin(true);
      return 0;
    }
    if (arg == L"--config-folder" && i + 1 < argc) configFolder = argv[++i];
  }

  // One per user
  auto mutex = CreateMutexW(NULL, FALSE, L"KeyRemapper");
  if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
    MessageBoxW(NULL, L"KeyRemapper is already running. Its icon is next to the clock.",
                APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    return 1;
  }

  // For the installer, which may run as another user
  SECURITY_ATTRIBUTES security = {sizeof(security)};
  ConvertStringSecurityDescriptorToSecurityDescriptorW(
      L"D:(A;;GA;;;WD)", SDDL_REVISION_1, &security.lpSecurityDescriptor, NULL);
  CreateMutexW(&security, FALSE, L"Global\\KeyRemapper");

  if (!configFolder) {
    PWSTR home;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Profile, 0, NULL, &home))) return 1;
    configFolder = fs::path(home) / "keyRemapperWin";
    CoTaskMemFree(home);
  }

  return App(*configFolder).run();
}
