#include "app/settings_dialog.h"
#include "common/gdi_utils.h"
#include "features/ocr_engine.h"
#include "resources/resource.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace qs {

namespace {

constexpr wchar_t kSettingsWndClass[] = L"QuickSnipSettingsDialog";
constexpr UINT WM_SETTINGS_OCR_LANGS = WM_APP + 2;

std::mutex g_ocrLangCacheMtx;
std::vector<OcrLanguageInfo> g_ocrLangCache;
bool g_ocrLangCached = false;

enum CtrlId : int {
    IDC_HOTKEY_EDIT = 101,
    IDC_HOTKEY_RESET = 102,
    IDC_AUTOSTART_CHECK = 103,
    IDC_SAVEDIR_EDIT = 104,
    IDC_SAVEDIR_BROWSE = 105,
    IDC_FORMAT_COMBO = 106,
    IDC_OCR_LANG_COMBO = 107,
    IDC_ACCENT_COMBO = 108,
    IDC_BTN_SAVE = IDOK,
    IDC_BTN_CANCEL = IDCANCEL
};

struct AccentChoice {
    const wchar_t* label;
    ColorRGBA color;
};

constexpr AccentChoice kAccentChoices[] = {
    {L"微信绿(#07C160)", ColorRGBA{7, 193, 96, 255}},
    {L"经典蓝(#1A73E8)", ColorRGBA{26, 115, 232, 255}},
    {L"珊瑚红(#EA4335)", ColorRGBA{234, 67, 53, 255}}
};

struct SettingsDialogState {
    AppSettings working;
    bool accepted = false;
    bool closed = false;
    float dpiScale = 1.0f;
    HFONT uiFont = nullptr;
    HBRUSH bgBrush = nullptr;

    HWND hwnd = nullptr;
    HWND hotkeyEdit = nullptr;
    HWND autoStartCheck = nullptr;
    HWND saveDirEdit = nullptr;
    HWND formatCombo = nullptr;
    HWND ocrLangCombo = nullptr;
    HWND accentCombo = nullptr;

    std::vector<std::wstring> ocrTags;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
};

void populateOcrLanguageCombo(SettingsDialogState& state, const std::vector<OcrLanguageInfo>& langs, const std::wstring& preferredTag) {
    if (!state.ocrLangCombo) return;
    SendMessageW(state.ocrLangCombo, CB_RESETCONTENT, 0, 0);
    state.ocrTags.clear();

    std::vector<OcrLanguageInfo> items = langs;
    if (items.empty()) {
        items.push_back(OcrLanguageInfo{L"zh-Hans-CN", L"中文(简体，中国)"});
        items.push_back(OcrLanguageInfo{L"en-US", L"English (United States)"});
    }

    int selectedLang = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        const std::wstring itemText = items[i].displayName.empty()
            ? items[i].tag
            : (items[i].displayName + L" (" + items[i].tag + L")");
        SendMessageW(state.ocrLangCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(itemText.c_str()));
        state.ocrTags.push_back(items[i].tag);
        if (_wcsicmp(items[i].tag.c_str(), preferredTag.c_str()) == 0) {
            selectedLang = static_cast<int>(i);
        }
    }
    SendMessageW(state.ocrLangCombo, CB_SETCURSEL, static_cast<WPARAM>(selectedLang), 0);
}

int scalePx(int px, float scale) {
    return static_cast<int>(px * scale + 0.5f);
}

bool isModifierKey(WPARAM vk) {
    switch (vk) {
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_LWIN:
        case VK_RWIN:
        case VK_CAPITAL:
        case VK_NUMLOCK:
        case VK_SCROLL:
            return true;
        default:
            return false;
    }
}

UINT currentModifiersFromKeyboard() {
    UINT mods = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) mods |= MOD_WIN;
    return mods;
}

bool isStandaloneHotkeyAllowed(WPARAM vk) {
    return (vk >= VK_F1 && vk <= VK_F24) || vk == VK_SNAPSHOT || vk == VK_PAUSE;
}

