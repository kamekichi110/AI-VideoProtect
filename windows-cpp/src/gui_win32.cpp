// AI-VideoProtect Win32 GUI: input/output pickers, strength radio
// buttons (weak/normal/strong), progress bar, cancel. No other options
// by design - the tool only applies the invisible perturbation plus
// prohibition metadata.
#include "gui_win32.hpp"

#ifdef _WIN32

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <atomic>
#include <cstring>
#include <string>
#include <thread>

#include "core.hpp"
#include "ffmpeg_runner.hpp"

namespace aivp {
namespace {

constexpr UINT kMsgProgress = WM_APP + 1;  // wParam = percent 0..100
constexpr UINT kMsgDone = WM_APP + 2;      // lParam = std::string* message

enum ControlId {
  kIdInputEdit = 1001,
  kIdInputBrowse,
  kIdOutputEdit,
  kIdOutputBrowse,
  kIdStrengthWeak,
  kIdStrengthNormal,
  kIdStrengthStrong,
  kIdRun,
  kIdCancel,
  kIdProgress,
  kIdStatus,
};

struct GuiState {
  HWND window = nullptr;
  HWND inputEdit = nullptr;
  HWND outputEdit = nullptr;
  HWND runButton = nullptr;
  HWND cancelButton = nullptr;
  HWND progress = nullptr;
  HWND status = nullptr;
  std::atomic<bool> cancel{false};
  std::atomic<bool> busy{false};
  std::thread worker;
};

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                              static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), n);
  return out;
}

std::string WideToUtf8(const std::wstring& s) {
  if (s.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(),
                              static_cast<int>(s.size()), nullptr, 0,
                              nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), n, nullptr, nullptr);
  return out;
}

std::string GetEditTextUtf8(HWND edit) {
  int len = GetWindowTextLengthW(edit);
  std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(edit, buf.data(), len + 1);
  buf.resize(static_cast<size_t>(len));
  return WideToUtf8(buf);
}

void SetStatus(GuiState* st, const std::wstring& text) {
  SetWindowTextW(st->status, text.c_str());
}

// input.mp4 -> input_protected.mp4 (same folder)
std::string DefaultOutputFor(const std::string& input) {
  size_t slash = input.find_last_of("/\\");
  size_t dot = input.find_last_of('.');
  std::string stem = (dot != std::string::npos &&
                      (slash == std::string::npos || dot > slash))
                         ? input.substr(0, dot)
                         : input;
  return stem + "_protected.mp4";
}

void SetInputPath(GuiState* st, const std::string& path) {
  SetWindowTextW(st->inputEdit, Utf8ToWide(path).c_str());
  SetWindowTextW(st->outputEdit, Utf8ToWide(DefaultOutputFor(path)).c_str());
}

Strength SelectedStrength(HWND window) {
  if (IsDlgButtonChecked(window, kIdStrengthWeak) == BST_CHECKED)
    return Strength::Weak;
  if (IsDlgButtonChecked(window, kIdStrengthStrong) == BST_CHECKED)
    return Strength::Strong;
  return Strength::Normal;
}

void SetBusy(GuiState* st, bool busy) {
  st->busy = busy;
  EnableWindow(st->runButton, !busy);
  EnableWindow(st->cancelButton, busy);
  EnableWindow(st->inputEdit, !busy);
  EnableWindow(st->outputEdit, !busy);
  for (int id : {kIdInputBrowse, kIdOutputBrowse, kIdStrengthWeak,
                 kIdStrengthNormal, kIdStrengthStrong}) {
    HWND c = GetDlgItem(st->window, id);
    if (c) EnableWindow(c, !busy);
  }
}

