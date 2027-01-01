#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <oleacc.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <random>
#include <string>
#include <vector>

#include "audio_engine.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kAppName[] = L"MiniAudioPlayer";
constexpr wchar_t kWndClass[] = L"MiniAudioPlayer_MainWnd_v1";
constexpr wchar_t kMutexName[] = L"Local\\MiniAudioPlayer_SingleInstance_v1";
constexpr wchar_t kProgId[] = L"MiniAudioPlayer.Audio";
constexpr wchar_t kCapabilitiesSubKey[] = L"Software\\MiniAudioPlayer\\Capabilities";

constexpr UINT WM_APP_TRACK_ENDED = WM_APP + 1;
constexpr UINT_PTR kTimerUiTick = 1;
constexpr ULONG_PTR kCopyDataOpenFiles = 0x4D415031; // 'MAP1'

constexpr float kCompactHeight = 208.0f;
constexpr float kExpandedHeight = 436.0f;
constexpr float kDefaultWidth = 448.0f;
constexpr float kMinWidth = 376.0f;

constexpr float kSpeedPresets[] = {0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f};
constexpr const wchar_t* kAssocExts[] = {
    L".mp3", L".wav", L".flac", L".m4a", L".aac",
    L".wma", L".ogg", L".opus", L".aif", L".aiff", L".m4b"
};

enum class LoopMode {
    Sequential = 0,
    Single = 1,
    ListLoop = 2,
    Shuffle = 3
};

enum class ThemeMode {
    Dark = 0,
    Light = 1
};

struct ThemePalette {
    uint32_t bg;
    uint32_t surface;
    uint32_t surfaceAlt;
    uint32_t hover;
    uint32_t border;
    uint32_t text;
    uint32_t textSub;
    uint32_t textDim;
    uint32_t accent1;
    uint32_t accent2;
    uint32_t accentSolid;
    uint32_t onAccent;
    uint32_t danger;
    uint32_t overlayBg;
    COLORREF captionColor;
    COLORREF windowBorder;
    bool darkTitleBar;
};

constexpr ThemePalette kDarkTheme{
    0x12151E, 0x1A2030, 0x0F131C, 0x263046, 0x263046,
    0xF1F5F9, 0x94A3B8, 0x64748B,
    0x38E0F5, 0x7E74FF, 0x38E0F5, 0x0D111A,
    0xF87171, 0x0B0E16,
    RGB(18, 21, 30), RGB(38, 48, 70), true
};

constexpr ThemePalette kLightTheme{
    0xF6F8FB, 0xFFFFFF, 0xEDF1F7, 0xE2E8F2, 0xD8E0EC,
    0x0F172A, 0x475569, 0x64748B,
    0x0EA5E9, 0x6366F1, 0x0284C7, 0xFFFFFF,
    0xDC2626, 0xFFFFFF,
    RGB(246, 248, 251), RGB(216, 224, 236), false
};

enum class HitId {
    None = 0,
    ThemeBtn,
    PlaylistBtn,
    InfoBtn,
    MenuBtn,
    OpenPrimaryBtn,
    CoverArea,
    SeekBar,
    TimeRight,
    LoopBtn,
    SpeedBtn,
    PrevBtn,
    PlayBtn,
    NextBtn,
    MuteBtn,
    VolBar,
    PlaylistHeaderOpen,
    PlaylistItem,
    InfoDismiss
};

// Accessible child order (1-based childId for MSAA)
constexpr HitId kAccControls[] = {
    HitId::PlayBtn,
    HitId::PrevBtn,
    HitId::NextBtn,
    HitId::SeekBar,
    HitId::LoopBtn,
    HitId::SpeedBtn,
    HitId::MuteBtn,
    HitId::VolBar,
    HitId::ThemeBtn,
    HitId::PlaylistBtn,
    HitId::InfoBtn,
    HitId::MenuBtn,
    HitId::OpenPrimaryBtn
};

enum MenuCmd {
    IDM_OPEN = 1001,
    IDM_OPEN_FOLDER,
    IDM_COPY_PATH,
    IDM_PLAY_PAUSE,
    IDM_PREV,
    IDM_NEXT,
    IDM_LOOP_SEQ,
    IDM_LOOP_SINGLE,
    IDM_LOOP_LIST,
    IDM_LOOP_SHUFFLE,
    IDM_SPEED_050,
    IDM_SPEED_075,
    IDM_SPEED_100,
    IDM_SPEED_125,
    IDM_SPEED_150,
    IDM_SPEED_200,
    IDM_THEME_DARK,
    IDM_THEME_LIGHT,
    IDM_TOGGLE_TOP,
    IDM_TOGGLE_PLAYLIST,
    IDM_TOGGLE_INFO,
    IDM_DELETE_FILE,
    IDM_REGISTER_DEFAULT,
    IDM_OPEN_DEFAULT_SETTINGS,
    IDM_UNREGISTER_DEFAULT,
    IDM_EXIT
};

std::wstring FormatTime(double sec, bool negative = false) {
    if (sec < 0.0 || !std::isfinite(sec)) sec = 0.0;
    int total = static_cast<int>(std::floor(sec + 0.05));
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    wchar_t buf[32];
    if (h > 0) {
        swprintf_s(buf, L"%s%d:%02d:%02d", negative ? L"-" : L"", h, m, s);
    } else {
        swprintf_s(buf, L"%s%02d:%02d", negative ? L"-" : L"", m, s);
    }
    return buf;
}

std::wstring FormatFileSize(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        swprintf_s(buf, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::wstring GetFileNameOnly(const std::wstring& path) {
    const wchar_t* p = PathFindFileNameW(path.c_str());
    return p ? std::wstring(p) : path;
}

std::wstring StripExt(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0) return name;
    return name.substr(0, dot);
}

std::wstring GetParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return path.substr(0, pos);
}

std::wstring GetExePath() {
    wchar_t buf[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return buf;
}

std::wstring GetConfigPath() {
    wchar_t appData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) {
        std::wstring dir = std::wstring(appData) + L"\\MiniAudioPlayer";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\config.ini";
    }
    return L"";
}

bool DetectSystemLightTheme() {
    DWORD val = 0;
    DWORD sz = sizeof(val);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz) == ERROR_SUCCESS) {
        return val != 0;
    }
    return false;
}

bool RegWriteString(HKEY root, const std::wstring& subKey, const wchar_t* valueName, const std::wstring& data) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = RegSetValueExW(
        hKey, valueName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(data.c_str()),
        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

bool IsDefaultAudioRegistered() {
    DWORD sz = 0;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", kAppName,
                        RRF_RT_REG_SZ, nullptr, nullptr, &sz) == ERROR_SUCCESS;
}

