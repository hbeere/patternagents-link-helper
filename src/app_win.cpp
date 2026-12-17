// Windows tray app around Server. SPDX-License-Identifier: GPL-2.0-or-later
#include "app_text.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>

#include <cstdlib>
#include <thread>

namespace
{

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kStatusMessage = WM_APP + 2; // wParam: connected, lParam: peers.
constexpr UINT kOpenCommand = 100;
constexpr UINT kQuitCommand = 101;
constexpr int kOpenButton = 100;
const wchar_t* const kWindowClass = L"PatternAgentsLinkHelper";
const wchar_t* const kSettingsKey = L"Software\\PatternAgents Link Helper";
const wchar_t* const kHideNotice = L"HideWelcome";
const char* const kWhere =
  "Its chain-link icon is at the bottom right of the screen. It may be behind the small ^ arrow.\n\n";

NOTIFYICONDATAW gIcon{};
UINT gTaskbarCreated = 0;
Status gStatus;

std::wstring wide(const std::string& text)
{
  return {text.begin(), text.end()}; // app_text.hpp is ASCII.
}

void openPatternAgents()
{
  // Shell handlers may need COM, and this can run on the welcome dialog's thread.
  const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  ::ShellExecuteW(nullptr, L"open", wide(text::kUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  if (SUCCEEDED(com))
  {
    ::CoUninitialize();
  }
}

// Offers to open PatternAgents. Returns true if "Don't show this again" was ticked.
bool showDialog(const char* title, const std::string& body, bool canHide)
{
  const std::wstring name = wide(text::kAppName), heading = wide(title), content = wide(body),
                     open = wide(text::kOpen);
  const TASKDIALOG_BUTTON button{kOpenButton, open.c_str()};
  TASKDIALOGCONFIG config{};
  config.cbSize = sizeof config;
  config.hInstance = ::GetModuleHandleW(nullptr);
  config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  config.dwCommonButtons = TDCBF_OK_BUTTON;
  config.pszWindowTitle = name.c_str();
  config.pszMainIcon = MAKEINTRESOURCEW(1);
  config.pszMainInstruction = heading.c_str();
  config.pszContent = content.c_str();
  config.cButtons = 1;
  config.pButtons = &button;
  config.nDefaultButton = kOpenButton;
  config.pszVerificationText = canHide ? L"Don't show this again" : nullptr;

  int pressed = 0;
  BOOL ticked = FALSE;
  if (FAILED(::TaskDialogIndirect(&config, &pressed, nullptr, &ticked)))
  {
    ::MessageBoxW(nullptr, content.c_str(), heading.c_str(), MB_OK | MB_SETFOREGROUND);
  }
  if (pressed == kOpenButton)
  {
    openPatternAgents();
  }
  return ticked;
}

void showNotice()
{
  DWORD hide = 0, size = sizeof hide;
  ::RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, kHideNotice, RRF_RT_REG_DWORD, nullptr, &hide, &size);
  if (hide)
  {
    return;
  }
  if (showDialog(text::kRunning, std::string(kWhere) + text::kNext, true))
  {
    hide = 1;
    ::RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, kHideNotice, REG_DWORD, &hide, sizeof hide);
  }
}

void showStatus()
{
  const std::wstring tip = wide(std::string(text::kAppName) + ": " + text::statusLine(gStatus));
  ::lstrcpynW(gIcon.szTip, tip.c_str(), ARRAYSIZE(gIcon.szTip));
  ::Shell_NotifyIconW(NIM_MODIFY, &gIcon);
}

void addIcon()
{
  ::Shell_NotifyIconW(NIM_ADD, &gIcon);
  ::Shell_NotifyIconW(NIM_SETVERSION, &gIcon);
  showStatus();
}

void showMenu(HWND window, int x, int y)
{
  HMENU menu = ::CreatePopupMenu();
  const UINT label = MF_STRING | MF_DISABLED | MF_GRAYED;
  ::AppendMenuW(menu, label, 0, wide(text::statusLine(gStatus)).c_str());
  ::AppendMenuW(menu, label, 0, wide(text::detailLine(gStatus)).c_str());
  ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  ::AppendMenuW(menu, MF_STRING, kOpenCommand, wide(text::kOpen).c_str());
  ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  ::AppendMenuW(menu, MF_STRING, kQuitCommand, wide(text::kQuit).c_str());
  ::SetForegroundWindow(window); // Otherwise the menu stays open when the user clicks elsewhere.
  ::TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, x, y, window, nullptr);
  ::PostMessageW(window, WM_NULL, 0, 0);
  ::DestroyMenu(menu);
}

LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
  if (message == gTaskbarCreated && gTaskbarCreated)
  {
    addIcon(); // Explorer restarted.
    return 0;
  }
  switch (message)
  {
  case kTrayMessage:
    if (LOWORD(lParam) == WM_CONTEXTMENU || LOWORD(lParam) == NIN_SELECT
        || LOWORD(lParam) == NIN_KEYSELECT)
    {
      showMenu(window, static_cast<short>(LOWORD(wParam)), static_cast<short>(HIWORD(wParam)));
    }
    return 0;
  case kStatusMessage:
    gStatus = {wParam != 0, static_cast<size_t>(lParam)};
    showStatus();
    return 0;
  case WM_COMMAND:
    if (LOWORD(wParam) == kOpenCommand)
    {
      openPatternAgents();
    }
    else if (LOWORD(wParam) == kQuitCommand)
    {
      ::DestroyWindow(window);
    }
    return 0;
  case WM_DESTROY:
    ::Shell_NotifyIconW(NIM_DELETE, &gIcon);
    ::PostQuitMessage(0);
    return 0;
  default:
    return ::DefWindowProcW(window, message, wParam, lParam);
  }
}

// Windows 11 may slow down a program without a visible window. Replies are timing samples, so opt out.
void keepFullSpeed()
{
  PROCESS_POWER_THROTTLING_STATE state{};
  state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED; // StateMask 0: never throttle.
  ::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int)
{
  const Options options = parseOptions(__argc, __argv);
  if (options.exitStatus >= 0)
  {
    ::MessageBoxA(nullptr, options.message.c_str(), text::kAppName, MB_OK);
    return options.exitStatus;
  }

  keepFullSpeed();

  // Only used to word the message below. The port decides who runs.
  ::CreateMutexW(nullptr, FALSE, kWindowClass);
  const bool otherCopy = ::GetLastError() == ERROR_ALREADY_EXISTS;

  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = windowProcedure;
  windowClass.hInstance = instance;
  windowClass.lpszClassName = kWindowClass;
  ::RegisterClassW(&windowClass);
  // Never shown. It is a normal window, not a message-only one, to hear "TaskbarCreated".
  const HWND window = ::CreateWindowW(
    kWindowClass, wide(text::kAppName).c_str(), WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);

  Server server(options, [window](Status status) {
    ::PostMessageW(window, kStatusMessage, status.connected, static_cast<LPARAM>(status.peers));
  });
  if (const auto error = server.listen())
  {
    if (text::isPortTaken(error) && otherCopy)
    {
      showDialog(text::kAlreadyRunning, std::string(kWhere) + text::kNext, false);
    }
    else
    {
      const std::string reason =
        text::isPortTaken(error) ? text::portTaken(options.port) : error.message();
      ::MessageBoxA(nullptr, reason.c_str(), text::kCannotStart, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
    return EXIT_FAILURE;
  }

  gTaskbarCreated = ::RegisterWindowMessageW(L"TaskbarCreated");
  gIcon.cbSize = sizeof gIcon;
  gIcon.hWnd = window;
  gIcon.uID = 1;
  gIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  gIcon.uCallbackMessage = kTrayMessage;
  gIcon.uVersion = NOTIFYICON_VERSION_4;
  if (FAILED(::LoadIconMetric(instance, MAKEINTRESOURCEW(1), LIM_SMALL, &gIcon.hIcon)))
  {
    gIcon.hIcon = ::LoadIconW(instance, MAKEINTRESOURCEW(1));
  }
  addIcon();

  std::thread serving([&server] { server.run(); });
  if (options.notice)
  {
    std::thread(showNotice).detach(); // Its own thread, so Quit works while it is open.
  }

  MSG message;
  while (::GetMessageW(&message, nullptr, 0, 0) > 0)
  {
    ::TranslateMessage(&message);
    ::DispatchMessageW(&message);
  }
  server.stop();
  serving.join();
  return EXIT_SUCCESS;
}