LRESULT CALLBACK hotkeyEditSubclassProc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp,
    UINT_PTR uIdSubclass,
    DWORD_PTR dwRefData) {
    auto* state = reinterpret_cast<SettingsDialogState*>(dwRefData);

    switch (msg) {
        case WM_GETDLGCODE: {
            if (lp) {
                const auto* pMsg = reinterpret_cast<const MSG*>(lp);
                if (pMsg->message == WM_KEYDOWN &&
                    (pMsg->wParam == VK_TAB || pMsg->wParam == VK_ESCAPE) &&
                    currentModifiersFromKeyboard() == 0) {
                    return DefSubclassProc(hwnd, msg, wp, lp);
                }
            }
            return DLGC_WANTALLKEYS;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            if (isModifierKey(wp)) {
                return 0;
            }
            const UINT mods = currentModifiersFromKeyboard();
            if (wp == VK_ESCAPE && mods == 0) {
                PostMessageW(GetParent(hwnd), WM_COMMAND, IDCANCEL, 0);
                return 0;
            }
            if (wp == VK_TAB && mods == 0) {
                return 0;
            }
            if (wp == VK_F12) {
                return 0;
            }
            if (mods == 0 && !isStandaloneHotkeyAllowed(wp)) {
                return 0;
            }
            if (state) {
                state->working.hotkeyModifiers = mods;
                state->working.hotkeyVk = static_cast<UINT>(wp);
                const std::wstring text = formatHotkey(mods, static_cast<UINT>(wp));
                SetWindowTextW(hwnd, text.c_str());
            }
            return 0;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_PASTE:
            return 0;

        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &hotkeyEditSubclassProc, uIdSubclass);
            break;

        default:
            break;
    }

    return DefSubclassProc(hwnd, msg, wp, lp);
}

std::wstring pickFolderDialog(HWND owner, const std::wstring& initialDir) {
    std::wstring chosen;
    IFileOpenDialog* pfd = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_IFileOpenDialog, reinterpret_cast<void**>(&pfd))) && pfd) {
        DWORD opts = 0;
        if (SUCCEEDED(pfd->GetOptions(&opts))) {
            pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        pfd->SetTitle(L"选择默认保存目录");

        if (!initialDir.empty()) {
            IShellItem* initItem = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
                pfd->SetFolder(initItem);
                initItem->Release();
            }
        }

        if (SUCCEEDED(pfd->Show(owner))) {
            IShellItem* result = nullptr;
            if (SUCCEEDED(pfd->GetResult(&result)) && result) {
                PWSTR path = nullptr;
                if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    chosen = path;
                    CoTaskMemFree(path);
                }
                result->Release();
            }
        }
        pfd->Release();
        return chosen;
    }

    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"选择默认保存目录";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t pathBuf[MAX_PATH] = {};
        if (SHGetPathFromIDListW(pidl, pathBuf)) {
            chosen = pathBuf;
        }
        CoTaskMemFree(pidl);
    }
    return chosen;
}

