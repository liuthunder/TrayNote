#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <gdiplus.h>

#include <algorithm>
#include <string>

namespace {

constexpr wchar_t kWindowClassName[] = L"TrayNoteWindowClass";
constexpr wchar_t kWindowTitle[] = L"TrayNote";
constexpr wchar_t kTrayTooltip[] = L"\u6211\u7684\u7B14\u8BB0";                                  // 我的笔记
constexpr wchar_t kOpenMenuText[] = L"\u6253\u5F00\u6211\u7684\u7B14\u8BB0(&N)";                // 打开我的笔记
constexpr wchar_t kStartupMenuText[] = L"\u5F00\u673A\u81EA\u542F\u52A8(&S)";                   // 开机自启动
constexpr wchar_t kExitMenuText[] = L"\u9000\u51FA(&X)";                                        // 退出
constexpr wchar_t kOpenErrorMessage[] = L"\u65E0\u6CD5\u6253\u5F00\u8BB0\u4E8B\u672C\u3002";     // 无法打开记事本。
constexpr wchar_t kMissingFileMessage[] =
    L"\u7B14\u8BB0\u6587\u4EF6\u4E0D\u5B58\u5728\uFF0C\u8BF7\u68C0\u67E5\u8DEF\u5F84\u3002";      // 笔记文件不存在，请检查路径。
constexpr wchar_t kStartupUpdateErrorMessage[] =
    L"\u65E0\u6CD5\u66F4\u65B0\u5F00\u673A\u81EA\u542F\u52A8\u8BBE\u7F6E\u3002";                 // 无法更新开机自启动设置。
constexpr wchar_t kStartupRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupRunValueName[] = L"TrayNote";
constexpr wchar_t kSingleInstanceMutexName[] = L"Local\\TrayNoteSingleInstance";

// 记事本程序与要打开的笔记文件。
constexpr wchar_t kNotepadPath[] = L"C:\\Windows\\notepad.exe";
constexpr wchar_t kNoteFilePath[] = L"D:\\syn\\LWF\\\u8BB0\u4E8B\u672C.txt";  // D:\syn\LWF\记事本.txt

// 记事本主窗口的窗口类名。Win11 记事本为 "Notepad"，旧版同样使用该名字。
constexpr wchar_t kNotepadWindowClass[] = L"Notepad";

constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kTrayIconId = 1;
constexpr UINT kMenuExitCommand = 2000;
constexpr UINT kMenuStartupCommand = 2001;
constexpr UINT kMenuOpenCommand = 2002;
constexpr int kDesignIconSize = 16;

UINT gTaskbarCreatedMessage = 0;
ULONG_PTR gGdiplusToken = 0;
HICON gTrayIcon = nullptr;
bool gLaunchAtStartupEnabled = false;
DWORD gLastOpenTick = 0;
HANDLE gSingleInstanceMutex = nullptr;

// 尝试占用单实例互斥体。返回 false 表示已有实例在运行，此时托盘图标已由那个实例提供。
bool AcquireSingleInstanceMutex() {
    gSingleInstanceMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutexName);
    if (gSingleInstanceMutex == nullptr) {
        // 互斥体创建失败时不做拦截，避免程序完全无法启动。
        return true;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // 没有拿到所有权，后面不负责释放。
        CloseHandle(gSingleInstanceMutex);
        gSingleInstanceMutex = nullptr;
        return false;
    }

    return true;
}

void ReleaseSingleInstanceMutex() {
    if (gSingleInstanceMutex == nullptr) {
        return;
    }

    ReleaseMutex(gSingleInstanceMutex);
    CloseHandle(gSingleInstanceMutex);
    gSingleInstanceMutex = nullptr;
}

std::wstring GetStartupCommandValue() {
    wchar_t executablePath[MAX_PATH]{};
    const DWORD pathLength = GetModuleFileNameW(nullptr, executablePath, static_cast<DWORD>(std::size(executablePath)));
    if (pathLength == 0 || pathLength >= std::size(executablePath)) {
        return {};
    }

    std::wstring commandValue = L"\"";
    commandValue += executablePath;
    commandValue += L"\"";
    return commandValue;
}

