#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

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

// 把字符串转成小写，用于做不区分大小写的路径比较。
std::wstring ToLowerInvariant(std::wstring text) {
    if (!text.empty()) {
        CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    }
    return text;
}

// 去掉路径里多余的部分，统一成标准形式，方便后续比较。
std::wstring NormalizePath(const std::wstring& path) {
    if (path.empty()) {
        return {};
    }

    wchar_t buffer[MAX_PATH * 2]{};
    const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(std::size(buffer)), buffer, nullptr);
    if (length == 0 || length >= std::size(buffer)) {
        return ToLowerInvariant(path);
    }

    std::wstring normalized = buffer;
    // 去掉末尾多余的反斜杠（根目录如 "D:\" 除外）。
    while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/')) {
        normalized.pop_back();
    }
    return ToLowerInvariant(normalized);
}

struct WindowSearchContext {
    const std::wstring* targetFileName = nullptr;  // 目标文件名（小写），用于标题匹配
    bool found = false;
};

// 判断记事本窗口标题是否指向目标文件。
// 标题形如 "记事本.txt - Notepad"，未保存时可能带 "*" 前缀，多标签时当前标签的文件名出现在标题里。
bool WindowTitleMatchesFile(const std::wstring& windowTitle, const std::wstring& targetFileName) {
    const std::wstring loweredTitle = ToLowerInvariant(windowTitle);
    if (loweredTitle.find(targetFileName) == std::wstring::npos) {
        return false;
    }

    // 标题里出现目标文件名还不够，必须确认它是标题里的独立片段，
    // 避免 "备份记事本.txt" 这类名字误判成目标文件。
    std::size_t position = loweredTitle.find(targetFileName);
    while (position != std::wstring::npos) {
        const std::size_t afterIndex = position + targetFileName.size();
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

        position = loweredTitle.find(targetFileName, position + 1);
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
    const std::wstring normalizedTarget = NormalizePath(kNoteFilePath);
    if (normalizedTarget.empty()) {
        return false;
    }

    // 取目标文件名（小写）用于标题匹配。
    const std::size_t separatorIndex = normalizedTarget.find_last_of(L"\\/");
    const std::wstring fileName = separatorIndex == std::wstring::npos
        ? normalizedTarget
        : normalizedTarget.substr(separatorIndex + 1);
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

    // 文件不存在时给出提示，而不是让记事本弹一个“新建文件”的对话框。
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

int ScaleIconCoordinate(int value, int iconSize) {
    return MulDiv(value, iconSize, kDesignIconSize);
}

// 在图标上画一张纸和几条横线，表示“笔记”。
void DrawNoteGlyph(HDC deviceContext, int iconSize) {
    HPEN glyphPen = CreatePen(PS_SOLID, iconSize >= 32 ? 2 : 1, RGB(255, 255, 255));
    HBRUSH glyphBrush = CreateSolidBrush(RGB(255, 255, 255));
    HGDIOBJ previousPen = SelectObject(deviceContext, glyphPen);
    HGDIOBJ previousBrush = SelectObject(deviceContext, glyphBrush);

    const int left = ScaleIconCoordinate(4, iconSize);
    const int right = ScaleIconCoordinate(12, iconSize);
    const int top = ScaleIconCoordinate(3, iconSize);
    const int bottom = ScaleIconCoordinate(13, iconSize);
    RoundRect(deviceContext, left, top, right, bottom, ScaleIconCoordinate(2, iconSize), ScaleIconCoordinate(2, iconSize));

    SelectObject(deviceContext, previousPen);
    SelectObject(deviceContext, previousBrush);
    DeleteObject(glyphPen);
    DeleteObject(glyphBrush);

    // 纸上的横线用蓝色，和白色纸面形成对比。
    HPEN linePen = CreatePen(PS_SOLID, 1, RGB(0, 120, 215));
    previousPen = SelectObject(deviceContext, linePen);
    const int lineLeft = ScaleIconCoordinate(6, iconSize);
    const int lineRight = ScaleIconCoordinate(10, iconSize);
    for (int index = 0; index < 3; ++index) {
        const int y = ScaleIconCoordinate(6 + index * 3, iconSize);
        MoveToEx(deviceContext, lineLeft, y, nullptr);
        LineTo(deviceContext, lineRight, y);
    }
    SelectObject(deviceContext, previousPen);
    DeleteObject(linePen);
}

HICON CreateTrayIcon() {
    int iconSize = GetSystemMetrics(SM_CXSMICON);
    if (iconSize < kDesignIconSize) {
        iconSize = kDesignIconSize;
    }

    HDC screenDc = GetDC(nullptr);
    if (screenDc == nullptr) {
        return nullptr;
    }

    HDC colorDc = CreateCompatibleDC(screenDc);
    HDC maskDc = CreateCompatibleDC(screenDc);
    HBITMAP colorBitmap = CreateCompatibleBitmap(screenDc, iconSize, iconSize);
    HBITMAP maskBitmap = CreateBitmap(iconSize, iconSize, 1, 1, nullptr);
    if (colorDc == nullptr || maskDc == nullptr || colorBitmap == nullptr || maskBitmap == nullptr) {
        if (colorBitmap != nullptr) {
            DeleteObject(colorBitmap);
        }
        if (maskBitmap != nullptr) {
            DeleteObject(maskBitmap);
        }
        if (colorDc != nullptr) {
            DeleteDC(colorDc);
        }
        if (maskDc != nullptr) {
            DeleteDC(maskDc);
        }
        ReleaseDC(nullptr, screenDc);
        return nullptr;
    }

    HGDIOBJ previousColorBitmap = SelectObject(colorDc, colorBitmap);
    HGDIOBJ previousMaskBitmap = SelectObject(maskDc, maskBitmap);

    RECT iconBounds{0, 0, iconSize, iconSize};
    FillRect(colorDc, &iconBounds, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    PatBlt(maskDc, 0, 0, iconSize, iconSize, WHITENESS);

    const int cornerRadius = ScaleIconCoordinate(6, iconSize);
    HBRUSH tileBrush = CreateSolidBrush(RGB(0, 120, 215));
    HPEN tilePen = CreatePen(PS_SOLID, 1, RGB(0, 90, 170));
    HGDIOBJ previousTileBrush = SelectObject(colorDc, tileBrush);
    HGDIOBJ previousTilePen = SelectObject(colorDc, tilePen);
    RoundRect(colorDc, 0, 0, iconSize, iconSize, cornerRadius, cornerRadius);
    SelectObject(colorDc, previousTileBrush);
    SelectObject(colorDc, previousTilePen);
    DeleteObject(tileBrush);
    DeleteObject(tilePen);

    HBRUSH maskBrush = CreateSolidBrush(RGB(0, 0, 0));
    HPEN maskPen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
    HGDIOBJ previousMaskBrush = SelectObject(maskDc, maskBrush);
    HGDIOBJ previousMaskPen = SelectObject(maskDc, maskPen);
    RoundRect(maskDc, 0, 0, iconSize, iconSize, cornerRadius, cornerRadius);
    SelectObject(maskDc, previousMaskBrush);
    SelectObject(maskDc, previousMaskPen);
    DeleteObject(maskBrush);
    DeleteObject(maskPen);

    DrawNoteGlyph(colorDc, iconSize);

    ICONINFO iconInfo{};
    iconInfo.fIcon = TRUE;
    iconInfo.hbmColor = colorBitmap;
    iconInfo.hbmMask = maskBitmap;
    HICON iconHandle = CreateIconIndirect(&iconInfo);

    SelectObject(colorDc, previousColorBitmap);
    SelectObject(maskDc, previousMaskBitmap);
    DeleteObject(colorBitmap);
    DeleteObject(maskBitmap);
    DeleteDC(colorDc);
    DeleteDC(maskDc);
    ReleaseDC(nullptr, screenDc);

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
    gTaskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instanceHandle;
    windowClass.lpszClassName = kWindowClassName;
    windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));

    if (RegisterClassExW(&windowClass) == 0) {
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

    if (SUCCEEDED(comResult)) {
        CoUninitialize();
    }
    ReleaseSingleInstanceMutex();

    return static_cast<int>(message.wParam);
}