void createSettingsControls(HWND hwnd, SettingsDialogState& state) {
    const float s = state.dpiScale;
    const int dpi = static_cast<int>(96.0f * s + 0.5f);
    state.uiFont = CreateFontW(
        -MulDiv(9, dpi, 72),
        0,
        0,
        0,
        FW_NORMAL,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Microsoft YaHei UI");
    state.bgBrush = CreateSolidBrush(RGB(250, 250, 252));

    auto applyFont = [&](HWND ctrl) {
        if (ctrl && state.uiFont) {
            SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(state.uiFont), TRUE);
        }
    };

    auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h) {
        HWND lbl = CreateWindowExW(
            0,
            L"STATIC",
            text,
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE,
            scalePx(x, s),
            scalePx(y, s),
            scalePx(w, s),
            scalePx(h, s),
            hwnd,
            nullptr,
            nullptr,
            nullptr);
        applyFont(lbl);
        return lbl;
    };

    const int leftX = 22;
    const int labelW = 104;
    const int ctrlX = 132;
    const int ctrlW = 290;

    // Row 1: Hotkey
    makeLabel(L"截屏快捷键", leftX, 20, labelW, 26);
    const std::wstring hotkeyText = formatHotkey(state.working.hotkeyModifiers, state.working.hotkeyVk);
    state.hotkeyEdit = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        hotkeyText.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_CENTER,
        scalePx(ctrlX, s),
        scalePx(20, s),
        scalePx(190, s),
        scalePx(26, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HOTKEY_EDIT)),
        nullptr,
        nullptr);
    applyFont(state.hotkeyEdit);
    if (state.hotkeyEdit) {
        SetWindowSubclass(state.hotkeyEdit, &hotkeyEditSubclassProc, 1, reinterpret_cast<DWORD_PTR>(&state));
    }

    HWND resetHotkeyBtn = CreateWindowExW(
        0,
        L"BUTTON",
        L"恢复Alt+P",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        scalePx(ctrlX + 198, s),
        scalePx(20, s),
        scalePx(92, s),
        scalePx(26, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HOTKEY_RESET)),
        nullptr,
        nullptr);
    applyFont(resetHotkeyBtn);

    // Row 2: Auto-start
    state.autoStartCheck = CreateWindowExW(
        0,
        L"BUTTON",
        L"开机自动启动(后台静默运行)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        scalePx(ctrlX, s),
        scalePx(58, s),
        scalePx(ctrlW, s),
        scalePx(24, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_AUTOSTART_CHECK)),
        nullptr,
        nullptr);
    applyFont(state.autoStartCheck);
    SendMessageW(state.autoStartCheck, BM_SETCHECK, state.working.autoStart ? BST_CHECKED : BST_UNCHECKED, 0);

    // Row 3: Default Save Dir
    makeLabel(L"默认保存目录", leftX, 94, labelW, 26);
    state.saveDirEdit = CreateWindowExW(
        WS_EX_CLIENTEDGE,
        L"EDIT",
        state.working.lastSaveDir.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        scalePx(ctrlX, s),
        scalePx(94, s),
        scalePx(208, s),
        scalePx(26, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SAVEDIR_EDIT)),
        nullptr,
        nullptr);
    applyFont(state.saveDirEdit);

    HWND browseBtn = CreateWindowExW(
        0,
        L"BUTTON",
        L"浏览...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        scalePx(ctrlX + 216, s),
        scalePx(94, s),
        scalePx(74, s),
        scalePx(26, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SAVEDIR_BROWSE)),
        nullptr,
        nullptr);
    applyFont(browseBtn);

    // Row 4: Default Image Format
    makeLabel(L"默认图片格式", leftX, 132, labelW, 26);
    state.formatCombo = CreateWindowExW(
        0,
        L"COMBOBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        scalePx(ctrlX, s),
        scalePx(132, s),
        scalePx(140, s),
        scalePx(140, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_FORMAT_COMBO)),
        nullptr,
        nullptr);
    applyFont(state.formatCombo);
    SendMessageW(state.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"PNG"));
    SendMessageW(state.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"JPG"));
    SendMessageW(state.formatCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"BMP"));
    int fmtIdx = 0;
    if (_wcsicmp(state.working.defaultImageFormat.c_str(), L"jpg") == 0 ||
        _wcsicmp(state.working.defaultImageFormat.c_str(), L"jpeg") == 0) {
        fmtIdx = 1;
    } else if (_wcsicmp(state.working.defaultImageFormat.c_str(), L"bmp") == 0) {
        fmtIdx = 2;
    }
    SendMessageW(state.formatCombo, CB_SETCURSEL, fmtIdx, 0);

    // Row 5: OCR Language
    makeLabel(L"OCR识别语言", leftX, 170, labelW, 26);
    state.ocrLangCombo = CreateWindowExW(
        0,
        L"COMBOBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        scalePx(ctrlX, s),
        scalePx(170, s),
        scalePx(ctrlW, s),
        scalePx(180, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_OCR_LANG_COMBO)),
        nullptr,
        nullptr);
    applyFont(state.ocrLangCombo);

    std::vector<OcrLanguageInfo> cachedLangs;
    bool alreadyCached = false;
    {
        std::lock_guard<std::mutex> lock(g_ocrLangCacheMtx);
        alreadyCached = g_ocrLangCached;
        if (alreadyCached) {
            cachedLangs = g_ocrLangCache;
        }
    }

    if (alreadyCached) {
        populateOcrLanguageCombo(state, cachedLangs, state.working.ocrLanguageTag);
    } else {
        const std::wstring curTag = state.working.ocrLanguageTag.empty() ? L"zh-Hans-CN" : state.working.ocrLanguageTag;
        SendMessageW(state.ocrLangCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(curTag.c_str()));
        state.ocrTags.clear();
        state.ocrTags.push_back(curTag);
        SendMessageW(state.ocrLangCombo, CB_SETCURSEL, 0, 0);

        std::thread([hwnd, alive = state.alive]() {
            std::vector<OcrLanguageInfo> fetched = listAvailableOcrLanguages();
            {
                std::lock_guard<std::mutex> lock(g_ocrLangCacheMtx);
                g_ocrLangCache = std::move(fetched);
                g_ocrLangCached = true;
            }
            if (alive->load(std::memory_order_acquire)) {
                PostMessageW(hwnd, WM_SETTINGS_OCR_LANGS, 0, 0);
            }
        }).detach();
    }

    // Row 6: Accent Color
    makeLabel(L"选区强调色", leftX, 208, labelW, 26);
    state.accentCombo = CreateWindowExW(
        0,
        L"COMBOBOX",
        nullptr,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        scalePx(ctrlX, s),
        scalePx(208, s),
        scalePx(180, s),
        scalePx(140, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_ACCENT_COMBO)),
        nullptr,
        nullptr);
    applyFont(state.accentCombo);

    int selectedAccent = 0;
    for (int i = 0; i < 3; ++i) {
        SendMessageW(state.accentCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(kAccentChoices[i].label));
        const ColorRGBA& c = kAccentChoices[i].color;
        if (c.r == state.working.accentColor.r &&
            c.g == state.working.accentColor.g &&
            c.b == state.working.accentColor.b) {
            selectedAccent = i;
        }
    }
    SendMessageW(state.accentCombo, CB_SETCURSEL, selectedAccent, 0);

    // Bottom buttons
    HWND saveBtn = CreateWindowExW(
        0,
        L"BUTTON",
        L"保存",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        scalePx(230, s),
        scalePx(258, s),
        scalePx(92, s),
        scalePx(30, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_SAVE)),
        nullptr,
        nullptr);
    applyFont(saveBtn);

    HWND cancelBtn = CreateWindowExW(
        0,
        L"BUTTON",
        L"取消",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        scalePx(330, s),
        scalePx(258, s),
        scalePx(92, s),
        scalePx(30, s),
        hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_CANCEL)),
        nullptr,
        nullptr);
    applyFont(cancelBtn);
}