bool IsLaunchAtStartupEnabled() {
    wchar_t valueData[1024]{};
    DWORD valueSize = sizeof(valueData);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        kStartupRunKeyPath,
        kStartupRunValueName,
        RRF_RT_REG_SZ,
        nullptr,
        valueData,
        &valueSize);

    return status == ERROR_SUCCESS && valueData[0] != L'\0';
}

bool SetLaunchAtStartupEnabled(bool enabled) {
    if (enabled) {
        const std::wstring commandValue = GetStartupCommandValue();
        if (commandValue.empty()) {
            return false;
        }

        HKEY runKey = nullptr;
        const LSTATUS createStatus = RegCreateKeyExW(
            HKEY_CURRENT_USER,
            kStartupRunKeyPath,
            0,
            nullptr,
            REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE,
            nullptr,
            &runKey,
            nullptr);
        if (createStatus != ERROR_SUCCESS) {
            return false;
        }

        const LSTATUS setStatus = RegSetValueExW(
            runKey,
            kStartupRunValueName,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(commandValue.c_str()),
            static_cast<DWORD>((commandValue.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(runKey);
        return setStatus == ERROR_SUCCESS;
    }

    HKEY runKey = nullptr;
    const LSTATUS openStatus = RegOpenKeyExW(HKEY_CURRENT_USER, kStartupRunKeyPath, 0, KEY_SET_VALUE, &runKey);
    if (openStatus == ERROR_FILE_NOT_FOUND) {
        return true;
    }
    if (openStatus != ERROR_SUCCESS) {
        return false;
    }

    const LSTATUS deleteStatus = RegDeleteValueW(runKey, kStartupRunValueName);
    RegCloseKey(runKey);
    return deleteStatus == ERROR_SUCCESS || deleteStatus == ERROR_FILE_NOT_FOUND;
}

void RefreshLaunchAtStartupState() {
    gLaunchAtStartupEnabled = IsLaunchAtStartupEnabled();
}

bool ShouldSuppressDuplicateOpen() {
    constexpr DWORD kDuplicateWindowMs = 300;
    const DWORD currentTick = GetTickCount();
    if (currentTick - gLastOpenTick <= kDuplicateWindowMs) {
        return true;
    }

    gLastOpenTick = currentTick;
    return false;
}

// 把字符串转成小写，用于做不区分大小写的比较。
std::wstring ToLowerInvariant(std::wstring text) {
    if (!text.empty()) {
        CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    }
    return text;
}

struct WindowSearchContext {
    const std::wstring* targetFileName = nullptr;  // 目标文件名，用于标题匹配
    bool found = false;
};

// 判断记事本窗口标题是否指向目标文件。
// 标题形如 "记事本.txt - Notepad"，未保存时可能带 "*" 前缀，多标签时当前标签的文件名出现在标题里。
bool WindowTitleMatchesFile(const std::wstring& windowTitle, const std::wstring& targetFileName) {
    // 两边都转小写再比，保证文件名含英文时也不受大小写影响。
    const std::wstring loweredTitle = ToLowerInvariant(windowTitle);
    const std::wstring loweredTarget = ToLowerInvariant(targetFileName);
    if (loweredTarget.empty() || loweredTitle.find(loweredTarget) == std::wstring::npos) {
        return false;
    }

    // 标题里出现目标文件名还不够，必须确认它是标题里的独立片段，
    // 避免 "备份记事本.txt" 这类名字误判成目标文件。
    std::size_t position = loweredTitle.find(loweredTarget);
    while (position != std::wstring::npos) {
        const std::size_t afterIndex = position + loweredTarget.size();
        const bool leftBoundaryOk = position == 0
            || loweredTitle[position - 1] == L' '
            || loweredTitle[position - 1] == L'\\'
            || loweredTitle[position - 1] == L'/'
            || loweredTitle[position - 1] == L'*';
        const bool rightBoundaryOk = afterIndex >= loweredTitle.size()
            || loweredTitle[afterIndex] == L' '
            || loweredTitle[afterIndex] == L'-'
            || loweredTitle[afterIndex] == L'*'
            || loweredTitle[afterIndex] == L'\t';

        if (leftBoundaryOk && rightBoundaryOk) {
            return true;
        }

        position = loweredTitle.find(loweredTarget, position + 1);
    }

    return false;
}

BOOL CALLBACK WindowSearchCallback(HWND windowHandle, LPARAM parameter) {
    auto* context = reinterpret_cast<WindowSearchContext*>(parameter);
    if (context == nullptr || context->targetFileName == nullptr) {
        return TRUE;
    }

    if (!IsWindowVisible(windowHandle)) {
        return TRUE;
    }

    wchar_t className[256]{};
    if (GetClassNameW(windowHandle, className, static_cast<int>(std::size(className))) == 0) {
        return TRUE;
    }
    if (lstrcmpiW(className, kNotepadWindowClass) != 0) {
        return TRUE;
    }

    wchar_t title[512]{};
    if (GetWindowTextW(windowHandle, title, static_cast<int>(std::size(title))) == 0) {
        return TRUE;
    }

    if (WindowTitleMatchesFile(title, *context->targetFileName)) {
        context->found = true;
        return FALSE;  // 找到一个就够了，停止枚举。
    }

    return TRUE;
}

// 判断笔记文件是否已经由某个记事本窗口打开。
bool IsNoteFileAlreadyOpen() {
    // 从完整路径里取出文件名，标题匹配只认文件名。
    const std::wstring targetPath = kNoteFilePath;
    const std::size_t separatorIndex = targetPath.find_last_of(L"\\/");
    const std::wstring fileName = separatorIndex == std::wstring::npos
        ? targetPath
        : targetPath.substr(separatorIndex + 1);
    if (fileName.empty()) {
        return false;
    }

    WindowSearchContext context{};
    context.targetFileName = &fileName;
    EnumWindows(WindowSearchCallback, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

// 打开记事本加载笔记文件。
void OpenNoteFile(HWND windowHandle) {
    // 文件已经打开就什么都不做，避免重复打开同一个文件。
    if (IsNoteFileAlreadyOpen()) {
        return;
    }

    // 文件不存在时给出提示，而不是让记事本弹一个"新建文件"的对话框。
    const DWORD attributes = GetFileAttributesW(kNoteFilePath);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        MessageBoxW(windowHandle, kMissingFileMessage, kWindowTitle, MB_OK | MB_ICONWARNING);
        return;
    }

    std::wstring parameters = L"\"";
    parameters += kNoteFilePath;
    parameters += L"\"";

    // 记事本自身是多实例的，这里直接启动进程，让系统把文件交给已有实例处理。
    const HINSTANCE result = ShellExecuteW(
        windowHandle,
        L"open",
        kNotepadPath,
        parameters.c_str(),
        nullptr,
        SW_SHOWNORMAL);

    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        MessageBoxW(windowHandle, kOpenErrorMessage, kWindowTitle, MB_OK | MB_ICONERROR);
    }
}

// 用 32 位 ARGB 位图绘制托盘图标：背景完全透明，前景为红色文档图案。
HICON CreateTrayIcon() {
    const int iconSize = std::max(GetSystemMetrics(SM_CXSMICON), kDesignIconSize);
    const Gdiplus::REAL size = static_cast<Gdiplus::REAL>(iconSize);

    Gdiplus::Bitmap bitmap(iconSize, iconSize, PixelFormat32bppARGB);
    Gdiplus::Graphics graphics(&bitmap);
    graphics.Clear(Gdiplus::Color(0, 0, 0, 0));
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);

    // 文档主体是一张带右上折角的纸，按图标尺寸缩放并居中，四周留边距。
    const Gdiplus::REAL margin = size * 0.12f;
    const Gdiplus::REAL width = size - margin * 2.0f;
    const Gdiplus::REAL height = width * 1.25f;
    const Gdiplus::REAL fold = width * 0.32f;
    const Gdiplus::REAL left = margin;
    const Gdiplus::REAL top = (size - height) / 2.0f;
    const Gdiplus::REAL right = left + width;
    const Gdiplus::REAL bottom = top + height;

    Gdiplus::GraphicsPath document;
    document.AddLine(left, top, right - fold, top);
    document.AddLine(right - fold, top, right, top + fold);
    document.AddLine(right, top + fold, right, bottom);
    document.AddLine(right, bottom, left, bottom);
    document.CloseFigure();

    Gdiplus::SolidBrush redBrush(Gdiplus::Color(255, 220, 53, 53));
    graphics.FillPath(&redBrush, &document);

    // 右上折角用更亮的红色表示翻起的纸背，和主体形成层次。
    Gdiplus::SolidBrush foldBrush(Gdiplus::Color(255, 244, 135, 135));
    Gdiplus::GraphicsPath corner;
    corner.AddLine(right - fold, top, right, top + fold);
    corner.AddLine(right, top + fold, right - fold, top + fold);
    corner.CloseFigure();
    graphics.FillPath(&foldBrush, &corner);

    // 用透明色擦出文字横线，避免在浅色任务栏上出现白线。
    graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
    Gdiplus::Pen linePen(Gdiplus::Color(0, 0, 0, 0), std::max(1.0f, size * 0.05f));
    const Gdiplus::REAL textLeft = left + width * 0.16f;
    const Gdiplus::REAL textRight = right - width * 0.16f;
    for (int index = 0; index < 3; ++index) {
        const Gdiplus::REAL y = top + height * (0.5f + index * 0.14f);
        graphics.DrawLine(&linePen, textLeft, y, textRight, y);
    }

    HICON iconHandle = nullptr;
    bitmap.GetHICON(&iconHandle);
    return iconHandle;
}

bool UpdateTrayIcon(HWND windowHandle, DWORD message) {
    NOTIFYICONDATAW notifyIcon{};
    notifyIcon.cbSize = sizeof(notifyIcon);
    notifyIcon.hWnd = windowHandle;
    notifyIcon.uID = kTrayIconId;
    notifyIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    notifyIcon.uCallbackMessage = kTrayCallbackMessage;
    notifyIcon.hIcon = gTrayIcon != nullptr
        ? gTrayIcon
        : LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    lstrcpynW(notifyIcon.szTip, kTrayTooltip, static_cast<int>(std::size(notifyIcon.szTip)));

    return Shell_NotifyIconW(message, &notifyIcon) == TRUE;
}

void AddTrayIcon(HWND windowHandle) {
    UpdateTrayIcon(windowHandle, NIM_ADD);
}

void RemoveTrayIcon(HWND windowHandle) {
    NOTIFYICONDATAW notifyIcon{};
    notifyIcon.cbSize = sizeof(notifyIcon);
    notifyIcon.hWnd = windowHandle;
    notifyIcon.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &notifyIcon);
}

void ForceForegroundWindow(HWND windowHandle) {
    const DWORD currentThreadId = GetCurrentThreadId();
    HWND foregroundWindow = GetForegroundWindow();
    const DWORD foregroundThreadId = foregroundWindow != nullptr
        ? GetWindowThreadProcessId(foregroundWindow, nullptr)
        : 0;
    const bool attachInput = foregroundThreadId != 0 && foregroundThreadId != currentThreadId;

    if (attachInput) {
        AttachThreadInput(currentThreadId, foregroundThreadId, TRUE);
    }

    BringWindowToTop(windowHandle);
    SetForegroundWindow(windowHandle);
    SetActiveWindow(windowHandle);

    if (attachInput) {
        AttachThreadInput(currentThreadId, foregroundThreadId, FALSE);
    }
}

void ShowContextMenu(HWND windowHandle, POINT cursorPosition) {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    RefreshLaunchAtStartupState();
    AppendMenuW(menu, MF_STRING, kMenuOpenCommand, kOpenMenuText);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(
        menu,
        MF_STRING | (gLaunchAtStartupEnabled ? MF_CHECKED : MF_UNCHECKED),
        kMenuStartupCommand,
        kStartupMenuText);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExitCommand, kExitMenuText);
    SetMenuDefaultItem(menu, kMenuOpenCommand, FALSE);

    ForceForegroundWindow(windowHandle);
    const UINT command = TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        cursorPosition.x,
        cursorPosition.y,
        0,
        windowHandle,
        nullptr);
    DestroyMenu(menu);
    PostMessageW(windowHandle, WM_NULL, 0, 0);

    switch (command) {
    case kMenuOpenCommand:
        OpenNoteFile(windowHandle);
        return;

    case kMenuStartupCommand: {
        const bool targetState = !gLaunchAtStartupEnabled;
        if (SetLaunchAtStartupEnabled(targetState)) {
            gLaunchAtStartupEnabled = targetState;
        } else {
            RefreshLaunchAtStartupState();
            MessageBoxW(windowHandle, kStartupUpdateErrorMessage, kWindowTitle, MB_OK | MB_ICONERROR);
        }
        return;
    }

    case kMenuExitCommand:
        DestroyWindow(windowHandle);
        return;

    default:
        return;
    }
}