void StartProcessing(GuiState* st) {
  std::string input = GetEditTextUtf8(st->inputEdit);
  std::string output = GetEditTextUtf8(st->outputEdit);
  if (input.empty()) {
    MessageBoxW(st->window, L"入力動画を選択してください。",
                L"AI-VideoProtect", MB_OK | MB_ICONINFORMATION);
    return;
  }
  if (output.empty()) output = DefaultOutputFor(input);
  if (_stricmp(input.c_str(), output.c_str()) == 0) {
    MessageBoxW(st->window,
                L"入力と出力が同じファイルです。元ファイルは上書きしません。",
                L"AI-VideoProtect", MB_OK | MB_ICONWARNING);
    return;
  }
  ProtectOptions opt;
  opt.input = input;
  opt.output = output;
  opt.strength = SelectedStrength(st->window);

  st->cancel = false;
  SetBusy(st, true);
  SendMessageW(st->progress, PBM_SETPOS, 0, 0);
  SetStatus(st, L"処理中…");
  if (st->worker.joinable()) st->worker.join();
  HWND window = st->window;
  st->worker = std::thread([st, opt, window] {
    ProtectResult result;
    std::string error;
    int lastPct = -1;
    bool ok = Protect(
        opt, result,
        [&](double p) {
          int pct = static_cast<int>(p * 100);
          if (pct != lastPct) {
            lastPct = pct;
            PostMessageW(window, kMsgProgress, static_cast<WPARAM>(pct), 0);
          }
        },
        &st->cancel, error);
    std::wstring message;
    if (ok) {
      message = L"完了: " + std::to_wstring(result.frames) + L" フレーム → " +
                Utf8ToWide(opt.output) + L" (" +
                std::to_wstring(result.outWidth) + L"x" +
                std::to_wstring(result.outHeight) + L" " +
                std::to_wstring(result.outFps) +
                L"fps, 強度=" +
                Utf8ToWide(StrengthName(opt.strength)) + L")";
      if (!result.inputHadAudio)
        message += L" ※音声なし入力のため無音AACトラックを追加しました";
    } else if (error == "cancelled") {
      message = L"キャンセルしました。";
    } else {
      message = L"エラー: " + Utf8ToWide(error);
    }
    PostMessageW(window, kMsgDone, ok ? 1 : 0,
                 reinterpret_cast<LPARAM>(new std::wstring(message)));
  });
}

HWND MakeControl(HWND parent, const wchar_t* cls, const wchar_t* text,
                 DWORD style, int x, int y, int w, int h, int id) {
  HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y,
                           w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                           GetModuleHandleW(nullptr), nullptr);
  SendMessageW(c, WM_SETFONT,
               reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
               TRUE);
  return c;
}