void readControlsToSettings(SettingsDialogState& state) {
    state.working.autoStart = (SendMessageW(state.autoStartCheck, BM_GETCHECK, 0, 0) == BST_CHECKED);

    const int dirLen = GetWindowTextLengthW(state.saveDirEdit);
    if (dirLen > 0) {
        std::wstring dir(static_cast<size_t>(dirLen) + 1, L'\0');
        GetWindowTextW(state.saveDirEdit, dir.data(), dirLen + 1);
        dir.resize(static_cast<size_t>(dirLen));
        state.working.lastSaveDir = std::move(dir);
    } else {
        state.working.lastSaveDir.clear();
    }

    const int fmtSel = static_cast<int>(SendMessageW(state.formatCombo, CB_GETCURSEL, 0, 0));
    if (fmtSel == 1) state.working.defaultImageFormat = L"jpg";
    else if (fmtSel == 2) state.working.defaultImageFormat = L"bmp";
    else state.working.defaultImageFormat = L"png";

    const int ocrSel = static_cast<int>(SendMessageW(state.ocrLangCombo, CB_GETCURSEL, 0, 0));
    if (ocrSel >= 0 && static_cast<size_t>(ocrSel) < state.ocrTags.size()) {
        state.working.ocrLanguageTag = state.ocrTags[static_cast<size_t>(ocrSel)];
    }

    const int accSel = static_cast<int>(SendMessageW(state.accentCombo, CB_GETCURSEL, 0, 0));
    if (accSel >= 0 && accSel < 3) {
        state.working.accentColor = kAccentChoices[accSel].color;
    }
}