LRESULT CALLBACK WindowProcedure(HWND windowHandle, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == gTaskbarCreatedMessage) {
        AddTrayIcon(windowHandle);
        return 0;
    }

    switch (message) {
    case WM_CREATE:
        RefreshLaunchAtStartupState();
        gTrayIcon = CreateTrayIcon();
        AddTrayIcon(windowHandle);
        return 0;

    case kTrayCallbackMessage: {
        const UINT trayId = static_cast<UINT>(wParam);
        if (trayId != kTrayIconId) {
            return 0;
        }

        switch (static_cast<UINT>(lParam)) {
        case WM_LBUTTONUP:
        case NIN_SELECT:
        case NIN_KEYSELECT:
            if (ShouldSuppressDuplicateOpen()) {
                return 0;
            }
            OpenNoteFile(windowHandle);
            return 0;

        case WM_RBUTTONUP:
        case WM_CONTEXTMENU: {
            POINT cursorPosition{};
            GetCursorPos(&cursorPosition);
            ShowContextMenu(windowHandle, cursorPosition);
            return 0;
        }

        default:
            return 0;
        }
    }

    case WM_DESTROY:
        RemoveTrayIcon(windowHandle);
        if (gTrayIcon != nullptr) {
            DestroyIcon(gTrayIcon);
            gTrayIcon = nullptr;
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(windowHandle, message, wParam, lParam);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instanceHandle, HINSTANCE, PWSTR, int) {
    // 单实例检查放在最前面：已有实例在运行时直接退出，保证托盘里只有一个图标。
    if (!AcquireSingleInstanceMutex()) {
        return 0;
    }

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    GdiplusStartup(&gGdiplusToken, &gdiplusStartupInput, nullptr);
    gTaskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instanceHandle;
    windowClass.lpszClassName = kWindowClassName;
    windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));

    if (RegisterClassExW(&windowClass) == 0) {
        Gdiplus::GdiplusShutdown(gGdiplusToken);
        if (SUCCEEDED(comResult)) {
            CoUninitialize();
        }
        ReleaseSingleInstanceMutex();
        return 1;
    }

    HWND windowHandle = CreateWindowExW(
        0,
        kWindowClassName,
        kWindowTitle,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        nullptr,
        nullptr,
        instanceHandle,
        nullptr);

    if (windowHandle == nullptr) {
        Gdiplus::GdiplusShutdown(gGdiplusToken);
        if (SUCCEEDED(comResult)) {
            CoUninitialize();
        }
        ReleaseSingleInstanceMutex();
        return 1;
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    Gdiplus::GdiplusShutdown(gGdiplusToken);
    if (SUCCEEDED(comResult)) {
        CoUninitialize();
    }
    ReleaseSingleInstanceMutex();

    return static_cast<int>(message.wParam);
}