bool RegisterDefaultAudioApp() {
    std::wstring exe = GetExePath();
    std::wstring cmd = L"\"" + exe + L"\" \"%1\"";
    std::wstring icon = L"\"" + exe + L"\",0";
    std::wstring progBase = std::wstring(L"Software\\Classes\\") + kProgId;

    bool ok = true;
    ok &= RegWriteString(HKEY_CURRENT_USER, progBase, nullptr, L"MiniAudioPlayer 音频文件");
    ok &= RegWriteString(HKEY_CURRENT_USER, progBase + L"\\DefaultIcon", nullptr, icon);
    ok &= RegWriteString(HKEY_CURRENT_USER, progBase + L"\\shell\\open\\command", nullptr, cmd);

    std::wstring appBase = L"Software\\Classes\\Applications\\MiniAudioPlayer.exe";
    ok &= RegWriteString(HKEY_CURRENT_USER, appBase, L"FriendlyAppName", kAppName);
    ok &= RegWriteString(HKEY_CURRENT_USER, appBase + L"\\DefaultIcon", nullptr, icon);
    ok &= RegWriteString(HKEY_CURRENT_USER, appBase + L"\\shell\\open\\command", nullptr, cmd);

    // Register official Windows Default Apps Capabilities (shows up in Settings -> Default Apps)
    std::wstring capBase = kCapabilitiesSubKey;
    ok &= RegWriteString(HKEY_CURRENT_USER, capBase, L"ApplicationName", kAppName);
    ok &= RegWriteString(HKEY_CURRENT_USER, capBase, L"ApplicationDescription", L"MiniAudioPlayer");
    ok &= RegWriteString(HKEY_CURRENT_USER, capBase, L"ApplicationIcon", icon);
    ok &= RegWriteString(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", kAppName, capBase);

    std::wstring fileAssocKey = capBase + L"\\FileAssociations";
    for (const wchar_t* ext : kAssocExts) {
        ok &= RegWriteString(HKEY_CURRENT_USER, fileAssocKey, ext, kProgId);

        std::wstring openWith = std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids";
        HKEY hKey = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, openWith.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
            BYTE empty = 0;
            RegSetValueExW(hKey, kProgId, 0, REG_NONE, &empty, 0);
            RegCloseKey(hKey);
        }
        std::wstring supported = appBase + L"\\SupportedTypes";
        if (RegCreateKeyExW(HKEY_CURRENT_USER, supported.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
            RegSetValueExW(hKey, ext, 0, REG_SZ, reinterpret_cast<const BYTE*>(L""), sizeof(wchar_t));
            RegCloseKey(hKey);
        }
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

void UnregisterDefaultAudioApp() {
    HKEY hRegApps = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", 0, KEY_SET_VALUE, &hRegApps) == ERROR_SUCCESS) {
        RegDeleteValueW(hRegApps, kAppName);
        RegCloseKey(hRegApps);
    }
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MiniAudioPlayer");
    RegDeleteTreeW(HKEY_CURRENT_USER, (std::wstring(L"Software\\Classes\\") + kProgId).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\MiniAudioPlayer.exe");
    for (const wchar_t* ext : kAssocExts) {
        std::wstring openWith = std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids";
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, openWith.c_str(), 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS) {
            RegDeleteValueW(hKey, kProgId);
            RegCloseKey(hKey);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void OpenWindowsDefaultAppsSettings(HWND hwnd) {
    // Deep link directly to MiniAudioPlayer on Windows 11; fallback to general Default Apps page
    HINSTANCE r = ShellExecuteW(hwnd, L"open", L"ms-settings:defaultapps?registeredAppUser=MiniAudioPlayer",
                                nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        ShellExecuteW(hwnd, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void CopyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            std::memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        }
    }
    CloseClipboard();
}

std::vector<std::wstring> ScanFolderAudioFiles(const std::wstring& folderPath) {
    std::vector<std::wstring> files;
    if (folderPath.empty()) return files;
    std::wstring pattern = folderPath;
    if (pattern.back() != L'\\' && pattern.back() != L'/') pattern += L'\\';
    pattern += L'*';

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return files;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring full = folderPath;
        if (full.back() != L'\\' && full.back() != L'/') full += L'\\';
        full += fd.cFileName;
        if (IsSupportedAudioFile(full)) {
            files.push_back(std::move(full));
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
        return StrCmpLogicalW(GetFileNameOnly(a).c_str(), GetFileNameOnly(b).c_str()) < 0;
    });
    return files;
}

bool PointInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

class PlayerApp;

// Lightweight MSAA provider so screen readers can read every button, slider, state, and invoke actions.
class PlayerAccessible final : public IAccessible {
public:
    explicit PlayerAccessible(PlayerApp* app) : app_(app) {}

    void Detach() { app_ = nullptr; }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refCount_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refCount_;
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IAccessible) {
            *ppv = static_cast<IAccessible*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetTypeInfoCount(UINT* pctinfo) override { if (pctinfo) *pctinfo = 0; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTypeInfo(UINT, LCID, ITypeInfo**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Invoke(DISPID, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE get_accParent(IDispatch** ppdispParent) override;
    HRESULT STDMETHODCALLTYPE get_accChildCount(long* pcountChildren) override;
    HRESULT STDMETHODCALLTYPE get_accChild(VARIANT, IDispatch** ppdispChild) override {
        if (ppdispChild) *ppdispChild = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accName(VARIANT varChild, BSTR* pszName) override;
    HRESULT STDMETHODCALLTYPE get_accValue(VARIANT varChild, BSTR* pszValue) override;
    HRESULT STDMETHODCALLTYPE get_accDescription(VARIANT, BSTR* pszDescription) override {
        if (pszDescription) *pszDescription = nullptr;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE get_accRole(VARIANT varChild, VARIANT* pvarRole) override;
    HRESULT STDMETHODCALLTYPE get_accState(VARIANT varChild, VARIANT* pvarState) override;
    HRESULT STDMETHODCALLTYPE get_accHelp(VARIANT, BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_accHelpTopic(BSTR*, VARIANT, long*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE get_accKeyboardShortcut(VARIANT varChild, BSTR* pszShortcut) override;
    HRESULT STDMETHODCALLTYPE get_accFocus(VARIANT* pvarChild) override;
    HRESULT STDMETHODCALLTYPE get_accSelection(VARIANT* pvarChildren) override {
        if (pvarChildren) pvarChildren->vt = VT_EMPTY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_accDefaultAction(VARIANT varChild, BSTR* pszDefaultAction) override;
    HRESULT STDMETHODCALLTYPE accSelect(long, VARIANT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE accLocation(long* pxLeft, long* pyTop, long* pcxWidth, long* pcyHeight, VARIANT varChild) override;
    HRESULT STDMETHODCALLTYPE accNavigate(long, VARIANT, VARIANT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE accHitTest(long xLeft, long yTop, VARIANT* pvarChild) override;
    HRESULT STDMETHODCALLTYPE accDoDefaultAction(VARIANT varChild) override;
    HRESULT STDMETHODCALLTYPE put_accName(VARIANT, BSTR) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE put_accValue(VARIANT, BSTR) override { return E_NOTIMPL; }

private:
    ULONG refCount_ = 1;
    PlayerApp* app_ = nullptr;
};

class PlayerApp {
public:
    bool Init(HINSTANCE hInst, const std::vector<std::wstring>& initialPaths, bool smokeTest) {
        hInst_ = hInst;
        smokeTest_ = smokeTest;

        INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
        InitCommonControlsEx(&icc);

        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) return false;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory_));

        CreateTextFormats();
        LoadConfig();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst_;
        wc.hIcon = LoadIconW(hInst_, MAKEINTRESOURCEW(1));
        wc.hIconSm = wc.hIcon;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kWndClass;
        if (!RegisterClassExW(&wc)) return false;

        UINT sysDpi = GetDpiForSystem();
        dpiScale_ = static_cast<float>(sysDpi) / 96.0f;

        float targetDipW = std::max(kMinWidth, savedWidthDip_);
        float targetDipH = showPlaylist_ ? kExpandedHeight : kCompactHeight;
        RECT wr{0, 0, DipToPx(targetDipW), DipToPx(targetDipH)};
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_THICKFRAME;
        DWORD exStyle = WS_EX_ACCEPTFILES | (alwaysOnTop_ ? WS_EX_TOPMOST : 0);
        AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, sysDpi);

        int winW = wr.right - wr.left;
        int winH = wr.bottom - wr.top;
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        if (hasSavedPos_) {
            POINT pt{savedX_, savedY_};
            if (MonitorFromPoint(pt, MONITOR_DEFAULTTONULL) != nullptr) {
                x = savedX_;
                y = savedY_;
            }
        }

        hwnd_ = CreateWindowExW(
            exStyle, kWndClass, kAppName, style,
            x, y, winW, winH, nullptr, nullptr, hInst_, this);
        if (!hwnd_) return false;

        InitTooltip();
        ApplyThemeTitleBar();
        engine_.Initialize(hwnd_, WM_APP_TRACK_ENDED);
        engine_.SetVolume(volume_);
        engine_.SetMuted(muted_);
        engine_.SetSpeed(speed_);

        ShowWindow(hwnd_, smokeTest_ ? SW_SHOWNOACTIVATE : SW_SHOW);
        UpdateWindow(hwnd_);
        SetTimer(hwnd_, kTimerUiTick, 33, nullptr);

        if (!initialPaths.empty()) {
            OpenPaths(initialPaths, !smokeTest_);
        }
        return true;
    }

    int Run() {
        if (smokeTest_) {
            ULONGLONG start = GetTickCount64();
            MSG msg{};
            while (GetTickCount64() - start < 420) {
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) return static_cast<int>(msg.wParam);
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                UpdateWindow(hwnd_);
                Sleep(20);
            }
            // Exercise Light + Dark theme rendering during smoke test
            theme_ = (theme_ == ThemeMode::Dark) ? ThemeMode::Light : ThemeMode::Dark;
            ApplyThemeTitleBar();
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);

            bool ok = !playlist_.empty() && engine_.GetDurationSec() > 0.0;
            DestroyWindow(hwnd_);
            return ok ? 0 : 2;
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return static_cast<int>(msg.wParam);
    }

    // Accessibility bridge helpers
    HWND GetHwnd() const { return hwnd_; }

    int GetAccChildCount() const {
        return static_cast<int>(std::size(kAccControls));
    }

    std::wstring GetControlAccName(HitId id) const {
        switch (id) {
            case HitId::PlayBtn: return engine_.GetState() == PlayState::Playing ? L"暂停" : L"播放";
            case HitId::PrevBtn: return L"上一曲";
            case HitId::NextBtn: return L"下一曲";
            case HitId::SeekBar: return L"播放进度";
            case HitId::LoopBtn: {
                const wchar_t* s[] = {L"顺序播放", L"单曲循环", L"列表循环", L"随机播放"};
                return s[static_cast<int>(loopMode_)];
            }
            case HitId::SpeedBtn: return L"播放倍速";
            case HitId::MuteBtn: return muted_ ? L"取消静音" : L"静音";
            case HitId::VolBar: return L"音量";
            case HitId::ThemeBtn: return theme_ == ThemeMode::Dark ? L"浅色模式" : L"深色模式";
            case HitId::PlaylistBtn: return showPlaylist_ ? L"收起播放列表" : L"展开播放列表";
            case HitId::InfoBtn: return L"音频信息";
            case HitId::MenuBtn: return L"更多操作";
            case HitId::OpenPrimaryBtn: return L"打开音频";
            default: return kAppName;
        }
    }

    std::wstring GetControlAccShortcut(HitId id) const {
        switch (id) {
            case HitId::PlayBtn: return L"Space";
            case HitId::PrevBtn: return L"P";
            case HitId::NextBtn: return L"N";
            case HitId::LoopBtn: return L"R";
            case HitId::SpeedBtn: return L"[ / ]";
            case HitId::MuteBtn: return L"M";
            case HitId::ThemeBtn: return L"D";
            case HitId::PlaylistBtn: return L"L";
            case HitId::InfoBtn: return L"I";
            case HitId::OpenPrimaryBtn: return L"O";
            default: return L"";
        }
    }

    std::wstring GetControlAccValue(HitId id) const {
        if (id == HitId::SeekBar) {
            return FormatTime(engine_.GetPositionSec()) + L" / " + FormatTime(engine_.GetDurationSec());
        }
        if (id == HitId::VolBar) {
            wchar_t b[16];
            swprintf_s(b, L"%d%%", static_cast<int>(std::round((muted_ ? 0.0f : volume_) * 100.0f)));
            return b;
        }
        if (id == HitId::SpeedBtn) {
            wchar_t b[16];
            swprintf_s(b, L"%.2gx", speed_);
            return b;
        }
        return L"";
    }

    D2D1_RECT_F GetControlDipRect(HitId id) const {
        switch (id) {
            case HitId::PlayBtn: return rcPlay_;
            case HitId::PrevBtn: return rcPrev_;
            case HitId::NextBtn: return rcNext_;
            case HitId::SeekBar: return rcSeekHit_;
            case HitId::LoopBtn: return rcLoop_;
            case HitId::SpeedBtn: return rcSpeed_;
            case HitId::MuteBtn: return rcMute_;
            case HitId::VolBar: return rcVolHit_;
            case HitId::ThemeBtn: return rcTheme_;
            case HitId::PlaylistBtn: return rcPlaylistBtn_;
            case HitId::InfoBtn: return rcInfoBtn_;
            case HitId::MenuBtn: return rcMenu_;
            case HitId::OpenPrimaryBtn: return currentInfo_.filePath.empty() ? rcOpenPrimary_ : D2D1::RectF(0, 0, 0, 0);
            default: return D2D1::RectF(0, 0, 0, 0);
        }
    }

    bool GetControlScreenRect(HitId id, RECT& outRc) const {
        D2D1_RECT_F dr = GetControlDipRect(id);
        if (dr.right <= dr.left || dr.bottom <= dr.top) return false;
        POINT tl{DipToPx(dr.left), DipToPx(dr.top)};
        POINT br{DipToPx(dr.right), DipToPx(dr.bottom)};
        ClientToScreen(hwnd_, &tl);
        ClientToScreen(hwnd_, &br);
        outRc = RECT{tl.x, tl.y, br.x, br.y};
        return true;
    }

    HitId HitTestScreenPoint(int sx, int sy) const {
        POINT pt{sx, sy};
        ScreenToClient(hwnd_, &pt);
        int plIdx = -1;
        return HitTest(PxToDip(pt.x), PxToDip(pt.y), plIdx);
    }

    HitId GetKeyboardFocusControl() const { return kbFocusHit_; }

    void InvokeControl(HitId id) {
        switch (id) {
            case HitId::ThemeBtn: ToggleTheme(); break;
            case HitId::PlaylistBtn: TogglePlaylistDrawer(); break;
            case HitId::InfoBtn:
                showInfo_ = !showInfo_;
                InvalidateRect(hwnd_, nullptr, FALSE);
                break;
            case HitId::MenuBtn: {
                RECT r{};
                if (GetControlScreenRect(HitId::MenuBtn, r)) {
                    ShowContextMenu(r.right, r.bottom);
                }
                break;
            }
            case HitId::OpenPrimaryBtn: ShowOpenFileDialog(); break;
            case HitId::LoopBtn: CycleLoopMode(); break;
            case HitId::SpeedBtn: CycleSpeed(); break;
            case HitId::PrevBtn: PlayPrev(); break;
            case HitId::PlayBtn:
                if (currentInfo_.filePath.empty()) ShowOpenFileDialog();
                else {
                    engine_.TogglePlayPause();
                    UpdateWindowTitle();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                break;
            case HitId::NextBtn: PlayNext(true); break;
            case HitId::MuteBtn: ToggleMute(); break;
            default: break;
        }
    }

private:
    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND tooltipHwnd_ = nullptr;
    PlayerAccessible* acc_ = nullptr;
    bool smokeTest_ = false;
    float dpiScale_ = 1.0f;

    ComPtr<ID2D1Factory> d2dFactory_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<IDWriteFactory> dwriteFactory_;
    ComPtr<IWICImagingFactory> wicFactory_;

    ComPtr<IDWriteTextFormat> fmtTitle_;
    ComPtr<IDWriteTextFormat> fmtSub_;
    ComPtr<IDWriteTextFormat> fmtSmall_;
    ComPtr<IDWriteTextFormat> fmtMono_;
    ComPtr<IDWriteTextFormat> fmtBadge_;
    ComPtr<IDWriteTextFormat> fmtBtn_;

    ComPtr<ID2D1Bitmap> coverBitmap_;

    AudioEngine engine_;
    TrackInfo currentInfo_;
    std::vector<std::wstring> playlist_;
    int currentIndex_ = -1;

    // State
    ThemeMode theme_ = ThemeMode::Dark;
    float volume_ = 0.85f;
    bool muted_ = false;
    float speed_ = 1.0f;
    LoopMode loopMode_ = LoopMode::ListLoop;
    bool alwaysOnTop_ = false;
    bool showPlaylist_ = false;
    bool showInfo_ = false;
    bool showRemaining_ = false;

    bool hasSavedPos_ = false;
    int savedX_ = 0;
    int savedY_ = 0;
    float savedWidthDip_ = kDefaultWidth;

    float clientW_ = kDefaultWidth;
    float clientH_ = kCompactHeight;

    // Interaction
    HitId hoverHit_ = HitId::None;
    int hoverPlaylistIdx_ = -1;
    HitId kbFocusHit_ = HitId::None;
    std::wstring lastTooltip_;
    bool draggingSeek_ = false;
    bool draggingVol_ = false;
    double dragSeekSec_ = 0.0;
    float mouseX_ = -1.0f;
    float mouseY_ = -1.0f;
    bool mouseInside_ = false;
    float playlistScroll_ = 0.0f;

    std::array<float, AudioEngine::kSpectrumBars> spectrum_{};
    std::wstring toastText_;
    ULONGLONG toastUntil_ = 0;

    // Layout rects (DIPs)
    D2D1_RECT_F rcCover_{};
    D2D1_RECT_F rcTheme_{};
    D2D1_RECT_F rcPlaylistBtn_{};
    D2D1_RECT_F rcInfoBtn_{};
    D2D1_RECT_F rcMenu_{};
    D2D1_RECT_F rcSpectrum_{};
    D2D1_RECT_F rcOpenPrimary_{};
    D2D1_RECT_F rcSeekHit_{};
    D2D1_RECT_F rcSeekTrack_{};
    D2D1_RECT_F rcTimeRight_{};
    D2D1_RECT_F rcLoop_{};
    D2D1_RECT_F rcSpeed_{};
    D2D1_RECT_F rcPrev_{};
    D2D1_RECT_F rcPlay_{};
    D2D1_RECT_F rcNext_{};
    D2D1_RECT_F rcMute_{};
    D2D1_RECT_F rcVolHit_{};
    D2D1_RECT_F rcVolTrack_{};
    D2D1_RECT_F rcDrawer_{};
    D2D1_RECT_F rcDrawerOpenBtn_{};
    D2D1_RECT_F rcDrawerList_{};
    static constexpr float kPlaylistRowH = 30.0f;

    const ThemePalette& Palette() const {
        return (theme_ == ThemeMode::Light) ? kLightTheme : kDarkTheme;
    }

    int DipToPx(float dip) const {
        return static_cast<int>(std::round(dip * dpiScale_));
    }

    float PxToDip(int px) const {
        return static_cast<float>(px) / dpiScale_;
    }

    void ApplyThemeTitleBar() {
        const auto& p = Palette();
        BOOL dark = p.darkTitleBar ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
        COLORREF cap = p.captionColor;
        DwmSetWindowAttribute(hwnd_, 35 /*DWMWA_CAPTION_COLOR*/, &cap, sizeof(cap));
        COLORREF brd = p.windowBorder;
        DwmSetWindowAttribute(hwnd_, 34 /*DWMWA_BORDER_COLOR*/, &brd, sizeof(brd));
    }

    void InitTooltip() {
        tooltipHwnd_ = CreateWindowExW(
            WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hwnd_, nullptr, hInst_, nullptr);
        if (!tooltipHwnd_) return;

        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(hwnd_);
        ti.lpszText = const_cast<LPWSTR>(L"");
        SendMessageW(tooltipHwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        SendMessageW(tooltipHwnd_, TTM_SETMAXTIPWIDTH, 0, 320);
        SendMessageW(tooltipHwnd_, TTM_SETDELAYTIME, TTDT_INITIAL, 380);
        SendMessageW(tooltipHwnd_, TTM_SETDELAYTIME, TTDT_AUTOPOP, 6000);
    }

    std::wstring BuildTooltipForHit(HitId id, int plIdx) const {
        switch (id) {
            case HitId::ThemeBtn:
                return theme_ == ThemeMode::Dark ? L"浅色模式 (D)" : L"深色模式 (D)";
            case HitId::PlaylistBtn:
                return showPlaylist_ ? L"收起列表 (L)" : L"播放列表 (L)";
            case HitId::InfoBtn: {
                if (!currentInfo_.filePath.empty() && currentInfo_.sampleRate > 0) {
                    wchar_t b[256];
                    double khz = static_cast<double>(currentInfo_.sampleRate) / 1000.0;
                    uint32_t kbps = currentInfo_.bitrateBps / 1000;
                    if (kbps > 0) {
                        swprintf_s(b, L"%s · %.1f kHz · %uch · %u kbps · %s\n点击查看完整信息与快捷键 (I)",
                                   currentInfo_.codecName.c_str(), khz, currentInfo_.channels, kbps,
                                   FormatFileSize(currentInfo_.fileSize).c_str());
                    } else {
                        swprintf_s(b, L"%s · %.1f kHz · %uch · %s\n点击查看完整信息与快捷键 (I)",
                                   currentInfo_.codecName.c_str(), khz, currentInfo_.channels,
                                   FormatFileSize(currentInfo_.fileSize).c_str());
                    }
                    return b;
                }
                return L"快捷键与信息 (I)";
            }
            case HitId::MenuBtn: return L"更多";
            case HitId::OpenPrimaryBtn: return L"打开音频文件 (O)";
            case HitId::LoopBtn: {
                const wchar_t* s[] = {L"顺序播放 (R)", L"单曲循环 (R)", L"列表循环 (R)", L"随机播放 (R)"};
                return s[static_cast<int>(loopMode_)];
            }
            case HitId::SpeedBtn: return L"播放倍速 ([ / ])，右键重置 1x";
            case HitId::PrevBtn: return L"上一曲 (P)";
            case HitId::PlayBtn: return engine_.GetState() == PlayState::Playing ? L"暂停 (Space)" : L"播放 (Space)";
            case HitId::NextBtn: return L"下一曲 (N)";
            case HitId::MuteBtn: return muted_ ? L"取消静音 (M)" : L"静音 (M)";
            case HitId::VolBar: {
                wchar_t b[32];
                swprintf_s(b, L"音量 %d%%", static_cast<int>(std::round((muted_ ? 0.0f : volume_) * 100.0f)));
                return b;
            }
            case HitId::TimeRight: return showRemaining_ ? L"显示总时长" : L"显示剩余时长";
            case HitId::PlaylistHeaderOpen: return L"打开音频 (O)";
            case HitId::PlaylistItem:
                if (plIdx >= 0 && plIdx < static_cast<int>(playlist_.size())) {
                    return GetFileNameOnly(playlist_[plIdx]);
                }
                return L"";
            default:
                return L"";
        }
    }

    void UpdateHoverTooltip(HitId id, int plIdx) {
        if (!tooltipHwnd_) return;
        std::wstring tip = BuildTooltipForHit(id, plIdx);
        if (tip == lastTooltip_) return;
        lastTooltip_ = tip;

        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = hwnd_;
        ti.uId = reinterpret_cast<UINT_PTR>(hwnd_);
        ti.lpszText = const_cast<LPWSTR>(lastTooltip_.c_str());
        SendMessageW(tooltipHwnd_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
        if (lastTooltip_.empty()) {
            SendMessageW(tooltipHwnd_, TTM_POP, 0, 0);
        }
    }

    void CreateTextFormats() {
        auto mk = [&](ComPtr<IDWriteTextFormat>& out, const wchar_t* font, float size,
                      DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
            dwriteFactory_->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", out.GetAddressOf());
            if (out) {
                out->SetTextAlignment(align);
                out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                ComPtr<IDWriteInlineObject> trim;
                if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(out.Get(), &trim))) {
                    DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                    out->SetTrimming(&tr, trim.Get());
                }
            }
        };
        mk(fmtTitle_, L"Microsoft YaHei UI", 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        mk(fmtSub_, L"Microsoft YaHei UI", 12.0f, DWRITE_FONT_WEIGHT_REGULAR);
        mk(fmtSmall_, L"Microsoft YaHei UI", 10.5f, DWRITE_FONT_WEIGHT_REGULAR);
        mk(fmtMono_, L"Segoe UI", 11.0f, DWRITE_FONT_WEIGHT_MEDIUM);
        mk(fmtBadge_, L"Segoe UI", 10.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
        mk(fmtBtn_, L"Microsoft YaHei UI", 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    void EnsureRenderTarget() {
        if (rt_) return;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_SIZE_U sz = D2D1::SizeU(std::max<LONG>(1, rc.right - rc.left), std::max<LONG>(1, rc.bottom - rc.top));
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        props.dpiX = 96.0f * dpiScale_;
        props.dpiY = 96.0f * dpiScale_;
        if (SUCCEEDED(d2dFactory_->CreateHwndRenderTarget(
                props, D2D1::HwndRenderTargetProperties(hwnd_, sz), rt_.GetAddressOf()))) {
            rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            RebuildCoverBitmap();
        }
    }

    void RebuildCoverBitmap() {
        coverBitmap_.Reset();
        if (!rt_ || !wicFactory_ || currentInfo_.coverArtBytes.empty()) return;

        ComPtr<IWICStream> stream;
        if (FAILED(wicFactory_->CreateStream(&stream))) return;
        if (FAILED(stream->InitializeFromMemory(
                const_cast<BYTE*>(currentInfo_.coverArtBytes.data()),
                static_cast<DWORD>(currentInfo_.coverArtBytes.size())))) return;

        ComPtr<IWICBitmapDecoder> decoder;
        if (FAILED(wicFactory_->CreateDecoderFromStream(
                stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) return;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(0, &frame))) return;

        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wicFactory_->CreateFormatConverter(&conv))) return;
        if (FAILED(conv->Initialize(
                frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return;

        rt_->CreateBitmapFromWicBitmap(conv.Get(), nullptr, coverBitmap_.GetAddressOf());
    }

    void LoadConfig() {
        theme_ = DetectSystemLightTheme() ? ThemeMode::Light : ThemeMode::Dark;
        std::wstring cfg = GetConfigPath();
        if (cfg.empty()) return;
        wchar_t buf[64]{};
        int savedTheme = GetPrivateProfileIntW(L"Player", L"Theme", -1, cfg.c_str());
        if (savedTheme == 0 || savedTheme == 1) {
            theme_ = static_cast<ThemeMode>(savedTheme);
        }
        if (GetPrivateProfileStringW(L"Player", L"Volume", L"0.85", buf, 64, cfg.c_str()) > 0) {
            volume_ = std::clamp(static_cast<float>(_wtof(buf)), 0.0f, 1.0f);
        }
        muted_ = GetPrivateProfileIntW(L"Player", L"Muted", 0, cfg.c_str()) != 0;
        loopMode_ = static_cast<LoopMode>(std::clamp<int>(GetPrivateProfileIntW(L"Player", L"LoopMode", 2, cfg.c_str()), 0, 3));
        alwaysOnTop_ = GetPrivateProfileIntW(L"Player", L"AlwaysOnTop", 0, cfg.c_str()) != 0;
        showPlaylist_ = GetPrivateProfileIntW(L"Player", L"ShowPlaylist", 0, cfg.c_str()) != 0;
        showRemaining_ = GetPrivateProfileIntW(L"Player", L"ShowRemaining", 0, cfg.c_str()) != 0;
        int w = GetPrivateProfileIntW(L"Window", L"WidthDip", static_cast<int>(kDefaultWidth), cfg.c_str());
        savedWidthDip_ = std::clamp(static_cast<float>(w), kMinWidth, 1200.0f);
        if (GetPrivateProfileIntW(L"Window", L"HasPos", 0, cfg.c_str()) != 0) {
            hasSavedPos_ = true;
            savedX_ = GetPrivateProfileIntW(L"Window", L"X", 100, cfg.c_str());
            savedY_ = GetPrivateProfileIntW(L"Window", L"Y", 100, cfg.c_str());
        }
    }

    void SaveConfig() {
        std::wstring cfg = GetConfigPath();
        if (cfg.empty() || !hwnd_) return;
        wchar_t buf[64]{};
        swprintf_s(buf, L"%d", static_cast<int>(theme_));
        WritePrivateProfileStringW(L"Player", L"Theme", buf, cfg.c_str());
        swprintf_s(buf, L"%.3f", volume_);
        WritePrivateProfileStringW(L"Player", L"Volume", buf, cfg.c_str());
        WritePrivateProfileStringW(L"Player", L"Muted", muted_ ? L"1" : L"0", cfg.c_str());
        swprintf_s(buf, L"%d", static_cast<int>(loopMode_));
        WritePrivateProfileStringW(L"Player", L"LoopMode", buf, cfg.c_str());
        WritePrivateProfileStringW(L"Player", L"AlwaysOnTop", alwaysOnTop_ ? L"1" : L"0", cfg.c_str());
        WritePrivateProfileStringW(L"Player", L"ShowPlaylist", showPlaylist_ ? L"1" : L"0", cfg.c_str());
        WritePrivateProfileStringW(L"Player", L"ShowRemaining", showRemaining_ ? L"1" : L"0", cfg.c_str());

        if (!IsIconic(hwnd_)) {
            RECT wr{};
            GetWindowRect(hwnd_, &wr);
            swprintf_s(buf, L"%d", wr.left);
            WritePrivateProfileStringW(L"Window", L"X", buf, cfg.c_str());
            swprintf_s(buf, L"%d", wr.top);
            WritePrivateProfileStringW(L"Window", L"Y", buf, cfg.c_str());
            WritePrivateProfileStringW(L"Window", L"HasPos", L"1", cfg.c_str());
            swprintf_s(buf, L"%d", static_cast<int>(std::round(clientW_)));
            WritePrivateProfileStringW(L"Window", L"WidthDip", buf, cfg.c_str());
        }
    }

    void ShowToast(const std::wstring& msg, ULONGLONG ms = 1400) {
        toastText_ = msg;
        toastUntil_ = GetTickCount64() + ms;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void SetTheme(ThemeMode mode) {
        theme_ = mode;
        ApplyThemeTitleBar();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ToggleTheme() {
        SetTheme(theme_ == ThemeMode::Dark ? ThemeMode::Light : ThemeMode::Dark);
    }

    void UpdateWindowTitle() {
        if (!hwnd_) return;
        if (currentInfo_.filePath.empty()) {
            SetWindowTextW(hwnd_, kAppName);
            return;
        }
        PlayState st = engine_.GetState();
        const wchar_t* prefix = (st == PlayState::Playing) ? L"▶ " : (st == PlayState::Paused ? L"⏸ " : L"■ ");
        std::wstring title = std::wstring(prefix) + currentInfo_.title + L" - " + kAppName;
        SetWindowTextW(hwnd_, title.c_str());
    }

    void OpenPaths(const std::vector<std::wstring>& paths, bool autoPlay = true) {
        if (paths.empty()) return;

        std::vector<std::wstring> list;
        std::wstring targetFirst;

        if (paths.size() == 1) {
            DWORD attrs = GetFileAttributesW(paths[0].c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                ShowToast(L"文件不存在");
                return;
            }
            if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
                list = ScanFolderAudioFiles(paths[0]);
                if (!list.empty()) targetFirst = list[0];
            } else {
                targetFirst = paths[0];
                list = ScanFolderAudioFiles(GetParentDir(paths[0]));
                bool found = false;
                for (const auto& f : list) {
                    if (_wcsicmp(f.c_str(), targetFirst.c_str()) == 0) {
                        found = true;
                        break;
                    }
                }
                if (!found) list.insert(list.begin(), targetFirst);
            }
        } else {
            for (const auto& p : paths) {
                DWORD attrs = GetFileAttributesW(p.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES) continue;
                if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
                    auto sub = ScanFolderAudioFiles(p);
                    list.insert(list.end(), sub.begin(), sub.end());
                } else if (IsSupportedAudioFile(p)) {
                    list.push_back(p);
                }
            }
            if (!list.empty()) targetFirst = list[0];
        }

        if (list.empty()) {
            ShowToast(L"无可播放音频");
            return;
        }

        playlist_ = std::move(list);
        int idx = 0;
        for (int i = 0; i < static_cast<int>(playlist_.size()); ++i) {
            if (_wcsicmp(playlist_[i].c_str(), targetFirst.c_str()) == 0) {
                idx = i;
                break;
            }
        }
        PlayTrackAt(idx, autoPlay);
    }

    void PlayTrackAt(int idx, bool autoPlay = true) {
        if (idx < 0 || idx >= static_cast<int>(playlist_.size())) return;
        currentIndex_ = idx;
        bool ok = engine_.LoadFile(playlist_[idx], autoPlay);
        if (ok) {
            currentInfo_ = engine_.GetTrackInfo();
            RebuildCoverBitmap();
            EnsurePlaylistItemVisible(idx);
            UpdateWindowTitle();
        } else {
            currentInfo_ = TrackInfo{};
            currentInfo_.filePath = playlist_[idx];
            currentInfo_.fileName = GetFileNameOnly(playlist_[idx]);
            currentInfo_.title = StripExt(currentInfo_.fileName);
            coverBitmap_.Reset();
            ShowToast(engine_.GetLastError().empty() ? L"无法播放此文件" : engine_.GetLastError(), 2200);
            UpdateWindowTitle();
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void PlayNext(bool userInitiated) {
        if (playlist_.empty()) return;
        if (loopMode_ == LoopMode::Single && !userInitiated) {
            engine_.Seek(0.0);
            engine_.Play();
            UpdateWindowTitle();
            return;
        }
        if (loopMode_ == LoopMode::Shuffle && playlist_.size() > 1) {
            static std::mt19937 rng{std::random_device{}()};
            std::uniform_int_distribution<int> dist(0, static_cast<int>(playlist_.size()) - 1);
            int next = dist(rng);
            if (next == currentIndex_) next = (next + 1) % static_cast<int>(playlist_.size());
            PlayTrackAt(next, true);
            return;
        }
        int next = currentIndex_ + 1;
        if (next >= static_cast<int>(playlist_.size())) {
            if (loopMode_ == LoopMode::ListLoop || userInitiated) {
                next = 0;
            } else {
                UpdateWindowTitle();
                return;
            }
        }
        PlayTrackAt(next, true);
    }

    void PlayPrev() {
        if (playlist_.empty()) return;
        if (engine_.GetPositionSec() > 3.0) {
            engine_.Seek(0.0);
            return;
        }
        int prev = currentIndex_ - 1;
        if (prev < 0) prev = static_cast<int>(playlist_.size()) - 1;
        PlayTrackAt(prev, true);
    }

    void ShowOpenFileDialog() {
        std::vector<wchar_t> buf(32768, L'\0');
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_;
        ofn.lpstrFilter =
            L"音频文件\0*.mp3;*.wav;*.flac;*.m4a;*.aac;*.wma;*.ogg;*.opus;*.aif;*.aiff;*.m4b;*.mp4;*.webm;*.mkv;*.amr;*.adts\0"
            L"所有文件 (*.*)\0*.*\0\0";
        ofn.lpstrFile = buf.data();
        ofn.nMaxFile = static_cast<DWORD>(buf.size());
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER;
        if (!GetOpenFileNameW(&ofn)) return;

        std::vector<std::wstring> selected;
        const wchar_t* p = buf.data();
        std::wstring first = p;
        p += first.size() + 1;
        if (*p == L'\0') {
            selected.push_back(first);
        } else {
            while (*p) {
                std::wstring name = p;
                p += name.size() + 1;
                selected.push_back(first + L"\\" + name);
            }
        }
        OpenPaths(selected, true);
    }

    void SetAlwaysOnTop(bool top) {
        alwaysOnTop_ = top;
        SetWindowPos(hwnd_, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        ShowToast(top ? L"已置顶" : L"取消置顶", 900);
    }

    void TogglePlaylistDrawer() {
        showPlaylist_ = !showPlaylist_;
        float targetDipH = showPlaylist_ ? kExpandedHeight : kCompactHeight;
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        RECT wr{0, 0, rc.right - rc.left, DipToPx(targetDipH)};
        DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
        DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
        UINT dpi = GetDpiForWindow(hwnd_);
        AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, dpi);
        SetWindowPos(hwnd_, nullptr, 0, 0, wr.right - wr.left, wr.bottom - wr.top, SWP_NOMOVE | SWP_NOZORDER);
        if (showPlaylist_ && currentIndex_ >= 0) {
            EnsurePlaylistItemVisible(currentIndex_);
        }
    }

    void CycleLoopMode() {
        loopMode_ = static_cast<LoopMode>((static_cast<int>(loopMode_) + 1) % 4);
        const wchar_t* labels[] = {L"顺序播放", L"单曲循环", L"列表循环", L"随机播放"};
        ShowToast(labels[static_cast<int>(loopMode_)], 900);
    }

    void SetSpeedPreset(float s) {
        speed_ = std::clamp(s, 0.5f, 2.0f);
        engine_.SetSpeed(speed_);
        wchar_t buf[32];
        swprintf_s(buf, L"%.2gx", speed_);
        ShowToast(buf, 800);
    }

    void StepSpeed(int dir) {
        int nearest = 2;
        float bestDiff = 999.0f;
        for (int i = 0; i < static_cast<int>(std::size(kSpeedPresets)); ++i) {
            float d = std::fabs(speed_ - kSpeedPresets[i]);
            if (d < bestDiff) {
                bestDiff = d;
                nearest = i;
            }
        }
        int next = std::clamp(nearest + dir, 0, static_cast<int>(std::size(kSpeedPresets)) - 1);
        SetSpeedPreset(kSpeedPresets[next]);
    }

    void CycleSpeed() {
        int next = 0;
        for (int i = 0; i < static_cast<int>(std::size(kSpeedPresets)); ++i) {
            if (speed_ < kSpeedPresets[i] - 0.02f) {
                next = i;
                break;
            }
            next = 0;
        }
        SetSpeedPreset(kSpeedPresets[next]);
    }

    void AdjustVolume(float delta) {
        volume_ = std::clamp(volume_ + delta, 0.0f, 1.0f);
        if (muted_ && volume_ > 0.0f) {
            muted_ = false;
            engine_.SetMuted(false);
        }
        engine_.SetVolume(volume_);
        wchar_t buf[32];
        swprintf_s(buf, L"%d%%", static_cast<int>(std::round(volume_ * 100.0f)));
        ShowToast(buf, 750);
    }

    void ToggleMute() {
        muted_ = !muted_;
        engine_.SetMuted(muted_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void OpenContainingFolder() {
        if (currentInfo_.filePath.empty()) return;
        std::wstring arg = L"/select,\"" + currentInfo_.filePath + L"\"";
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    }

    // Destructive action: keep explicit consequence confirmation
    void DeleteCurrentToRecycleBin() {
        if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(playlist_.size())) return;
        std::wstring path = playlist_[currentIndex_];
        std::wstring msg = L"将文件移到回收站？移入后可在系统回收站还原。\n\n" + GetFileNameOnly(path);
        if (MessageBoxW(hwnd_, msg.c_str(), L"移到回收站", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }

        engine_.StopAndClose();

        std::wstring dblNull = path;
        dblNull.push_back(L'\0');
        dblNull.push_back(L'\0');
        SHFILEOPSTRUCTW op{};
        op.hwnd = hwnd_;
        op.wFunc = FO_DELETE;
        op.pFrom = dblNull.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;
        if (SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted) {
            playlist_.erase(playlist_.begin() + currentIndex_);
            if (playlist_.empty()) {
                currentIndex_ = -1;
                currentInfo_ = TrackInfo{};
                coverBitmap_.Reset();
                UpdateWindowTitle();
                ShowToast(L"已移到回收站");
            } else {
                if (currentIndex_ >= static_cast<int>(playlist_.size())) {
                    currentIndex_ = static_cast<int>(playlist_.size()) - 1;
                }
                PlayTrackAt(currentIndex_, true);
            }
        } else {
            PlayTrackAt(currentIndex_, false);
            ShowToast(L"删除失败");
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    // Permanent system registry change: keep clear consequence dialog + direct jump to Windows Default Apps
    void PromptRegisterDefaultAudio() {
        std::wstring msg =
            L"将在当前用户注册表中把 MiniAudioPlayer 注册为系统音频应用（MP3 / WAV / FLAC / M4A / AAC / WMA / OGG / OPUS / AIFF）。\n\n"
            L"注册后将打开 Windows「默认应用」设置，你可在列表中将各音频格式的默认打开方式设为 MiniAudioPlayer。\n\n"
            L"是否继续？";
        if (MessageBoxW(hwnd_, msg.c_str(), L"设为默认音频播放器", MB_YESNO | MB_ICONINFORMATION) != IDYES) {
            return;
        }
        if (RegisterDefaultAudioApp()) {
            ShowToast(L"已注册默认音频应用", 2200);
            OpenWindowsDefaultAppsSettings(hwnd_);
        } else {
            ShowToast(L"注册失败", 2000);
        }
    }

    void PromptUnregisterDefaultAudio() {
        std::wstring msg =
            L"将移除当前用户注册表中的 MiniAudioPlayer 音频关联与默认应用注册项。\n\n"
            L"是否继续？";
        if (MessageBoxW(hwnd_, msg.c_str(), L"取消默认音频关联", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
            return;
        }
        UnregisterDefaultAudioApp();
        ShowToast(L"已取消关联注册", 1800);
    }

    void ShowContextMenu(int screenX, int screenY) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_OPEN, L"打开音频...\tO");
        AppendMenuW(menu, MF_STRING | (currentInfo_.filePath.empty() ? MF_GRAYED : 0), IDM_OPEN_FOLDER, L"打开所在文件夹\tF");
        AppendMenuW(menu, MF_STRING | (currentInfo_.filePath.empty() ? MF_GRAYED : 0), IDM_COPY_PATH, L"复制路径\tCtrl+C");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        AppendMenuW(menu, MF_STRING, IDM_PLAY_PAUSE, engine_.GetState() == PlayState::Playing ? L"暂停\tSpace" : L"播放\tSpace");
        AppendMenuW(menu, MF_STRING | (playlist_.size() < 2 ? MF_GRAYED : 0), IDM_PREV, L"上一曲\tP");
        AppendMenuW(menu, MF_STRING | (playlist_.size() < 2 ? MF_GRAYED : 0), IDM_NEXT, L"下一曲\tN");

        HMENU loopMenu = CreatePopupMenu();
        AppendMenuW(loopMenu, MF_STRING | (loopMode_ == LoopMode::Sequential ? MF_CHECKED : 0), IDM_LOOP_SEQ, L"顺序播放");
        AppendMenuW(loopMenu, MF_STRING | (loopMode_ == LoopMode::Single ? MF_CHECKED : 0), IDM_LOOP_SINGLE, L"单曲循环");
        AppendMenuW(loopMenu, MF_STRING | (loopMode_ == LoopMode::ListLoop ? MF_CHECKED : 0), IDM_LOOP_LIST, L"列表循环");
        AppendMenuW(loopMenu, MF_STRING | (loopMode_ == LoopMode::Shuffle ? MF_CHECKED : 0), IDM_LOOP_SHUFFLE, L"随机播放");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(loopMenu), L"循环模式");

        HMENU spdMenu = CreatePopupMenu();
        const UINT spdIds[] = {IDM_SPEED_050, IDM_SPEED_075, IDM_SPEED_100, IDM_SPEED_125, IDM_SPEED_150, IDM_SPEED_200};
        const wchar_t* spdTxt[] = {L"0.5x", L"0.75x", L"1.0x", L"1.25x", L"1.5x", L"2.0x"};
        for (int i = 0; i < 6; ++i) {
            AppendMenuW(spdMenu, MF_STRING | (std::fabs(speed_ - kSpeedPresets[i]) < 0.02f ? MF_CHECKED : 0), spdIds[i], spdTxt[i]);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(spdMenu), L"倍速");

        HMENU themeMenu = CreatePopupMenu();
        AppendMenuW(themeMenu, MF_STRING | (theme_ == ThemeMode::Light ? MF_CHECKED : 0), IDM_THEME_LIGHT, L"浅色模式");
        AppendMenuW(themeMenu, MF_STRING | (theme_ == ThemeMode::Dark ? MF_CHECKED : 0), IDM_THEME_DARK, L"深色模式");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(themeMenu), L"外观主题");

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (showPlaylist_ ? MF_CHECKED : 0), IDM_TOGGLE_PLAYLIST, L"播放列表\tL");
        AppendMenuW(menu, MF_STRING | (alwaysOnTop_ ? MF_CHECKED : 0), IDM_TOGGLE_TOP, L"窗口置顶\tT");
        AppendMenuW(menu, MF_STRING | (showInfo_ ? MF_CHECKED : 0), IDM_TOGGLE_INFO, L"音频信息\tI");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

        bool registered = IsDefaultAudioRegistered();
        AppendMenuW(menu, MF_STRING | (registered ? MF_CHECKED : 0), IDM_REGISTER_DEFAULT,
                    registered ? L"重新注册并设为默认音频打开方式...\tA" : L"注册为默认音频打开方式...\tA");
        if (registered) {
            AppendMenuW(menu, MF_STRING, IDM_OPEN_DEFAULT_SETTINGS, L"打开系统「默认应用」设置");
            AppendMenuW(menu, MF_STRING, IDM_UNREGISTER_DEFAULT, L"取消默认关联注册...");
        }

        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (currentInfo_.filePath.empty() ? MF_GRAYED : 0), IDM_DELETE_FILE, L"移到回收站...\tDelete");
        AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出\tEsc");

        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, hwnd_, nullptr);
        DestroyMenu(menu);

        switch (cmd) {
            case IDM_OPEN: ShowOpenFileDialog(); break;
            case IDM_OPEN_FOLDER: OpenContainingFolder(); break;
            case IDM_COPY_PATH: CopyTextToClipboard(hwnd_, currentInfo_.filePath); ShowToast(L"已复制"); break;
            case IDM_PLAY_PAUSE: engine_.TogglePlayPause(); UpdateWindowTitle(); break;
            case IDM_PREV: PlayPrev(); break;
            case IDM_NEXT: PlayNext(true); break;
            case IDM_LOOP_SEQ: loopMode_ = LoopMode::Sequential; break;
            case IDM_LOOP_SINGLE: loopMode_ = LoopMode::Single; break;
            case IDM_LOOP_LIST: loopMode_ = LoopMode::ListLoop; break;
            case IDM_LOOP_SHUFFLE: loopMode_ = LoopMode::Shuffle; break;
            case IDM_SPEED_050: SetSpeedPreset(0.5f); break;
            case IDM_SPEED_075: SetSpeedPreset(0.75f); break;
            case IDM_SPEED_100: SetSpeedPreset(1.0f); break;
            case IDM_SPEED_125: SetSpeedPreset(1.25f); break;
            case IDM_SPEED_150: SetSpeedPreset(1.5f); break;
            case IDM_SPEED_200: SetSpeedPreset(2.0f); break;
            case IDM_THEME_LIGHT: SetTheme(ThemeMode::Light); break;
            case IDM_THEME_DARK: SetTheme(ThemeMode::Dark); break;
            case IDM_TOGGLE_TOP: SetAlwaysOnTop(!alwaysOnTop_); break;
            case IDM_TOGGLE_PLAYLIST: TogglePlaylistDrawer(); break;
            case IDM_TOGGLE_INFO: showInfo_ = !showInfo_; InvalidateRect(hwnd_, nullptr, FALSE); break;
            case IDM_REGISTER_DEFAULT: PromptRegisterDefaultAudio(); break;
            case IDM_OPEN_DEFAULT_SETTINGS: OpenWindowsDefaultAppsSettings(hwnd_); break;
            case IDM_UNREGISTER_DEFAULT: PromptUnregisterDefaultAudio(); break;
            case IDM_DELETE_FILE: DeleteCurrentToRecycleBin(); break;
            case IDM_EXIT: PostMessageW(hwnd_, WM_CLOSE, 0, 0); break;
            default: break;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void ComputeLayout() {
        const float pad = 16.0f;
        const float w = clientW_;

        // Header: 52x52 cover + clean title/artist + 4 crisp utility buttons
        rcCover_ = D2D1::RectF(pad, 14.0f, pad + 52.0f, 66.0f);
        float btnSz = 26.0f;
        float gap = 4.0f;
        float btnY = 18.0f;
        rcMenu_ = D2D1::RectF(w - pad - btnSz, btnY, w - pad, btnY + btnSz);
        rcInfoBtn_ = D2D1::RectF(rcMenu_.left - gap - btnSz, btnY, rcMenu_.left - gap, btnY + btnSz);
        rcPlaylistBtn_ = D2D1::RectF(rcInfoBtn_.left - gap - btnSz, btnY, rcInfoBtn_.left - gap, btnY + btnSz);
        rcTheme_ = D2D1::RectF(rcPlaylistBtn_.left - gap - btnSz, btnY, rcPlaylistBtn_.left - gap, btnY + btnSz);

        // Spectrum / Empty primary action zone
        rcSpectrum_ = D2D1::RectF(pad, 76.0f, w - pad, 114.0f);
        float openW = 128.0f;
        float openH = 34.0f;
        float openX = (w - openW) * 0.5f;
        float openY = (rcSpectrum_.top + rcSpectrum_.bottom - openH) * 0.5f;
        rcOpenPrimary_ = D2D1::RectF(openX, openY, openX + openW, openY + openH);

        // Seek bar
        rcSeekTrack_ = D2D1::RectF(pad, 124.0f, w - pad, 129.0f);
        rcSeekHit_ = D2D1::RectF(pad - 4.0f, 116.0f, w - pad + 4.0f, 138.0f);
        rcTimeRight_ = D2D1::RectF(w - pad - 66.0f, 134.0f, w - pad, 150.0f);

        // Transport controls row (center y = 176)
        float cy = 176.0f;
        float cx = w * 0.5f;
        rcPlay_ = D2D1::RectF(cx - 21.0f, cy - 21.0f, cx + 21.0f, cy + 21.0f);
        rcPrev_ = D2D1::RectF(rcPlay_.left - 12.0f - 30.0f, cy - 15.0f, rcPlay_.left - 12.0f, cy + 15.0f);
        rcNext_ = D2D1::RectF(rcPlay_.right + 12.0f, cy - 15.0f, rcPlay_.right + 12.0f + 30.0f, cy + 15.0f);

        rcLoop_ = D2D1::RectF(pad, cy - 14.0f, pad + 28.0f, cy + 14.0f);
        rcSpeed_ = D2D1::RectF(rcLoop_.right + 6.0f, cy - 12.0f, rcLoop_.right + 48.0f, cy + 12.0f);

        float volW = std::clamp(w * 0.17f, 54.0f, 84.0f);
        rcVolTrack_ = D2D1::RectF(w - pad - volW, cy - 2.0f, w - pad, cy + 2.0f);
        rcVolHit_ = D2D1::RectF(rcVolTrack_.left - 4.0f, cy - 12.0f, rcVolTrack_.right + 4.0f, cy + 12.0f);
        rcMute_ = D2D1::RectF(rcVolTrack_.left - 6.0f - 26.0f, cy - 13.0f, rcVolTrack_.left - 6.0f, cy + 13.0f);

        // Playlist drawer
        rcDrawer_ = D2D1::RectF(0.0f, kCompactHeight, w, clientH_);
        rcDrawerOpenBtn_ = D2D1::RectF(w - pad - 56.0f, kCompactHeight + 8.0f, w - pad, kCompactHeight + 28.0f);
        rcDrawerList_ = D2D1::RectF(10.0f, kCompactHeight + 34.0f, w - 10.0f, std::max(kCompactHeight + 34.0f, clientH_ - 10.0f));
    }

    float MaxPlaylistScroll() const {
        float viewH = std::max(0.0f, rcDrawerList_.bottom - rcDrawerList_.top);
        float contentH = static_cast<float>(playlist_.size()) * kPlaylistRowH;
        return std::max(0.0f, contentH - viewH);
    }

    void EnsurePlaylistItemVisible(int idx) {
        if (idx < 0) return;
        ComputeLayout();
        float topY = static_cast<float>(idx) * kPlaylistRowH;
        float botY = topY + kPlaylistRowH;
        float viewH = std::max(1.0f, rcDrawerList_.bottom - rcDrawerList_.top);
        if (topY < playlistScroll_) playlistScroll_ = topY;
        else if (botY > playlistScroll_ + viewH) playlistScroll_ = botY - viewH;
        playlistScroll_ = std::clamp(playlistScroll_, 0.0f, MaxPlaylistScroll());
    }

    HitId HitTest(float x, float y, int& outPlIdx) const {
        outPlIdx = -1;
        if (showInfo_) return HitId::InfoDismiss;
        if (PointInRect(x, y, rcTheme_)) return HitId::ThemeBtn;
        if (PointInRect(x, y, rcPlaylistBtn_)) return HitId::PlaylistBtn;
        if (PointInRect(x, y, rcInfoBtn_)) return HitId::InfoBtn;
        if (PointInRect(x, y, rcMenu_)) return HitId::MenuBtn;
        if (currentInfo_.filePath.empty() && PointInRect(x, y, rcOpenPrimary_)) return HitId::OpenPrimaryBtn;
        if (PointInRect(x, y, rcSeekHit_)) return HitId::SeekBar;
        if (PointInRect(x, y, rcTimeRight_)) return HitId::TimeRight;
        if (PointInRect(x, y, rcPlay_)) return HitId::PlayBtn;
        if (PointInRect(x, y, rcPrev_)) return HitId::PrevBtn;
        if (PointInRect(x, y, rcNext_)) return HitId::NextBtn;
        if (PointInRect(x, y, rcLoop_)) return HitId::LoopBtn;
        if (PointInRect(x, y, rcSpeed_)) return HitId::SpeedBtn;
        if (PointInRect(x, y, rcMute_)) return HitId::MuteBtn;
        if (PointInRect(x, y, rcVolHit_)) return HitId::VolBar;
        if (PointInRect(x, y, rcCover_)) return HitId::CoverArea;
        if (showPlaylist_ && clientH_ > kCompactHeight + 40.0f) {
            if (PointInRect(x, y, rcDrawerOpenBtn_)) return HitId::PlaylistHeaderOpen;
            if (PointInRect(x, y, rcDrawerList_)) {
                int idx = static_cast<int>(std::floor((y - rcDrawerList_.top + playlistScroll_) / kPlaylistRowH));
                if (idx >= 0 && idx < static_cast<int>(playlist_.size())) {
                    outPlIdx = idx;
                    return HitId::PlaylistItem;
                }
            }
        }
        return HitId::None;
    }

    // Crisp vector icon helpers
    void DrawPlayGlyph(ID2D1Brush* brush, float cx, float cy, float r) {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(d2dFactory_->CreatePathGeometry(&geo))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(&sink))) return;
        sink->BeginFigure(D2D1::Point2F(cx - r * 0.42f, cy - r * 0.62f), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(cx + r * 0.68f, cy));
        sink->AddLine(D2D1::Point2F(cx - r * 0.42f, cy + r * 0.62f));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        rt_->FillGeometry(geo.Get(), brush);
    }

    void DrawSkipGlyph(ID2D1Brush* brush, float cx, float cy, bool next) {
        float dir = next ? 1.0f : -1.0f;
        ComPtr<ID2D1PathGeometry> geo;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&geo))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(geo->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(cx - dir * 5.0f, cy - 5.5f), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx + dir * 3.5f, cy));
                sink->AddLine(D2D1::Point2F(cx - dir * 5.0f, cy + 5.5f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                rt_->FillGeometry(geo.Get(), brush);
            }
        }
        float barX = next ? (cx + 4.0f) : (cx - 6.0f);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(barX, cy - 5.5f, barX + 2.0f, cy + 5.5f), 1.0f, 1.0f), brush);
    }

    void DrawSpeakerGlyph(ID2D1Brush* brush, float cx, float cy, bool muted, float vol) {
        ComPtr<ID2D1PathGeometry> geo;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&geo))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(geo->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(cx - 7.0f, cy - 2.5f), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx - 3.5f, cy - 2.5f));
                sink->AddLine(D2D1::Point2F(cx + 0.5f, cy - 6.0f));
                sink->AddLine(D2D1::Point2F(cx + 0.5f, cy + 6.0f));
                sink->AddLine(D2D1::Point2F(cx - 3.5f, cy + 2.5f));
                sink->AddLine(D2D1::Point2F(cx - 7.0f, cy + 2.5f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                rt_->FillGeometry(geo.Get(), brush);
            }
        }
        if (muted || vol <= 0.001f) {
            rt_->DrawLine(D2D1::Point2F(cx + 3.0f, cy - 3.0f), D2D1::Point2F(cx + 8.0f, cy + 3.0f), brush, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 8.0f, cy - 3.0f), D2D1::Point2F(cx + 3.0f, cy + 3.0f), brush, 1.5f);
        } else {
            rt_->DrawLine(D2D1::Point2F(cx + 3.5f, cy - 2.5f), D2D1::Point2F(cx + 3.5f, cy + 2.5f), brush, 1.5f);
            if (vol > 0.45f) {
                rt_->DrawLine(D2D1::Point2F(cx + 6.5f, cy - 4.5f), D2D1::Point2F(cx + 6.5f, cy + 4.5f), brush, 1.5f);
            }
        }
    }

    void DrawThemeGlyph(ID2D1Brush* brush, float cx, float cy) {
        if (theme_ == ThemeMode::Dark) {
            // Sun icon (switches to Light mode)
            rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 3.4f, 3.4f), brush, 1.4f);
            for (int i = 0; i < 8; ++i) {
                float a = static_cast<float>(i) * 0.78539816f;
                float c = std::cos(a), s = std::sin(a);
                rt_->DrawLine(D2D1::Point2F(cx + c * 5.2f, cy + s * 5.2f),
                              D2D1::Point2F(cx + c * 7.2f, cy + s * 7.2f), brush, 1.3f);
            }
        } else {
            // Crescent moon icon (switches to Dark mode)
            ComPtr<ID2D1PathGeometry> geo;
            if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&geo))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(cx + 1.0f, cy - 6.0f), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + 5.5f, cy + 2.5f), D2D1::SizeF(6.2f, 6.2f), 0.0f,
                                                  D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + 1.0f, cy - 6.0f), D2D1::SizeF(5.0f, 5.0f), 0.0f,
                                                  D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    rt_->FillGeometry(geo.Get(), brush);
                }
            }
        }
    }

    void DrawInfoGlyph(ID2D1Brush* brush, float cx, float cy) {
        rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.2f, 6.2f), brush, 1.3f);
        rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - 2.6f), 0.9f, 0.9f), brush);
        rt_->DrawLine(D2D1::Point2F(cx, cy - 0.5f), D2D1::Point2F(cx, cy + 3.4f), brush, 1.4f);
    }

    void DrawLoopGlyph(ID2D1Brush* brush, float cx, float cy) {
        if (loopMode_ == LoopMode::Sequential) {
            // Clean right arrow
            rt_->DrawLine(D2D1::Point2F(cx - 6.0f, cy), D2D1::Point2F(cx + 5.5f, cy), brush, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.0f, cy - 3.5f), D2D1::Point2F(cx + 5.8f, cy), brush, 1.5f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.0f, cy + 3.5f), D2D1::Point2F(cx + 5.8f, cy), brush, 1.5f);
        } else if (loopMode_ == LoopMode::Shuffle) {
            // Crossed arrows
            rt_->DrawLine(D2D1::Point2F(cx - 6.0f, cy - 3.8f), D2D1::Point2F(cx + 5.5f, cy + 3.8f), brush, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx - 6.0f, cy + 3.8f), D2D1::Point2F(cx + 5.5f, cy - 3.8f), brush, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy - 4.2f), D2D1::Point2F(cx + 5.8f, cy - 3.8f), brush, 1.4f);
            rt_->DrawLine(D2D1::Point2F(cx + 2.5f, cy + 4.2f), D2D1::Point2F(cx + 5.8f, cy + 3.8f), brush, 1.4f);
        } else {
            // Repeat loop rectangle with arrowheads
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(cx - 6.0f, cy - 4.0f, cx + 6.0f, cy + 4.0f), 2.5f, 2.5f);
            rt_->DrawRoundedRectangle(rr, brush, 1.4f);
            if (loopMode_ == LoopMode::Single) {
                rt_->DrawLine(D2D1::Point2F(cx, cy - 2.2f), D2D1::Point2F(cx, cy + 2.2f), brush, 1.5f);
            }
        }
    }

    void Render() {
        EnsureRenderTarget();
        if (!rt_) return;

        ComputeLayout();
        engine_.GetSpectrum(spectrum_.data());
        const auto& pal = Palette();

        rt_->BeginDraw();
        rt_->Clear(D2D1::ColorF(pal.bg));

        ComPtr<ID2D1SolidColorBrush> brText, brSub, brDim, brSurf, brSurfAlt, brHover, brAccentSolid, brBorder, brOnAccent, brDanger;
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.text), &brText);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.textSub), &brSub);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.textDim), &brDim);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.surface), &brSurf);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.surfaceAlt), &brSurfAlt);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.hover), &brHover);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.accentSolid), &brAccentSolid);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.border), &brBorder);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.onAccent), &brOnAccent);
        rt_->CreateSolidColorBrush(D2D1::ColorF(pal.danger), &brDanger);

        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, D2D1::ColorF(pal.accent1)},
            {1.0f, D2D1::ColorF(pal.accent2)}
        };
        ComPtr<ID2D1GradientStopCollection> stopColl;
        ComPtr<ID2D1LinearGradientBrush> brAccent;
        if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 2, &stopColl))) {
            rt_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(16.0f, 0.0f), D2D1::Point2F(clientW_ - 16.0f, 0.0f)),
                stopColl.Get(), &brAccent);
        }
        ID2D1Brush* accent = brAccent ? static_cast<ID2D1Brush*>(brAccent.Get()) : static_cast<ID2D1Brush*>(brAccentSolid.Get());

        // 1. Cover Art / Audio Emblem
        D2D1_ROUNDED_RECT rrCover = D2D1::RoundedRect(rcCover_, 10.0f, 10.0f);
        rt_->FillRoundedRectangle(rrCover, brSurf.Get());
        if (coverBitmap_) {
            ComPtr<ID2D1RoundedRectangleGeometry> clipGeo;
            if (SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(rrCover, &clipGeo))) {
                rt_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clipGeo.Get()), nullptr);
                rt_->DrawBitmap(coverBitmap_.Get(), rcCover_, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                rt_->PopLayer();
            }
        } else {
            const float bh[] = {10.0f, 20.0f, 26.0f, 16.0f, 9.0f};
            float bx0 = rcCover_.left + 10.0f;
            float cy = (rcCover_.top + rcCover_.bottom) * 0.5f - (currentInfo_.codecName.empty() ? 0.0f : 5.0f);
            for (int i = 0; i < 5; ++i) {
                float x = bx0 + i * 7.0f;
                float h = bh[i];
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, cy - h * 0.5f, x + 3.8f, cy + h * 0.5f), 1.9f, 1.9f), accent);
            }
            if (!currentInfo_.codecName.empty() && fmtBadge_) {
                D2D1_RECT_F rcBadge = D2D1::RectF(rcCover_.left + 3.0f, rcCover_.bottom - 15.0f, rcCover_.right - 3.0f, rcCover_.bottom - 2.0f);
                rt_->DrawTextW(currentInfo_.codecName.c_str(), static_cast<UINT32>(currentInfo_.codecName.size()),
                               fmtBadge_.Get(), rcBadge, brSub.Get());
            }
        }
        rt_->DrawRoundedRectangle(rrCover, brBorder.Get(), 1.0f);

        // 2. Clean Primary Title & Optional Artist (zero slogans, zero redundant microcopy)
        float textLeft = rcCover_.right + 12.0f;
        float textRight = rcTheme_.left - 8.0f;
        if (textRight > textLeft + 20.0f) {
            std::wstring title = currentInfo_.title.empty() ? kAppName : currentInfo_.title;
            std::wstring subtitle = currentInfo_.artist;
            if (subtitle.empty() && !currentInfo_.filePath.empty() && playlist_.size() > 1) {
                wchar_t idxBuf[32];
                swprintf_s(idxBuf, L"%d / %zu", currentIndex_ + 1, playlist_.size());
                subtitle = idxBuf;
            }

            if (subtitle.empty()) {
                rt_->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fmtTitle_.Get(),
                               D2D1::RectF(textLeft, rcCover_.top, textRight, rcCover_.bottom), brText.Get());
            } else {
                rt_->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fmtTitle_.Get(),
                               D2D1::RectF(textLeft, 17.0f, textRight, 41.0f), brText.Get());
                rt_->DrawTextW(subtitle.c_str(), static_cast<UINT32>(subtitle.size()), fmtSub_.Get(),
                               D2D1::RectF(textLeft, 40.0f, textRight, 60.0f), brSub.Get());
            }
        }

        // 3. Top-right utility icon buttons: Theme, Playlist, Info (i), Menu
        auto drawUtilBtn = [&](const D2D1_RECT_F& r, HitId id, bool active) {
            if (hoverHit_ == id || active) {
                rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), active ? brSurf.Get() : brHover.Get());
                if (active) rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brAccentSolid.Get(), 1.0f);
            }
            if (kbFocusHit_ == id) {
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), brAccentSolid.Get(), 1.5f);
            }
        };
        drawUtilBtn(rcTheme_, HitId::ThemeBtn, false);
        drawUtilBtn(rcPlaylistBtn_, HitId::PlaylistBtn, showPlaylist_);
        drawUtilBtn(rcInfoBtn_, HitId::InfoBtn, showInfo_);
        drawUtilBtn(rcMenu_, HitId::MenuBtn, false);

        DrawThemeGlyph(hoverHit_ == HitId::ThemeBtn ? brText.Get() : brSub.Get(),
                       (rcTheme_.left + rcTheme_.right) * 0.5f, (rcTheme_.top + rcTheme_.bottom) * 0.5f);

        {
            ID2D1Brush* b = showPlaylist_ ? brAccentSolid.Get() : (hoverHit_ == HitId::PlaylistBtn ? brText.Get() : brSub.Get());
            float x0 = rcPlaylistBtn_.left + 6.0f, x1 = rcPlaylistBtn_.right - 6.0f;
            float cy = (rcPlaylistBtn_.top + rcPlaylistBtn_.bottom) * 0.5f;
            rt_->DrawLine(D2D1::Point2F(x0, cy - 4.2f), D2D1::Point2F(x1, cy - 4.2f), b, 1.5f);
            rt_->DrawLine(D2D1::Point2F(x0, cy), D2D1::Point2F(x1, cy), b, 1.5f);
            rt_->DrawLine(D2D1::Point2F(x0, cy + 4.2f), D2D1::Point2F(x1 - 3.0f, cy + 4.2f), b, 1.5f);
        }

        DrawInfoGlyph(showInfo_ ? brAccentSolid.Get() : (hoverHit_ == HitId::InfoBtn ? brText.Get() : brSub.Get()),
                      (rcInfoBtn_.left + rcInfoBtn_.right) * 0.5f, (rcInfoBtn_.top + rcInfoBtn_.bottom) * 0.5f);

        {
            ID2D1Brush* b = (hoverHit_ == HitId::MenuBtn ? brText.Get() : brSub.Get());
            float cx = (rcMenu_.left + rcMenu_.right) * 0.5f;
            float cy = (rcMenu_.top + rcMenu_.bottom) * 0.5f;
            for (int i = -1; i <= 1; ++i) {
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + i * 4.5f, cy), 1.35f, 1.35f), b);
            }
        }

        // 4. Center Stage: Self-explanatory primary button when empty, real-time 32-bar spectrum when loaded
        if (currentInfo_.filePath.empty()) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcSpectrum_, 8.0f, 8.0f), brSurfAlt.Get());
            D2D1_ROUNDED_RECT rrBtn = D2D1::RoundedRect(rcOpenPrimary_, 17.0f, 17.0f);
            rt_->FillRoundedRectangle(rrBtn, hoverHit_ == HitId::OpenPrimaryBtn ? brAccentSolid.Get() : accent);
            if (kbFocusHit_ == HitId::OpenPrimaryBtn) {
                rt_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rcOpenPrimary_.left - 2, rcOpenPrimary_.top - 2,
                                                                        rcOpenPrimary_.right + 2, rcOpenPrimary_.bottom + 2), 19.0f, 19.0f),
                                          brText.Get(), 1.5f);
            }
            rt_->DrawTextW(L"打开音频", 4, fmtBtn_.Get(), rcOpenPrimary_, brOnAccent.Get());
        } else {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcSpectrum_, 8.0f, 8.0f), brSurf.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rcSpectrum_, 8.0f, 8.0f), brBorder.Get(), 1.0f);
            const int n = AudioEngine::kSpectrumBars;
            float innerL = rcSpectrum_.left + 8.0f;
            float innerR = rcSpectrum_.right - 8.0f;
            float innerB = rcSpectrum_.bottom - 5.0f;
            float maxH = (rcSpectrum_.bottom - rcSpectrum_.top) - 10.0f;
            float step = (innerR - innerL) / static_cast<float>(n);
            float barW = std::max(2.0f, step * 0.62f);

            for (int i = 0; i < n; ++i) {
                float v = spectrum_[i];
                float h = std::max(2.5f, v * maxH);
                float x = innerL + i * step + (step - barW) * 0.5f;
                D2D1_RECT_F br = D2D1::RectF(x, innerB - h, x + barW, innerB);
                rt_->FillRoundedRectangle(D2D1::RoundedRect(br, barW * 0.45f, barW * 0.45f),
                                          v > 0.01f ? accent : brBorder.Get());
            }
        }

        // 5. Progress / Seek Bar
        double dur = engine_.GetDurationSec();
        double pos = draggingSeek_ ? dragSeekSec_ : engine_.GetPositionSec();
        float frac = (dur > 0.001) ? static_cast<float>(std::clamp(pos / dur, 0.0, 1.0)) : 0.0f;
        bool seekHot = (hoverHit_ == HitId::SeekBar || draggingSeek_);

        D2D1_RECT_F track = rcSeekTrack_;
        if (seekHot) {
            track.top -= 1.0f;
            track.bottom += 1.0f;
        }
        float rad = (track.bottom - track.top) * 0.5f;
        rt_->FillRoundedRectangle(D2D1::RoundedRect(track, rad, rad), brHover.Get());

        float fillX = track.left + (track.right - track.left) * frac;
        if (fillX > track.left + 1.0f) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, fillX, track.bottom), rad, rad), accent);
        }
        if (seekHot || dur > 0.001) {
            float thumbR = seekHot ? 6.0f : 4.2f;
            float thumbY = (track.top + track.bottom) * 0.5f;
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, thumbY), thumbR, thumbR), brAccentSolid.Get());
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, thumbY), thumbR - 1.8f, thumbR - 1.8f), brSurf.Get());
        }

        if (seekHot && dur > 0.001 && mouseInside_) {
            float hFrac = std::clamp((mouseX_ - track.left) / std::max(1.0f, track.right - track.left), 0.0f, 1.0f);
            std::wstring tip = FormatTime(draggingSeek_ ? dragSeekSec_ : (hFrac * dur));
            float tx = std::clamp(draggingSeek_ ? fillX : mouseX_, track.left + 22.0f, track.right - 22.0f);
            D2D1_RECT_F tipRc = D2D1::RectF(tx - 24.0f, track.top - 22.0f, tx + 24.0f, track.top - 4.0f);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(tipRc, 4.0f, 4.0f), brSurf.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(tipRc, 4.0f, 4.0f), brBorder.Get(), 1.0f);
            rt_->DrawTextW(tip.c_str(), static_cast<UINT32>(tip.size()), fmtBadge_.Get(), tipRc, brText.Get());
        }

        std::wstring leftT = FormatTime(pos);
        std::wstring rightT = (showRemaining_ && dur > 0.0) ? FormatTime(std::max(0.0, dur - pos), true) : FormatTime(dur);
        rt_->DrawTextW(leftT.c_str(), static_cast<UINT32>(leftT.size()), fmtMono_.Get(),
                       D2D1::RectF(rcSeekTrack_.left, 134.0f, rcSeekTrack_.left + 70.0f, 150.0f), brSub.Get());
        fmtMono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        rt_->DrawTextW(rightT.c_str(), static_cast<UINT32>(rightT.size()), fmtMono_.Get(),
                       rcTimeRight_, hoverHit_ == HitId::TimeRight ? brText.Get() : brSub.Get());
        fmtMono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

        // 6. Transport Controls
        if (hoverHit_ == HitId::LoopBtn) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcLoop_, 6.0f, 6.0f), brHover.Get());
        }
        if (kbFocusHit_ == HitId::LoopBtn) {
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rcLoop_, 6.0f, 6.0f), brAccentSolid.Get(), 1.5f);
        }
        DrawLoopGlyph(loopMode_ != LoopMode::Sequential ? brAccentSolid.Get() : (hoverHit_ == HitId::LoopBtn ? brText.Get() : brSub.Get()),
                      (rcLoop_.left + rcLoop_.right) * 0.5f, (rcLoop_.top + rcLoop_.bottom) * 0.5f);

        {
            bool nonDefault = std::fabs(speed_ - 1.0f) > 0.02f;
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcSpeed_, 12.0f, 12.0f),
                                      hoverHit_ == HitId::SpeedBtn ? brHover.Get() : brSurf.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rcSpeed_, 12.0f, 12.0f),
                                      (nonDefault || kbFocusHit_ == HitId::SpeedBtn) ? brAccentSolid.Get() : brBorder.Get(),
                                      kbFocusHit_ == HitId::SpeedBtn ? 1.5f : 1.0f);
            wchar_t sb[16];
            swprintf_s(sb, L"%.2gx", speed_);
            rt_->DrawTextW(sb, static_cast<UINT32>(wcslen(sb)), fmtBadge_.Get(), rcSpeed_,
                           nonDefault ? brAccentSolid.Get() : brSub.Get());
        }

        if (hoverHit_ == HitId::PrevBtn) rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F((rcPrev_.left + rcPrev_.right) * 0.5f, (rcPrev_.top + rcPrev_.bottom) * 0.5f), 15.0f, 15.0f), brHover.Get());
        if (hoverHit_ == HitId::NextBtn) rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F((rcNext_.left + rcNext_.right) * 0.5f, (rcNext_.top + rcNext_.bottom) * 0.5f), 15.0f, 15.0f), brHover.Get());
        if (kbFocusHit_ == HitId::PrevBtn) rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F((rcPrev_.left + rcPrev_.right) * 0.5f, (rcPrev_.top + rcPrev_.bottom) * 0.5f), 15.0f, 15.0f), brAccentSolid.Get(), 1.5f);
        if (kbFocusHit_ == HitId::NextBtn) rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F((rcNext_.left + rcNext_.right) * 0.5f, (rcNext_.top + rcNext_.bottom) * 0.5f), 15.0f, 15.0f), brAccentSolid.Get(), 1.5f);

        DrawSkipGlyph(hoverHit_ == HitId::PrevBtn ? brText.Get() : brSub.Get(), (rcPrev_.left + rcPrev_.right) * 0.5f, (rcPrev_.top + rcPrev_.bottom) * 0.5f, false);
        DrawSkipGlyph(hoverHit_ == HitId::NextBtn ? brText.Get() : brSub.Get(), (rcNext_.left + rcNext_.right) * 0.5f, (rcNext_.top + rcNext_.bottom) * 0.5f, true);

        {
            float cx = (rcPlay_.left + rcPlay_.right) * 0.5f;
            float cy = (rcPlay_.top + rcPlay_.bottom) * 0.5f;
            float r = (hoverHit_ == HitId::PlayBtn) ? 21.5f : 20.0f;
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), accent);
            if (kbFocusHit_ == HitId::PlayBtn) {
                rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r + 2.5f, r + 2.5f), brText.Get(), 1.5f);
            }
            if (engine_.GetState() == PlayState::Playing) {
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f, cy - 6.5f, cx - 1.5f, cy + 6.5f), 1.5f, 1.5f), brOnAccent.Get());
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 1.5f, cy - 6.5f, cx + 5.5f, cy + 6.5f), 1.5f, 1.5f), brOnAccent.Get());
            } else {
                DrawPlayGlyph(brOnAccent.Get(), cx + 1.0f, cy, 11.5f);
            }
        }

        if (hoverHit_ == HitId::MuteBtn) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcMute_, 6.0f, 6.0f), brHover.Get());
        }
        if (kbFocusHit_ == HitId::MuteBtn) {
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rcMute_, 6.0f, 6.0f), brAccentSolid.Get(), 1.5f);
        }
        DrawSpeakerGlyph(muted_ ? brDanger.Get() : (hoverHit_ == HitId::MuteBtn ? brText.Get() : brSub.Get()),
                         (rcMute_.left + rcMute_.right) * 0.5f, (rcMute_.top + rcMute_.bottom) * 0.5f, muted_, volume_);

        {
            float effVol = muted_ ? 0.0f : volume_;
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcVolTrack_, 2.0f, 2.0f), brHover.Get());
            float vx = rcVolTrack_.left + (rcVolTrack_.right - rcVolTrack_.left) * effVol;
            if (vx > rcVolTrack_.left + 1.0f) {
                rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rcVolTrack_.left, rcVolTrack_.top, vx, rcVolTrack_.bottom), 2.0f, 2.0f), accent);
            }
            if (hoverHit_ == HitId::VolBar || draggingVol_) {
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(vx, (rcVolTrack_.top + rcVolTrack_.bottom) * 0.5f), 5.0f, 5.0f), brAccentSolid.Get());
            }
        }

        // 7. Playlist Drawer
        if (showPlaylist_ && clientH_ > kCompactHeight + 20.0f) {
            rt_->FillRectangle(rcDrawer_, brSurfAlt.Get());
            rt_->DrawLine(D2D1::Point2F(0.0f, kCompactHeight), D2D1::Point2F(clientW_, kCompactHeight), brBorder.Get(), 1.0f);

            wchar_t hdr[64];
            swprintf_s(hdr, L"播放列表 · %zu", playlist_.size());
            rt_->DrawTextW(hdr, static_cast<UINT32>(wcslen(hdr)), fmtSub_.Get(),
                           D2D1::RectF(16.0f, kCompactHeight + 6.0f, rcDrawerOpenBtn_.left - 8.0f, kCompactHeight + 30.0f), brSub.Get());

            rt_->FillRoundedRectangle(D2D1::RoundedRect(rcDrawerOpenBtn_, 5.0f, 5.0f),
                                      hoverHit_ == HitId::PlaylistHeaderOpen ? brHover.Get() : brSurf.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rcDrawerOpenBtn_, 5.0f, 5.0f), brBorder.Get(), 1.0f);
            rt_->DrawTextW(L"+ 打开", 4, fmtBadge_.Get(), rcDrawerOpenBtn_, brText.Get());

            rt_->PushAxisAlignedClip(rcDrawerList_, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (!playlist_.empty()) {
                int firstVis = std::max(0, static_cast<int>(std::floor(playlistScroll_ / kPlaylistRowH)));
                float viewH = rcDrawerList_.bottom - rcDrawerList_.top;
                int lastVis = std::min(static_cast<int>(playlist_.size()) - 1,
                                       static_cast<int>(std::ceil((playlistScroll_ + viewH) / kPlaylistRowH)));

                for (int i = firstVis; i <= lastVis; ++i) {
                    float y0 = rcDrawerList_.top + i * kPlaylistRowH - playlistScroll_;
                    D2D1_RECT_F row = D2D1::RectF(rcDrawerList_.left, y0 + 1.0f, rcDrawerList_.right - 6.0f, y0 + kPlaylistRowH - 1.0f);
                    bool isCur = (i == currentIndex_);
                    bool isHov = (hoverHit_ == HitId::PlaylistItem && hoverPlaylistIdx_ == i);
                    if (isCur) {
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(row, 6.0f, 6.0f), brSurf.Get());
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(row.left, row.top + 5.0f, row.left + 3.0f, row.bottom - 5.0f), 1.5f, 1.5f), brAccentSolid.Get());
                    } else if (isHov) {
                        rt_->FillRoundedRectangle(D2D1::RoundedRect(row, 6.0f, 6.0f), brHover.Get());
                    }

                    wchar_t numBuf[16];
                    swprintf_s(numBuf, L"%02d", i + 1);
                    rt_->DrawTextW(numBuf, static_cast<UINT32>(wcslen(numBuf)), fmtSmall_.Get(),
                                   D2D1::RectF(row.left + 8.0f, row.top, row.left + 30.0f, row.bottom),
                                   isCur ? brAccentSolid.Get() : brDim.Get());

                    std::wstring disp = StripExt(GetFileNameOnly(playlist_[i]));
                    rt_->DrawTextW(disp.c_str(), static_cast<UINT32>(disp.size()), fmtSub_.Get(),
                                   D2D1::RectF(row.left + 32.0f, row.top, row.right - 8.0f, row.bottom),
                                   isCur ? brText.Get() : brSub.Get());
                }

                float maxScroll = MaxPlaylistScroll();
                if (maxScroll > 1.0f) {
                    float totalH = static_cast<float>(playlist_.size()) * kPlaylistRowH;
                    float thumbH = std::max(24.0f, viewH * (viewH / totalH));
                    float thumbY = rcDrawerList_.top + (playlistScroll_ / maxScroll) * (viewH - thumbH);
                    rt_->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(rcDrawerList_.right - 4.0f, thumbY, rcDrawerList_.right, thumbY + thumbH), 2.0f, 2.0f),
                        brBorder.Get());
                }
            }
            rt_->PopAxisAlignedClip();
        }

        // 8. On-Demand Info Popover (triggered only via Info icon or 'I' key)
        if (showInfo_) {
            ComPtr<ID2D1SolidColorBrush> brDimBg;
            rt_->CreateSolidColorBrush(D2D1::ColorF(pal.overlayBg, 0.95f), &brDimBg);
            D2D1_RECT_F ov = D2D1::RectF(10.0f, 10.0f, clientW_ - 10.0f, clientH_ - 10.0f);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(ov, 10.0f, 10.0f), brDimBg.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(ov, 10.0f, 10.0f), brAccentSolid.Get(), 1.0f);

            std::wstring info;
            if (!currentInfo_.filePath.empty()) {
                wchar_t buf[512];
                swprintf_s(buf,
                           L"%s\n%s · %u Hz · %uch · %u kbps · %s · %s\n\n"
                           L"Space 播放/暂停   ←/→ ±5s   P/N 切歌   ↑/↓ 音量\n"
                           L"[ / ] 倍速   R 循环   L 列表   D 主题   A 默认关联   Esc 退出",
                           currentInfo_.filePath.c_str(),
                           currentInfo_.codecName.c_str(), currentInfo_.sampleRate, currentInfo_.channels,
                           currentInfo_.bitrateBps / 1000,
                           FormatTime(currentInfo_.durationSec).c_str(),
                           FormatFileSize(currentInfo_.fileSize).c_str());
                info = buf;
            } else {
                info = L"Space 播放/暂停   O 打开   ←/→ ±5s   P/N 切歌\n"
                       L"↑/↓ 音量   M 静音   [ / ] 倍速   R 循环\n"
                       L"L 列表   D 深/浅色   T 置顶   A 默认关联   Esc 退出";
            }

            ComPtr<IDWriteTextFormat> fmtInfo;
            if (SUCCEEDED(dwriteFactory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_REGULAR,
                                                           DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"zh-CN", &fmtInfo))) {
                fmtInfo->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                rt_->DrawTextW(info.c_str(), static_cast<UINT32>(info.size()), fmtInfo.Get(),
                               D2D1::RectF(ov.left + 14.0f, ov.top + 14.0f, ov.right - 14.0f, ov.bottom - 14.0f), brText.Get());
            }
        }

        // 9. Transient Toast Pill
        ULONGLONG now = GetTickCount64();
        if (!toastText_.empty() && now < toastUntil_) {
            float alpha = (toastUntil_ - now < 220) ? static_cast<float>(toastUntil_ - now) / 220.0f : 1.0f;
            ComPtr<ID2D1SolidColorBrush> brToastBg, brToastTxt;
            rt_->CreateSolidColorBrush(D2D1::ColorF(pal.surface, 0.94f * alpha), &brToastBg);
            rt_->CreateSolidColorBrush(D2D1::ColorF(pal.accentSolid, alpha), &brToastTxt);
            float tw = std::min(clientW_ - 40.0f, std::max(72.0f, static_cast<float>(toastText_.size()) * 11.5f + 24.0f));
            D2D1_RECT_F tr = D2D1::RectF((clientW_ - tw) * 0.5f, 82.0f, (clientW_ + tw) * 0.5f, 108.0f);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(tr, 13.0f, 13.0f), brToastBg.Get());
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(tr, 13.0f, 13.0f), brToastTxt.Get(), 1.0f);
            rt_->DrawTextW(toastText_.c_str(), static_cast<UINT32>(toastText_.size()), fmtBtn_.Get(), tr, brToastTxt.Get());
        }

        HRESULT hr = rt_->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            rt_.Reset();
            coverBitmap_.Reset();
        }
    }

    void UpdateSeekFromMouse(float x) {
        double dur = engine_.GetDurationSec();
        if (dur <= 0.001) return;
        float frac = std::clamp((x - rcSeekTrack_.left) / std::max(1.0f, rcSeekTrack_.right - rcSeekTrack_.left), 0.0f, 1.0f);
        dragSeekSec_ = frac * dur;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void UpdateVolFromMouse(float x) {
        float frac = std::clamp((x - rcVolTrack_.left) / std::max(1.0f, rcVolTrack_.right - rcVolTrack_.left), 0.0f, 1.0f);
        volume_ = frac;
        if (muted_ && volume_ > 0.0f) {
            muted_ = false;
            engine_.SetMuted(false);
        }
        engine_.SetVolume(volume_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void StepKeyboardFocus(int dir) {
        static const HitId kTabOrder[] = {
            HitId::OpenPrimaryBtn, HitId::PlayBtn, HitId::PrevBtn, HitId::NextBtn,
            HitId::LoopBtn, HitId::SpeedBtn, HitId::MuteBtn,
            HitId::ThemeBtn, HitId::PlaylistBtn, HitId::InfoBtn, HitId::MenuBtn
        };
        std::vector<HitId> visible;
        for (HitId id : kTabOrder) {
            if (id == HitId::OpenPrimaryBtn && !currentInfo_.filePath.empty()) continue;
            visible.push_back(id);
        }
        if (visible.empty()) return;
        int cur = -1;
        for (int i = 0; i < static_cast<int>(visible.size()); ++i) {
            if (visible[i] == kbFocusHit_) {
                cur = i;
                break;
            }
        }
        int next = (cur < 0) ? (dir > 0 ? 0 : static_cast<int>(visible.size()) - 1)
                             : (cur + dir + static_cast<int>(visible.size())) % static_cast<int>(visible.size());
        kbFocusHit_ = visible[next];
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        PlayerApp* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<PlayerApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<PlayerApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) return self->WndProc(hwnd, msg, wp, lp);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_GETOBJECT: {
                if (static_cast<LONG>(lp) == OBJID_CLIENT) {
                    if (!acc_) acc_ = new PlayerAccessible(this);
                    return LresultFromObject(IID_IAccessible, wp, static_cast<IAccessible*>(acc_));
                }
                break;
            }

            case WM_SIZE: {
                UINT w = LOWORD(lp);
                UINT h = HIWORD(lp);
                if (w > 0 && h > 0) {
                    clientW_ = PxToDip(static_cast<int>(w));
                    clientH_ = PxToDip(static_cast<int>(h));
                    if (rt_) rt_->Resize(D2D1::SizeU(w, h));
                    playlistScroll_ = std::clamp(playlistScroll_, 0.0f, MaxPlaylistScroll());
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
                RECT wr{0, 0, DipToPx(kMinWidth), DipToPx(showPlaylist_ ? 336.0f : kCompactHeight)};
                DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
                DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
                UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
                AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, dpi);
                mmi->ptMinTrackSize.x = wr.right - wr.left;
                mmi->ptMinTrackSize.y = wr.bottom - wr.top;
                if (!showPlaylist_) {
                    mmi->ptMaxTrackSize.y = wr.bottom - wr.top;
                }
                return 0;
            }

            case WM_DPICHANGED: {
                dpiScale_ = static_cast<float>(HIWORD(wp)) / 96.0f;
                const RECT* suggested = reinterpret_cast<const RECT*>(lp);
                if (rt_) rt_->SetDpi(96.0f * dpiScale_, 96.0f * dpiScale_);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                BeginPaint(hwnd, &ps);
                Render();
                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_TIMER: {
                if (wp == kTimerUiTick) {
                    bool needRedraw = (engine_.GetState() == PlayState::Playing) ||
                                      (GetTickCount64() < toastUntil_ + 50);
                    if (!needRedraw) {
                        for (float v : spectrum_) {
                            if (v > 0.005f) {
                                needRedraw = true;
                                break;
                            }
                        }
                    }
                    if (needRedraw) InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }

            case WM_APP_TRACK_ENDED:
                PlayNext(false);
                return 0;

            case WM_MOUSEMOVE: {
                if (!mouseInside_) {
                    mouseInside_ = true;
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                }
                mouseX_ = PxToDip(GET_X_LPARAM(lp));
                mouseY_ = PxToDip(GET_Y_LPARAM(lp));

                if (draggingSeek_) {
                    UpdateSeekFromMouse(mouseX_);
                    return 0;
                }
                if (draggingVol_) {
                    UpdateVolFromMouse(mouseX_);
                    return 0;
                }

                int plIdx = -1;
                HitId hit = HitTest(mouseX_, mouseY_, plIdx);
                if (hit != hoverHit_ || plIdx != hoverPlaylistIdx_ || hit == HitId::SeekBar) {
                    hoverHit_ = hit;
                    hoverPlaylistIdx_ = plIdx;
                    UpdateHoverTooltip(hit, plIdx);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                SetCursor(LoadCursorW(nullptr, hit != HitId::None ? IDC_HAND : IDC_ARROW));
                return 0;
            }

            case WM_MOUSELEAVE: {
                mouseInside_ = false;
                hoverHit_ = HitId::None;
                hoverPlaylistIdx_ = -1;
                UpdateHoverTooltip(HitId::None, -1);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case WM_LBUTTONDOWN: {
                kbFocusHit_ = HitId::None;
                float x = PxToDip(GET_X_LPARAM(lp));
                float y = PxToDip(GET_Y_LPARAM(lp));
                int plIdx = -1;
                HitId hit = HitTest(x, y, plIdx);

                switch (hit) {
                    case HitId::InfoDismiss:
                        showInfo_ = false;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        break;
                    case HitId::ThemeBtn:
                    case HitId::PlaylistBtn:
                    case HitId::InfoBtn:
                    case HitId::OpenPrimaryBtn:
                    case HitId::LoopBtn:
                    case HitId::SpeedBtn:
                    case HitId::PrevBtn:
                    case HitId::PlayBtn:
                    case HitId::NextBtn:
                    case HitId::MuteBtn:
                        InvokeControl(hit);
                        break;
                    case HitId::MenuBtn: {
                        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                        ClientToScreen(hwnd, &pt);
                        ShowContextMenu(pt.x, pt.y);
                        break;
                    }
                    case HitId::SeekBar:
                        if (engine_.GetDurationSec() > 0.001) {
                            draggingSeek_ = true;
                            SetCapture(hwnd);
                            UpdateSeekFromMouse(x);
                        }
                        break;
                    case HitId::TimeRight:
                        showRemaining_ = !showRemaining_;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        break;
                    case HitId::VolBar:
                        draggingVol_ = true;
                        SetCapture(hwnd);
                        UpdateVolFromMouse(x);
                        break;
                    case HitId::CoverArea:
                        if (currentInfo_.filePath.empty()) ShowOpenFileDialog();
                        else {
                            showInfo_ = !showInfo_;
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        break;
                    case HitId::PlaylistHeaderOpen:
                        ShowOpenFileDialog();
                        break;
                    case HitId::PlaylistItem:
                        if (plIdx >= 0) PlayTrackAt(plIdx, true);
                        break;
                    default:
                        break;
                }
                return 0;
            }

            case WM_LBUTTONUP: {
                if (draggingSeek_) {
                    draggingSeek_ = false;
                    ReleaseCapture();
                    engine_.Seek(dragSeekSec_);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                if (draggingVol_) {
                    draggingVol_ = false;
                    ReleaseCapture();
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }

            case WM_RBUTTONUP: {
                float x = PxToDip(GET_X_LPARAM(lp));
                float y = PxToDip(GET_Y_LPARAM(lp));
                int plIdx = -1;
                if (HitTest(x, y, plIdx) == HitId::SpeedBtn) {
                    SetSpeedPreset(1.0f);
                    return 0;
                }
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ClientToScreen(hwnd, &pt);
                ShowContextMenu(pt.x, pt.y);
                return 0;
            }

            case WM_MOUSEWHEEL: {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                float x = PxToDip(pt.x);
                float y = PxToDip(pt.y);

                if (showPlaylist_ && PointInRect(x, y, rcDrawerList_)) {
                    playlistScroll_ -= static_cast<float>(delta) * 0.45f;
                    playlistScroll_ = std::clamp(playlistScroll_, 0.0f, MaxPlaylistScroll());
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    AdjustVolume(delta > 0 ? 0.05f : -0.05f);
                }
                return 0;
            }

            case WM_DROPFILES: {
                HDROP hDrop = reinterpret_cast<HDROP>(wp);
                UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
                std::vector<std::wstring> paths;
                for (UINT i = 0; i < count; ++i) {
                    UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring p(len, L'\0');
                        DragQueryFileW(hDrop, i, p.data(), len + 1);
                        paths.push_back(std::move(p));
                    }
                }
                DragFinish(hDrop);
                if (!paths.empty()) OpenPaths(paths, true);
                return 0;
            }

            case WM_COPYDATA: {
                auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
                if (cds && cds->dwData == kCopyDataOpenFiles && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
                    const wchar_t* data = static_cast<const wchar_t*>(cds->lpData);
                    size_t totalChars = cds->cbData / sizeof(wchar_t);
                    std::vector<std::wstring> paths;
                    size_t i = 0;
                    while (i < totalChars && data[i] != L'\0') {
                        std::wstring s(data + i);
                        i += s.size() + 1;
                        if (!s.empty()) paths.push_back(std::move(s));
                    }
                    if (!paths.empty()) OpenPaths(paths, true);
                    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    return TRUE;
                }
                return FALSE;
            }

            case WM_APPCOMMAND: {
                int cmd = GET_APPCOMMAND_LPARAM(lp);
                switch (cmd) {
                    case APPCOMMAND_MEDIA_PLAY_PAUSE: engine_.TogglePlayPause(); UpdateWindowTitle(); return TRUE;
                    case APPCOMMAND_MEDIA_PLAY: engine_.Play(); UpdateWindowTitle(); return TRUE;
                    case APPCOMMAND_MEDIA_PAUSE: engine_.Pause(); UpdateWindowTitle(); return TRUE;
                    case APPCOMMAND_MEDIA_NEXTTRACK: PlayNext(true); return TRUE;
                    case APPCOMMAND_MEDIA_PREVIOUSTRACK: PlayPrev(); return TRUE;
                    case APPCOMMAND_MEDIA_STOP: engine_.Pause(); engine_.Seek(0.0); UpdateWindowTitle(); return TRUE;
                    default: break;
                }
                break;
            }

            case WM_KEYDOWN: {
                bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                switch (wp) {
                    case VK_TAB:
                        StepKeyboardFocus(shift ? -1 : 1);
                        return 0;
                    case VK_RETURN:
                        if (kbFocusHit_ != HitId::None) {
                            InvokeControl(kbFocusHit_);
                            return 0;
                        }
                        break;
                    case VK_SPACE:
                    case 'K':
                        if (kbFocusHit_ != HitId::None && wp == VK_SPACE) {
                            InvokeControl(kbFocusHit_);
                        } else if (currentInfo_.filePath.empty()) {
                            ShowOpenFileDialog();
                        } else {
                            engine_.TogglePlayPause();
                            UpdateWindowTitle();
                            InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        return 0;
                    case VK_LEFT:
                        if (ctrl) PlayPrev();
                        else engine_.SeekRelative(shift ? -15.0 : -5.0);
                        return 0;
                    case VK_RIGHT:
                        if (ctrl) PlayNext(true);
                        else engine_.SeekRelative(shift ? 15.0 : 5.0);
                        return 0;
                    case VK_UP:
                        AdjustVolume(0.05f);
                        return 0;
                    case VK_DOWN:
                        AdjustVolume(-0.05f);
                        return 0;
                    case 'M': ToggleMute(); return 0;
                    case 'P':
                    case VK_PRIOR: PlayPrev(); return 0;
                    case 'N':
                    case VK_NEXT: PlayNext(true); return 0;
                    case VK_OEM_4: StepSpeed(-1); return 0;
                    case VK_OEM_6: StepSpeed(1); return 0;
                    case VK_OEM_5: SetSpeedPreset(1.0f); return 0;
                    case 'R': CycleLoopMode(); return 0;
                    case 'L': TogglePlaylistDrawer(); return 0;
                    case 'D': ToggleTheme(); return 0;
                    case 'T': SetAlwaysOnTop(!alwaysOnTop_); return 0;
                    case 'O': ShowOpenFileDialog(); return 0;
                    case 'F': OpenContainingFolder(); return 0;
                    case 'I': showInfo_ = !showInfo_; InvalidateRect(hwnd, nullptr, FALSE); return 0;
                    case 'A': PromptRegisterDefaultAudio(); return 0;
                    case 'C':
                        if (ctrl && !currentInfo_.filePath.empty()) {
                            CopyTextToClipboard(hwnd, currentInfo_.filePath);
                            ShowToast(L"已复制");
                        }
                        return 0;
                    case VK_DELETE:
                        DeleteCurrentToRecycleBin();
                        return 0;
                    case VK_ESCAPE:
                        if (showInfo_) {
                            showInfo_ = false;
                            InvalidateRect(hwnd, nullptr, FALSE);
                        } else {
                            PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        }
                        return 0;
                    default:
                        if (wp >= '0' && wp <= '9') {
                            double dur = engine_.GetDurationSec();
                            if (dur > 0.0) {
                                engine_.Seek(dur * (static_cast<int>(wp - '0') * 0.1));
                            }
                            return 0;
                        }
                        break;
                }
                break;
            }

            case WM_CLOSE:
                SaveConfig();
                DestroyWindow(hwnd);
                return 0;

            case WM_DESTROY:
                KillTimer(hwnd, kTimerUiTick);
                if (acc_) {
                    acc_->Detach();
                    acc_->Release();
                    acc_ = nullptr;
                }
                engine_.Shutdown();
                coverBitmap_.Reset();
                rt_.Reset();
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

// PlayerAccessible method implementations
HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accParent(IDispatch** ppdispParent) {
    if (!ppdispParent) return E_POINTER;
    *ppdispParent = nullptr;
    if (!app_ || !app_->GetHwnd()) return S_FALSE;
    return AccessibleObjectFromWindow(app_->GetHwnd(), OBJID_WINDOW, IID_IDispatch, reinterpret_cast<void**>(ppdispParent));
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accChildCount(long* pcountChildren) {
    if (!pcountChildren) return E_POINTER;
    *pcountChildren = app_ ? app_->GetAccChildCount() : 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accName(VARIANT varChild, BSTR* pszName) {
    if (!pszName) return E_POINTER;
    *pszName = nullptr;
    if (!app_) return E_FAIL;
    if (varChild.vt != VT_I4) return E_INVALIDARG;
    if (varChild.lVal == CHILDID_SELF) {
        *pszName = SysAllocString(kAppName);
        return S_OK;
    }
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    std::wstring name = app_->GetControlAccName(kAccControls[idx]);
    *pszName = SysAllocString(name.c_str());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accValue(VARIANT varChild, BSTR* pszValue) {
    if (!pszValue) return E_POINTER;
    *pszValue = nullptr;
    if (!app_ || varChild.vt != VT_I4 || varChild.lVal <= 0) return S_FALSE;
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    std::wstring val = app_->GetControlAccValue(kAccControls[idx]);
    if (val.empty()) return S_FALSE;
    *pszValue = SysAllocString(val.c_str());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accRole(VARIANT varChild, VARIANT* pvarRole) {
    if (!pvarRole) return E_POINTER;
    pvarRole->vt = VT_I4;
    if (varChild.vt != VT_I4) return E_INVALIDARG;
    if (varChild.lVal == CHILDID_SELF) {
        pvarRole->lVal = ROLE_SYSTEM_CLIENT;
        return S_OK;
    }
    int idx = varChild.lVal - 1;
    if (!app_ || idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    HitId id = kAccControls[idx];
    pvarRole->lVal = (id == HitId::SeekBar || id == HitId::VolBar) ? ROLE_SYSTEM_SLIDER : ROLE_SYSTEM_PUSHBUTTON;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accState(VARIANT varChild, VARIANT* pvarState) {
    if (!pvarState) return E_POINTER;
    pvarState->vt = VT_I4;
    if (!app_ || varChild.vt != VT_I4) {
        pvarState->lVal = STATE_SYSTEM_UNAVAILABLE;
        return S_OK;
    }
    if (varChild.lVal == CHILDID_SELF) {
        pvarState->lVal = STATE_SYSTEM_FOCUSABLE;
        return S_OK;
    }
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    HitId id = kAccControls[idx];
    RECT r{};
    if (!app_->GetControlScreenRect(id, r)) {
        pvarState->lVal = STATE_SYSTEM_INVISIBLE;
        return S_OK;
    }
    long st = STATE_SYSTEM_FOCUSABLE;
    if (app_->GetKeyboardFocusControl() == id) st |= STATE_SYSTEM_FOCUSED;
    pvarState->lVal = st;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accKeyboardShortcut(VARIANT varChild, BSTR* pszShortcut) {
    if (!pszShortcut) return E_POINTER;
    *pszShortcut = nullptr;
    if (!app_ || varChild.vt != VT_I4 || varChild.lVal <= 0) return S_FALSE;
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    std::wstring sc = app_->GetControlAccShortcut(kAccControls[idx]);
    if (sc.empty()) return S_FALSE;
    *pszShortcut = SysAllocString(sc.c_str());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accFocus(VARIANT* pvarChild) {
    if (!pvarChild) return E_POINTER;
    pvarChild->vt = VT_I4;
    pvarChild->lVal = CHILDID_SELF;
    if (!app_) return S_OK;
    HitId foc = app_->GetKeyboardFocusControl();
    for (int i = 0; i < app_->GetAccChildCount(); ++i) {
        if (kAccControls[i] == foc) {
            pvarChild->lVal = i + 1;
            break;
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::get_accDefaultAction(VARIANT varChild, BSTR* pszDefaultAction) {
    if (!pszDefaultAction) return E_POINTER;
    *pszDefaultAction = nullptr;
    if (varChild.vt != VT_I4 || varChild.lVal <= 0) return S_FALSE;
    *pszDefaultAction = SysAllocString(L"激活");
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::accLocation(long* pxLeft, long* pyTop, long* pcxWidth, long* pcyHeight, VARIANT varChild) {
    if (!pxLeft || !pyTop || !pcxWidth || !pcyHeight) return E_POINTER;
    if (!app_ || !app_->GetHwnd() || varChild.vt != VT_I4) return E_INVALIDARG;
    RECT r{};
    if (varChild.lVal == CHILDID_SELF) {
        GetClientRect(app_->GetHwnd(), &r);
        POINT tl{r.left, r.top}, br{r.right, r.bottom};
        ClientToScreen(app_->GetHwnd(), &tl);
        ClientToScreen(app_->GetHwnd(), &br);
        *pxLeft = tl.x;
        *pyTop = tl.y;
        *pcxWidth = br.x - tl.x;
        *pcyHeight = br.y - tl.y;
        return S_OK;
    }
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    if (!app_->GetControlScreenRect(kAccControls[idx], r)) return S_FALSE;
    *pxLeft = r.left;
    *pyTop = r.top;
    *pcxWidth = r.right - r.left;
    *pcyHeight = r.bottom - r.top;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::accHitTest(long xLeft, long yTop, VARIANT* pvarChild) {
    if (!pvarChild) return E_POINTER;
    pvarChild->vt = VT_I4;
    pvarChild->lVal = CHILDID_SELF;
    if (!app_) return S_OK;
    HitId hit = app_->HitTestScreenPoint(xLeft, yTop);
    for (int i = 0; i < app_->GetAccChildCount(); ++i) {
        if (kAccControls[i] == hit) {
            pvarChild->lVal = i + 1;
            break;
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE PlayerAccessible::accDoDefaultAction(VARIANT varChild) {
    if (!app_ || varChild.vt != VT_I4 || varChild.lVal <= 0) return E_INVALIDARG;
    int idx = varChild.lVal - 1;
    if (idx < 0 || idx >= app_->GetAccChildCount()) return E_INVALIDARG;
    app_->InvokeControl(kAccControls[idx]);
    return S_OK;
}

bool ForwardToExistingInstance(const std::vector<std::wstring>& paths) {
    HWND existing = FindWindowW(kWndClass, nullptr);
    if (!existing) return false;

    std::vector<wchar_t> payload;
    for (const auto& p : paths) {
        payload.insert(payload.end(), p.begin(), p.end());
        payload.push_back(L'\0');
    }
    payload.push_back(L'\0');

    COPYDATASTRUCT cds{};
    cds.dwData = kCopyDataOpenFiles;
    cds.cbData = static_cast<DWORD>(payload.size() * sizeof(wchar_t));
    cds.lpData = payload.data();
    SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> paths;
    bool smokeTest = false;
    bool allowNewWindow = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--smoke-test") {
                smokeTest = true;
            } else if (arg == L"--new-window") {
                allowNewWindow = true;
            } else if (!arg.empty()) {
                paths.push_back(arg);
            }
        }
        LocalFree(argv);
    }

    HANDLE hMutex = nullptr;
    if (!smokeTest && !allowNewWindow) {
        hMutex = CreateMutexW(nullptr, FALSE, kMutexName);
        if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            if (ForwardToExistingInstance(paths)) {
                CloseHandle(hMutex);
                return 0;
            }
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int rc = 0;
    {
        PlayerApp app;
        if (app.Init(hInst, paths, smokeTest)) {
            rc = app.Run();
        } else {
            rc = 1;
        }
    }

    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return rc;
}