LRESULT CALLBACK settingsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto* state = static_cast<SettingsDialogState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        if (state) state->hwnd = hwnd;
        return TRUE;
    }

    auto* state = reinterpret_cast<SettingsDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!state) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
        case WM_CREATE:
            createSettingsControls(hwnd, *state);
            return 0;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(32, 33, 36));
            return reinterpret_cast<LRESULT>(state->bgBrush);
        }

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, state->bgBrush);
            return 1;
        }

        case WM_COMMAND: {
            const int id = LOWORD(wp);
            if (id == IDC_HOTKEY_RESET) {
                state->working.hotkeyModifiers = MOD_ALT;
                state->working.hotkeyVk = 'P';
                SetWindowTextW(state->hotkeyEdit, formatHotkey(MOD_ALT, 'P').c_str());
                return 0;
            }
            if (id == IDC_SAVEDIR_BROWSE) {
                wchar_t curBuf[MAX_PATH] = {};
                GetWindowTextW(state->saveDirEdit, curBuf, MAX_PATH);
                std::wstring picked = pickFolderDialog(hwnd, curBuf);
                if (!picked.empty()) {
                    SetWindowTextW(state->saveDirEdit, picked.c_str());
                }
                return 0;
            }
            if (id == IDC_BTN_SAVE) {
                readControlsToSettings(*state);
                state->accepted = true;
                state->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDC_BTN_CANCEL) {
                state->accepted = false;
                state->closed = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }

        case WM_SETTINGS_OCR_LANGS: {
            std::wstring preferred = state->working.ocrLanguageTag;
            const int curSel = static_cast<int>(SendMessageW(state->ocrLangCombo, CB_GETCURSEL, 0, 0));
            if (curSel >= 0 && static_cast<size_t>(curSel) < state->ocrTags.size()) {
                preferred = state->ocrTags[static_cast<size_t>(curSel)];
            }
            std::vector<OcrLanguageInfo> langs;
            {
                std::lock_guard<std::mutex> lock(g_ocrLangCacheMtx);
                langs = g_ocrLangCache;
            }
            populateOcrLanguageCombo(*state, langs, preferred);
            return 0;
        }

        case WM_CLOSE:
            state->accepted = false;
            state->closed = true;
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            state->alive->store(false, std::memory_order_release);
            if (state->uiFont) {
                DeleteObject(state->uiFont);
                state->uiFont = nullptr;
            }
            if (state->bgBrush) {
                DeleteObject(state->bgBrush);
                state->bgBrush = nullptr;
            }
            state->closed = true;
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

bool showSettingsDialog(HINSTANCE hInst, HWND ownerHwnd, AppSettings& inOutSettings) {
    HINSTANCE resInst = hInst ? hInst : GetModuleHandleW(nullptr);
    HICON smallIcon = static_cast<HICON>(LoadImageW(
        resInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    HICON bigIcon = static_cast<HICON>(LoadImageW(
        resInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &settingsWndProc;
        wc.hInstance = hInst;
        wc.hIcon = bigIcon;
        wc.hIconSm = smallIcon;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kSettingsWndClass;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            classRegistered = true;
        } else {
            return false;
        }
    }

    RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int centerX = (workArea.left + workArea.right) / 2;
    const int centerY = (workArea.top + workArea.bottom) / 2;

    SettingsDialogState state;
    state.working = inOutSettings;
    state.dpiScale = getDpiScaleForPoint(centerX, centerY);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME;
    RECT desiredRect{0, 0, scalePx(444, state.dpiScale), scalePx(308, state.dpiScale)};
    AdjustWindowRectEx(&desiredRect, style, FALSE, exStyle);

    const int winW = desiredRect.right - desiredRect.left;
    const int winH = desiredRect.bottom - desiredRect.top;
    const int winX = centerX - winW / 2;
    const int winY = centerY - winH / 2;

    const bool disableOwner = (ownerHwnd && IsWindow(ownerHwnd) && IsWindowVisible(ownerHwnd));
    if (disableOwner) {
        EnableWindow(ownerHwnd, FALSE);
    }

    HWND hwnd = CreateWindowExW(
        exStyle,
        kSettingsWndClass,
        L"快截设置",
        style,
        winX,
        winY,
        winW,
        winH,
        disableOwner ? ownerHwnd : nullptr,
        nullptr,
        hInst,
        &state);

    if (!hwnd) {
        if (disableOwner) EnableWindow(ownerHwnd, TRUE);
        return false;
    }

    if (smallIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    }
    if (bigIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);

    MSG msg{};
    BOOL gm = 1;
    while (!state.closed && (gm = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (gm <= 0 && IsWindow(hwnd)) {
        DestroyWindow(hwnd);
    }
    if (gm == 0) {
        PostQuitMessage(static_cast<int>(msg.wParam));
    }

    if (disableOwner) {
        EnableWindow(ownerHwnd, TRUE);
        SetForegroundWindow(ownerHwnd);
    }

    if (state.accepted) {
        inOutSettings = state.working;
        return true;
    }
    return false;
}

} // namespace qs