LRESULT CALLBACK WindowProc(HWND window, UINT msg, WPARAM wParam,
                            LPARAM lParam) {
  auto* st = reinterpret_cast<GuiState*>(
      GetWindowLongPtrW(window, GWLP_USERDATA));
  switch (msg) {
    case WM_CREATE: {
      st = new GuiState();
      st->window = window;
      SetWindowLongPtrW(window, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(st));
      const int labelX = 16, editX = 96, editW = 470, btnX = 576, btnW = 96;
      MakeControl(window, L"STATIC", L"入力動画", 0, labelX, 20, 72, 24, 0);
      st->inputEdit = MakeControl(window, L"EDIT", L"",
                                  WS_BORDER | ES_AUTOHSCROLL, editX, 16,
                                  editW, 26, kIdInputEdit);
      MakeControl(window, L"BUTTON", L"選択…", BS_PUSHBUTTON, btnX, 16,
                  btnW, 26, kIdInputBrowse);
      MakeControl(window, L"STATIC", L"出力動画", 0, labelX, 56, 72, 24, 0);
      st->outputEdit = MakeControl(window, L"EDIT", L"",
                                   WS_BORDER | ES_AUTOHSCROLL, editX, 52,
                                   editW, 26, kIdOutputEdit);
      MakeControl(window, L"BUTTON", L"選択…", BS_PUSHBUTTON, btnX, 52,
                  btnW, 26, kIdOutputBrowse);

      MakeControl(window, L"BUTTON", L"強度（AI学習妨害の強さ）",
                  BS_GROUPBOX, labelX, 92, 656, 64, 0);
      MakeControl(window, L"BUTTON", L"弱 weak（画質優先）",
                  BS_AUTORADIOBUTTON | WS_GROUP, 32, 116, 200, 24,
                  kIdStrengthWeak);
      MakeControl(window, L"BUTTON", L"標準 normal（推奨）",
                  BS_AUTORADIOBUTTON, 240, 116, 200, 24, kIdStrengthNormal);
      MakeControl(window, L"BUTTON", L"強 strong（耐性優先）",
                  BS_AUTORADIOBUTTON, 448, 116, 200, 24, kIdStrengthStrong);
      CheckDlgButton(window, kIdStrengthNormal, BST_CHECKED);

      st->runButton = MakeControl(window, L"BUTTON", L"処理開始",
                                  BS_DEFPUSHBUTTON, labelX, 172, 160, 36,
                                  kIdRun);
      st->cancelButton = MakeControl(window, L"BUTTON", L"キャンセル",
                                     BS_PUSHBUTTON, 192, 172, 160, 36,
                                     kIdCancel);
      EnableWindow(st->cancelButton, FALSE);
      st->progress = MakeControl(window, PROGRESS_CLASSW, L"", 0, labelX,
                                 224, 656, 22, kIdProgress);
      SendMessageW(st->progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
      st->status = MakeControl(
          window, L"STATIC",
          L"動画ファイルをドラッグ＆ドロップするか、入力動画を選択してください。\r\n"
          L"出力: 短辺720上限（拡大なし）/ 30・60fps / H.264 CRF18 + "
          L"AAC-LC 44.1kHz ステレオ 128kbps、尺は変わりません。\r\n"
          L"※AI学習を技術的に止めるものではありません（不可視の妨害処理＋"
          L"禁止メタデータ）。ffmpeg が必要です（ffmpeg フォルダ同梱または PATH）。",
          SS_LEFT, labelX, 260, 656, 72, kIdStatus);
      DragAcceptFiles(window, TRUE);
      return 0;
    }
    case WM_COMMAND: {
      if (!st) break;
      switch (LOWORD(wParam)) {
        case kIdInputBrowse: {
          wchar_t path[MAX_PATH] = L"";
          OPENFILENAMEW ofn{};
          ofn.lStructSize = sizeof(ofn);
          ofn.hwndOwner = window;
          ofn.lpstrFilter =
              L"動画ファイル\0*.mp4;*.mov;*.mkv;*.webm;*.avi;*.m4v\0"
              L"すべてのファイル\0*.*\0";
          ofn.lpstrFile = path;
          ofn.nMaxFile = MAX_PATH;
          ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
          if (GetOpenFileNameW(&ofn)) SetInputPath(st, WideToUtf8(path));
          return 0;
        }
        case kIdOutputBrowse: {
          std::wstring current = Utf8ToWide(GetEditTextUtf8(st->outputEdit));
          wchar_t path[MAX_PATH] = L"";
          if (current.size() < MAX_PATH)
            wcscpy_s(path, MAX_PATH, current.c_str());
          OPENFILENAMEW ofn{};
          ofn.lStructSize = sizeof(ofn);
          ofn.hwndOwner = window;
          ofn.lpstrFilter = L"MP4\0*.mp4\0";
          ofn.lpstrDefExt = L"mp4";
          ofn.lpstrFile = path;
          ofn.nMaxFile = MAX_PATH;
          ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
          if (GetSaveFileNameW(&ofn))
            SetWindowTextW(st->outputEdit, path);
          return 0;
        }
        case kIdRun:
          StartProcessing(st);
          return 0;
        case kIdCancel:
          st->cancel = true;
          SetStatus(st, L"キャンセル中…");
          return 0;
      }
      break;
    }
    case WM_DROPFILES: {
      if (!st || st->busy) break;
      HDROP drop = reinterpret_cast<HDROP>(wParam);
      wchar_t path[MAX_PATH] = L"";
      if (DragQueryFileW(drop, 0, path, MAX_PATH))
        SetInputPath(st, WideToUtf8(path));
      DragFinish(drop);
      return 0;
    }
    case kMsgProgress:
      if (st) {
        SendMessageW(st->progress, PBM_SETPOS, wParam, 0);
        SetStatus(st, L"処理中… " + std::to_wstring(wParam) + L"%");
      }
      return 0;
    case kMsgDone: {
      auto* message = reinterpret_cast<std::wstring*>(lParam);
      if (st) {
        if (st->worker.joinable()) st->worker.join();
        SetBusy(st, false);
        if (wParam) SendMessageW(st->progress, PBM_SETPOS, 100, 0);
        SetStatus(st, *message);
      }
      delete message;
      return 0;
    }
    case WM_CLOSE:
      if (st && st->busy) {
        st->cancel = true;
        SetStatus(st, L"キャンセル中… 完了後に閉じてください。");
        return 0;
      }
      break;
    case WM_DESTROY:
      if (st) {
        st->cancel = true;
        if (st->worker.joinable()) st->worker.join();
        delete st;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
      }
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(window, msg, wParam, lParam);
}

}  // namespace

int RunGui(HINSTANCE instance, int showCmd) {
  INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&icc);

  WNDCLASSW wc{};
  wc.lpfnWndProc = WindowProc;
  wc.hInstance = instance;
  wc.lpszClassName = L"AI-VideoProtectWindow";
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  RegisterClassW(&wc);

  HWND window = CreateWindowExW(
      WS_EX_ACCEPTFILES, wc.lpszClassName, L"AI-VideoProtect",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
      CW_USEDEFAULT, CW_USEDEFAULT, 720, 400, nullptr, nullptr, instance,
      nullptr);
  if (!window) return 1;
  ShowWindow(window, showCmd);
  UpdateWindow(window);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(window, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  return static_cast<int>(msg.wParam);
}

}  // namespace aivp

#endif  // _WIN32
