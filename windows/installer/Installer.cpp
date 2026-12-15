#include "I18n.h"
#include "InstallerInternal.h"
#include "updater/Updater.h"
#include "WinFs.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <optional>
#include <thread>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
namespace i18n = tv::i18n;
using namespace installer;

constexpr wchar_t kClassName[] = L"NexoDesk.SetupWindow";
constexpr UINT kInstallDoneMsg = WM_APP + 1;
constexpr UINT_PTR kProgressTimerId = 1;

struct SharedProgress {
    volatile LONG phase; // 0 = NexoDesk, 1 = Downloading Tailscale, 2 = Installing Tailscale
    volatile LONG pct;   // 0..100
};

SharedProgress *gSharedProg = nullptr;
HANDLE gSharedProgMap = nullptr;

void openSharedProgress(DWORD pid, bool create) {
    if (gSharedProg) return;
    std::wstring name = L"Local\\NexoDeskSetupProg_" + std::to_wstring(pid);
    gSharedProgMap = create
        ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedProgress), name.c_str())
        : OpenFileMappingW(FILE_MAP_WRITE, FALSE, name.c_str());
    if (gSharedProgMap) {
        gSharedProg = static_cast<SharedProgress *>(
            MapViewOfFile(gSharedProgMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedProgress)));
        if (gSharedProg && create) {
            gSharedProg->phase = 0;
            gSharedProg->pct = 15;
        }
    }
}

void closeSharedProgress() {
    if (gSharedProg) { UnmapViewOfFile(gSharedProg); gSharedProg = nullptr; }
    if (gSharedProgMap) { CloseHandle(gSharedProgMap); gSharedProgMap = nullptr; }
}

void setProgress(LONG phase, LONG pct) {
    if (gSharedProg) {
        InterlockedExchange(&gSharedProg->phase, phase);
        InterlockedExchange(&gSharedProg->pct, pct);
    }
}

enum ControlId {
    IdClose = 10, IdRemoteUnlock = 11, IdDesktopShortcut = 12, IdChangeDir = 13,
    IdPrivacy = 14, IdAction = 15, IdLanguage = 16, IdInstallTailscale = 17
};

enum class Mode { Install, Uninstall };
enum class State { Ready, Working, Done, Error };

Mode gMode = Mode::Install;
State gState = State::Ready;
bool gOptRemoteUnlock = true;
bool gOptDesktopShortcut = false;
bool gOptInstallTailscale = false;
bool gWasUserHostRunning = false;
bool gAutoRelaunched = false;
std::wstring gInstallDir;
std::wstring gErrorMsg;
std::string gLang;
HWND gWnd = nullptr, gHot = nullptr;
HWND gCloseBtn = nullptr, gLangBtn = nullptr, gRemoteBtn = nullptr, gDesktopBtn = nullptr, gTailscaleBtn = nullptr,
     gChangeBtn = nullptr, gPrivacyBtn = nullptr, gActionBtn = nullptr;
int gDpi = 96, gTextScale = 100;
bool gDark = false, gHighContrast = false;
COLORREF cBg, cCard, cLine, cInk, cMuted, cAccent, cAccentText, cTint, cBtnHover, cGood, cWarn;
ComPtr<ID2D1Factory> gD2D;
ComPtr<ID2D1DCRenderTarget> gRT;
ComPtr<IDWriteFactory> gDW;
ComPtr<IDWriteTextFormat> gFmtTitle, gFmtSub, gFmtRegular, gFmtSemi, gFmtSmall, gFmtMono;
int px(int n) { return MulDiv(n, gDpi * gTextScale, 9600); }
float pxf(float n) { return n * float(gDpi * gTextScale) / 9600.0f; }
std::wstring T(i18n::Key k) { return i18n::tr(gLang, k); }

bool isTailscaleInstalled() {
    return tv::fs::exists(L"C:\\Program Files\\Tailscale\\tailscale.exe") ||
           tv::fs::exists(L"C:\\Program Files (x86)\\Tailscale\\tailscale.exe");
}

std::wstring tailscaleOptLabel() {
    if (isTailscaleInstalled()) {
        return (gLang == "es") ? L"Tailscale ya está instalado" : L"Tailscale is already installed";
    }
    return (gLang == "es") ? L"Instalar Tailscale (acceso remoto por internet)"
                           : L"Install Tailscale (remote access over internet)";
}

void runHiddenWait(const wchar_t *exe, const std::wstring &args, DWORD timeoutMs) {
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = exe;
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, timeoutMs);
        CloseHandle(sei.hProcess);
    }
}

bool downloadTailscaleMsi(const std::wstring &destPath) {
    HINTERNET hSess = WinHttpOpen(L"NexoDesk-Setup/2.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSess) return false;
    DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hSess, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof redir);
    HINTERNET hConn = WinHttpConnect(hSess, L"pkgs.tailscale.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConn) { WinHttpCloseHandle(hSess); return false; }
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", L"/stable/tailscale-setup-latest-amd64.msi",
                                        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        WINHTTP_FLAG_SECURE);
    bool ok = false;
    if (hReq && WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        DWORD status = 0, ssz = sizeof status;
        WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &ssz, WINHTTP_NO_HEADER_INDEX);
        ULONGLONG total = 0;
        wchar_t clBuf[32]{};
        DWORD clSz = sizeof clBuf;
        if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                clBuf, &clSz, WINHTTP_NO_HEADER_INDEX)) {
            total = _wcstoui64(clBuf, nullptr, 10);
        }
        if (status >= 200 && status < 300) {
            HANDLE f = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                BYTE buf[32768];
                DWORD avail = 0, read = 0;
                ULONGLONG done = 0;
                ok = true;
                while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                    DWORD want = std::min<DWORD>(avail, sizeof buf);
                    if (!WinHttpReadData(hReq, buf, want, &read) || read == 0) { ok = false; break; }
                    DWORD written = 0;
                    if (!WriteFile(f, buf, read, &written, nullptr) || written != read) { ok = false; break; }
                    done += read;
                    if (total > 0) {
                        LONG pct = 25 + static_cast<LONG>((done * 60) / total);
                        setProgress(1, std::min<LONG>(85, pct));
                    }
                }
                CloseHandle(f);
                if (!ok || done < 1024 * 1024) { DeleteFileW(destPath.c_str()); ok = false; }
            }
        }
    }
    if (hReq) WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSess);
    return ok;
}

void installTailscaleBestEffort() {
    if (isTailscaleInstalled()) return;
    setProgress(1, 25);
    wchar_t tmpDir[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmpDir);
    if (n == 0 || n >= MAX_PATH) return;
    std::wstring msiPath = tv::fs::join(tmpDir, L"tailscale-setup.msi");
    if (downloadTailscaleMsi(msiPath)) {
        setProgress(2, 88);
        runHiddenWait(L"msiexec.exe", L"/i \"" + msiPath + L"\" /qn /norestart", 300000);
        DeleteFileW(msiPath.c_str());
    }
    setProgress(2, 100);
}
// --- Direct2D UI helpers (aligned with Panel.cpp) ---

D2D1_COLOR_F d2dColor(COLORREF c, float a = 1.0f) {
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a);
}

ComPtr<ID2D1SolidColorBrush> makeBrush(COLORREF c, float a = 1.0f) {
    ComPtr<ID2D1SolidColorBrush> br;
    gRT->CreateSolidColorBrush(d2dColor(c, a), &br);
    return br;
}

ComPtr<ID2D1StrokeStyle> roundStroke() {
    ComPtr<ID2D1StrokeStyle> st;
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    gD2D->CreateStrokeStyle(props, nullptr, 0, &st);
    return st;
}

void ensureD2D() {
    if (!gD2D) D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, gD2D.GetAddressOf());
    if (!gDW) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown **>(gDW.GetAddressOf()));
    if (!gRT && gD2D) {
        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
        gD2D->CreateDCRenderTarget(&props, &gRT);
        if (gRT) {
            gRT->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            gRT->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            if (gDW) {
                ComPtr<IDWriteRenderingParams> baseParams, customParams;
                if (SUCCEEDED(gDW->CreateRenderingParams(&baseParams)) && baseParams) {
                    if (SUCCEEDED(gDW->CreateCustomRenderingParams(
                            baseParams->GetGamma(),
                            0.0f,
                            baseParams->GetClearTypeLevel(),
                            baseParams->GetPixelGeometry(),
                            gDpi >= 144 ? DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC : DWRITE_RENDERING_MODE_NATURAL,
                            &customParams)) && customParams) {
                        gRT->SetTextRenderingParams(customParams.Get());
                    }
                }
            }
        }
    }
}

void initColors() {
    HIGHCONTRASTW hc{sizeof hc};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0);
    gHighContrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    DWORD light = 1, sz = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &sz);
    gDark = !light && !gHighContrast;
    auto pick = [&](int role, COLORREF a, COLORREF b) { return gHighContrast ? GetSysColor(role) : light ? a : b; };
    cBg = pick(COLOR_WINDOW, RGB(246, 250, 252), RGB(9, 11, 16));
    cCard = pick(COLOR_WINDOW, RGB(255, 255, 255), RGB(15, 20, 28));
    cInk = pick(COLOR_WINDOWTEXT, RGB(15, 23, 42), RGB(248, 250, 252));
    cMuted = pick(COLOR_WINDOWTEXT, RGB(100, 116, 139), RGB(148, 163, 184));
    cLine = pick(COLOR_WINDOWTEXT, RGB(226, 232, 240), RGB(34, 46, 62));
    cAccent = pick(COLOR_HIGHLIGHT, RGB(6, 182, 212), RGB(34, 211, 238));
    cAccentText = RGB(6, 20, 26);
    cTint = pick(COLOR_WINDOW, RGB(230, 250, 253), RGB(14, 38, 46));
    cBtnHover = pick(COLOR_WINDOW, RGB(241, 245, 249), RGB(24, 32, 44));
    cGood = pick(COLOR_WINDOWTEXT, RGB(16, 185, 129), RGB(52, 211, 153));
    cWarn = pick(COLOR_WINDOWTEXT, RGB(214, 118, 24), RGB(245, 166, 62));
}

void initFonts() {
    ensureD2D();
    DWORD sc = 100, sz = sizeof(sc);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", RRF_RT_REG_DWORD,
                 nullptr, &sc, &sz);
    gTextScale = std::clamp<int>(sc, 100, 225);
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(locale, ARRAYSIZE(locale)) == 0) {
        wcscpy_s(locale, L"en-US");
    }
    auto mk = [&](const wchar_t *fam, float pt, DWRITE_FONT_WEIGHT wt) {
        ComPtr<IDWriteTextFormat> f;
        gDW->CreateTextFormat(fam, nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, std::round(pxf(pt)), locale, &f);
        return f;
    };
    gFmtTitle = mk(L"Segoe UI Variable Text", 18.0f, DWRITE_FONT_WEIGHT_BOLD);
    if (!gFmtTitle) gFmtTitle = mk(L"Segoe UI", 18.0f, DWRITE_FONT_WEIGHT_BOLD);
    gFmtSub = mk(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    gFmtRegular = mk(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL);
    gFmtSemi = mk(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    gFmtSmall = mk(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL);
    gFmtMono = mk(L"Consolas", 11.0f, DWRITE_FONT_WEIGHT_NORMAL);
}

void fillRoundRect(float x, float y, float w, float h, float r, COLORREF fill, COLORREF edge,
                   float edgeAlpha = 1.0f, float stroke = 1.0f) {
    if (w <= 0 || h <= 0) return;
    D2D1_ROUNDED_RECT rr{D2D1::RectF(x, y, x + w, y + h), r, r};
    auto fbr = makeBrush(fill);
    gRT->FillRoundedRectangle(rr, fbr.Get());
    if (stroke > 0.0f && edgeAlpha > 0.0f) {
        D2D1_ROUNDED_RECT er{D2D1::RectF(x + 0.5f, y + 0.5f, x + w - 0.5f, y + h - 0.5f), r, r};
        auto ebr = makeBrush(edge, edgeAlpha);
        gRT->DrawRoundedRectangle(er, ebr.Get(), stroke);
    }
}

void fillGradientButton(float x, float y, float w, float h, float r, COLORREF topCol, COLORREF botCol) {
    D2D1_GRADIENT_STOP stops[2] = {{0.0f, d2dColor(topCol)}, {1.0f, d2dColor(botCol)}};
    ComPtr<ID2D1GradientStopCollection> coll;
    if (SUCCEEDED(gRT->CreateGradientStopCollection(stops, 2, &coll))) {
        ComPtr<ID2D1LinearGradientBrush> grad;
        auto props = D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(x, y + h));
        if (SUCCEEDED(gRT->CreateLinearGradientBrush(props, coll.Get(), &grad))) {
            gRT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), grad.Get());
        }
    }
}

void drawText(const std::wstring &txt, IDWriteTextFormat *fmt, float x, float y, float w, float h,
              COLORREF col, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!fmt || txt.empty() || w <= 0 || h <= 0) return;
    ComPtr<IDWriteTextLayout> lo;
    if (FAILED(gDW->CreateTextLayout(txt.c_str(), UINT32(txt.size()), fmt, w, h, &lo))) return;
    lo->SetTextAlignment(align);
    lo->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    lo->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> ell;
    gDW->CreateEllipsisTrimmingSign(fmt, &ell);
    lo->SetTrimming(&trim, ell.Get());
    auto br = makeBrush(col);
    gRT->DrawTextLayout(D2D1::Point2F(x, y), lo.Get(), br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void drawBrandIcon(float x, float y, float w, float h) {
    fillGradientButton(x, y, w, h, pxf(10.0f), RGB(11, 15, 22), RGB(17, 24, 36));
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    auto cyan = makeBrush(RGB(34, 211, 238));
    auto emerald = makeBrush(RGB(16, 185, 129));
    auto spark = makeBrush(RGB(248, 250, 252));
    auto st = roundStroke();
    float sw = std::max(1.7f, pxf(2.0f));
    gRT->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(cx - pxf(9.5f), cy - pxf(6.5f), cx + pxf(2.5f), cy + pxf(5.5f)),
                          pxf(3.0f), pxf(3.0f)),
        cyan.Get(), sw, st.Get());
    gRT->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(cx - pxf(2.5f), cy - pxf(5.5f), cx + pxf(9.5f), cy + pxf(6.5f)),
                          pxf(3.0f), pxf(3.0f)),
        emerald.Get(), sw, st.Get());
    gRT->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), pxf(2.4f), pxf(2.4f)), spark.Get());
}

void drawCheckbox(float x, float y, float size, bool checked, bool hot) {
    float r = pxf(4.5f);
    if (checked) {
        fillGradientButton(x, y, size, size, r, hot ? RGB(34, 211, 238) : RGB(6, 182, 212),
                           hot ? RGB(16, 185, 129) : RGB(13, 148, 136));
        auto br = makeBrush(cAccentText);
        auto st = roundStroke();
        float sw = std::max(1.5f, pxf(1.7f));
        gRT->DrawLine(D2D1::Point2F(x + size * 0.24f, y + size * 0.52f),
                      D2D1::Point2F(x + size * 0.43f, y + size * 0.72f), br.Get(), sw, st.Get());
        gRT->DrawLine(D2D1::Point2F(x + size * 0.43f, y + size * 0.72f),
                      D2D1::Point2F(x + size * 0.77f, y + size * 0.30f), br.Get(), sw, st.Get());
    } else {
        COLORREF edge = hot ? cAccent : (gDark ? RGB(78, 78, 84) : RGB(206, 210, 218));
        fillRoundRect(x, y, size, size, r, cCard, edge, 1.0f, 1.2f);
    }
}

LRESULT CALLBACK hoverSubclass(HWND w, UINT msg, WPARAM a, LPARAM b, UINT_PTR, DWORD_PTR) {
    if (msg == WM_MOUSEMOVE && gHot != w) {
        HWND old = gHot;
        gHot = w;
        if (old) InvalidateRect(old, nullptr, FALSE);
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, w, 0};
        TrackMouseEvent(&tme);
        InvalidateRect(w, nullptr, FALSE);
    }
    if ((msg == WM_MOUSELEAVE || msg == WM_NCDESTROY) && gHot == w) {
        gHot = nullptr;
        if (msg == WM_MOUSELEAVE) InvalidateRect(w, nullptr, FALSE);
    }
    return DefSubclassProc(w, msg, a, b);
}

HWND makeBtn(int id, const std::wstring &text) {
    HWND h = CreateWindowExW(0, L"BUTTON", text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                             0, 0, 1, 1, gWnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(h, hoverSubclass, 1, 0);
    return h;
}

void layoutControls() {
    RECT cr{};
    GetClientRect(gWnd, &cr);
    int cw = cr.right, ch = cr.bottom;
    MoveWindow(gCloseBtn, cw - px(44), px(14), px(30), px(30), TRUE);
    MoveWindow(gLangBtn, cw - px(80), px(14), px(30), px(30), TRUE);
    SetWindowTextW(gRemoteBtn, T(i18n::Key::InstRemoteUnlockOpt).c_str());
    SetWindowTextW(gDesktopBtn, T(i18n::Key::InstDesktopShortcutOpt).c_str());
    SetWindowTextW(gTailscaleBtn, tailscaleOptLabel().c_str());
    SetWindowTextW(gChangeBtn, T(i18n::Key::InstChangeFolder).c_str());
    SetWindowTextW(gPrivacyBtn, T(i18n::Key::InstPrivacyLink).c_str());
    bool showOpts = (gMode == Mode::Install && gState == State::Ready);
    ShowWindow(gRemoteBtn, showOpts ? SW_SHOWNA : SW_HIDE);
    ShowWindow(gDesktopBtn, showOpts ? SW_SHOWNA : SW_HIDE);
    ShowWindow(gTailscaleBtn, showOpts ? SW_SHOWNA : SW_HIDE);
    ShowWindow(gChangeBtn, showOpts ? SW_SHOWNA : SW_HIDE);
    if (showOpts) {
        MoveWindow(gRemoteBtn, px(48), px(116), cw - px(96), px(28), TRUE);
        MoveWindow(gDesktopBtn, px(48), px(150), cw - px(96), px(28), TRUE);
        MoveWindow(gTailscaleBtn, px(48), px(184), cw - px(96), px(28), TRUE);
        EnableWindow(gTailscaleBtn, !isTailscaleInstalled());
        MoveWindow(gChangeBtn, cw - px(48) - px(68), px(235), px(68), px(22), TRUE);
    }
    ShowWindow(gPrivacyBtn, gMode == Mode::Install ? SW_SHOWNA : SW_HIDE);
    MoveWindow(gPrivacyBtn, px(28), ch - px(58), px(128), px(28), TRUE);

    int actW = px(144), actH = px(38);
    MoveWindow(gActionBtn, cw - px(28) - actW, ch - px(64), actW, actH, TRUE);
    std::wstring actTxt =
        gState == State::Done    ? (gMode == Mode::Install ? T(i18n::Key::InstOpenBtn) : T(i18n::Key::InstCloseBtn))
        : gState == State::Error ? T(i18n::Key::InstCloseBtn)
        : gMode == Mode::Install ? T(i18n::Key::InstInstallBtn)
                                 : T(i18n::Key::InstUninstallBtn);
    SetWindowTextW(gActionBtn, actTxt.c_str());
    EnableWindow(gActionBtn, gState != State::Working);
    InvalidateRect(gWnd, nullptr, TRUE);
}

void pickInstallFolder() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (SUCCEEDED(dlg->Show(gWnd))) {
        ComPtr<IShellItem> item;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                std::wstring chosen(path);
                CoTaskMemFree(path);
                if (_wcsicmp(tv::fs::filename(chosen).c_str(), L"NexoDesk") != 0)
                    chosen = tv::fs::join(chosen, L"NexoDesk");
                std::wstring err;
                if (!isSafeInstallDir(chosen, err)) {
                    MessageBoxW(gWnd, err.c_str(), L"NexoDesk Setup", MB_OK | MB_ICONWARNING);
                    return;
                }
                gInstallDir = chosen;
                InvalidateRect(gWnd, nullptr, FALSE);
            }
        }
    }
}

std::wstring quoteWin32Arg(const std::wstring &arg) {
    std::wstring out = L"\"";
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t bs = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++bs;
            ++i;
        }
        if (i == arg.size()) {
            out.append(bs * 2, L'\\');
            break;
        } else if (arg[i] == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(bs, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

bool isUserHostRunning() {
    auto checkMutex = [](const wchar_t *name) {
        HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, name);
        if (m) {
            CloseHandle(m);
            return true;
        }
        return GetLastError() == ERROR_ACCESS_DENIED;
    };
    if (checkMutex(L"Local\\NexoDesk.Host") || checkMutex(L"Local\\NexoDesk.Tray"))
        return true;
    return FindWindowW(L"NexoDeskHost", nullptr) != nullptr;
}

void startWork() {
    if (gState == State::Working) return;
    gState = State::Working;
    gErrorMsg.clear();
    gWasUserHostRunning = (gMode == Mode::Install) && isUserHostRunning();
    gAutoRelaunched = false;
    openSharedProgress(GetCurrentProcessId(), true);
    setProgress(0, 15);
    SetTimer(gWnd, kProgressTimerId, 100, nullptr);
    layoutControls();

    HWND owner = gWnd;
    bool uninstall = (gMode == Mode::Uninstall);
    std::wstring dir = gInstallDir;
    bool svc = gOptRemoteUnlock;
    bool desk = gOptDesktopShortcut;
    bool installTs = gOptInstallTailscale && !isTailscaleInstalled();

    std::thread([owner, uninstall, dir, svc, desk, installTs] {
        bool ok = false;
        std::wstring err;
        if (isElevated()) {
            ok = uninstall ? performUninstall(err) : performInstall(dir, svc, desk, err);
            if (ok && !uninstall && installTs) installTailscaleBestEffort();
        } else {
            // Re-launch self elevated for the actual privileged install/uninstall step
            std::wstring params = L"--setup --parent-pid " + std::to_wstring(GetCurrentProcessId());
            if (!gSetupExe.empty()) params += L" --setup-exe " + quoteWin32Arg(gSetupExe);
            if (!gPayloadDir.empty()) params += L" --payload-dir " + quoteWin32Arg(gPayloadDir);
            params += uninstall
                ? L" --run-uninstall"
                : (L" --run-install " + quoteWin32Arg(dir) + L" " + (svc ? L"1 " : L"0 ") +
                   (desk ? L"1 " : L"0 ") + (installTs ? L"1" : L"0"));
            SHELLEXECUTEINFOW sei{sizeof sei};
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.hwnd = owner;
            sei.lpVerb = L"runas";
            auto exe = selfPath();
            sei.lpFile = exe.c_str();
            sei.lpParameters = params.c_str();
            sei.nShow = SW_HIDE;
            if (!ShellExecuteExW(&sei)) {
                DWORD code = GetLastError();
                err = (code == ERROR_CANCELLED) ? L"CANCELLED" : L"Administrator approval required.";
            } else if (sei.hProcess) {
                WaitForSingleObject(sei.hProcess, INFINITE);
                DWORD code = 1;
                GetExitCodeProcess(sei.hProcess, &code);
                CloseHandle(sei.hProcess);
                ok = (code == 0);
                if (!ok) err = L"Setup operation failed (code " + std::to_wstring(code) + L").";
            }
        }
        auto *errPtr = err.empty() ? nullptr : new std::wstring(err);
        if (!PostMessageW(owner, kInstallDoneMsg, ok ? 1 : 0, reinterpret_cast<LPARAM>(errPtr)))
            delete errPtr;
    }).detach();
}

void paintWindow() {
    ensureD2D();
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(gWnd, &ps);
    RECT cr{};
    GetClientRect(gWnd, &cr);
    int cw = std::max(1L, cr.right), ch = std::max(1L, cr.bottom);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cw, ch);
    auto oldBmp = SelectObject(mem, bmp);

    if (gRT) {
        RECT lr{0, 0, cw, ch};
        gRT->BindDC(mem, &lr);
        gRT->BeginDraw();
        gRT->SetTransform(D2D1::Matrix3x2F::Identity());
        gRT->Clear(d2dColor(cBg));

        auto borderBr = makeBrush(cLine, gHighContrast ? 1.0f : gDark ? 0.85f : 1.0f);
        gRT->DrawRectangle(D2D1::RectF(0.5f, 0.5f, float(cw) - 0.5f, float(ch) - 0.5f), borderBr.Get(), 1.0f);

        // Header: 44x44 brand icon + Title + version + subtitle
        drawBrandIcon(pxf(28.0f), pxf(28.0f), pxf(44.0f), pxf(44.0f));
        std::wstring heading = gMode == Mode::Install ? L"NexoDesk" : T(i18n::Key::InstUninstallTitle);
        drawText(heading, gFmtTitle.Get(), pxf(86.0f), pxf(27.0f), float(cw) - pxf(144.0f), pxf(24.0f), cInk);
        std::wstring sub = gMode == Mode::Install
            ? (T(i18n::Key::InstSubtitle) + L"  ·  v" + gVersion)
            : T(i18n::Key::InstUninstallBody);
        drawText(sub, gFmtSub.Get(), pxf(86.0f), pxf(53.0f), float(cw) - pxf(116.0f), pxf(20.0f), cMuted);

        // Middle card
        float cardY = pxf(100.0f), cardH = pxf(178.0f);
        fillRoundRect(pxf(28.0f), cardY, float(cw) - pxf(56.0f), cardH, pxf(14.0f), cCard, cLine,
                      gDark ? 0.75f : 1.0f);

        if (gState == State::Ready) {
            if (gMode == Mode::Install) {
                auto divBr = makeBrush(cLine, gDark ? 0.55f : 0.8f);
                gRT->DrawLine(D2D1::Point2F(pxf(48.0f), pxf(224.0f)),
                              D2D1::Point2F(float(cw) - pxf(48.0f), pxf(224.0f)), divBr.Get(), 1.0f);
                drawText(gInstallDir, gFmtMono.Get(), pxf(48.0f), pxf(236.0f), float(cw) - pxf(174.0f), pxf(20.0f),
                         cMuted);
            } else {
                drawText(gInstallDir, gFmtMono.Get(), pxf(48.0f), pxf(160.0f), float(cw) - pxf(96.0f), pxf(22.0f),
                         cMuted);
            }
        } else if (gState == State::Working) {
            LONG phase = gSharedProg ? InterlockedCompareExchange(&gSharedProg->phase, 0, 0) : 0;
            LONG rawPct = gSharedProg ? InterlockedCompareExchange(&gSharedProg->pct, 0, 0) : 65;
            LONG pct = std::clamp<LONG>(rawPct, 5, 100);
            std::wstring msg;
            if (gMode == Mode::Uninstall) {
                msg = T(i18n::Key::InstUninstalling);
            } else if (phase == 1) {
                msg = (gLang == "es")
                    ? (L"Descargando Tailscale (" + std::to_wstring(pct) + L"%)…")
                    : (L"Downloading Tailscale (" + std::to_wstring(pct) + L"%)…");
            } else if (phase == 2) {
                msg = (gLang == "es") ? L"Instalando Tailscale…" : L"Installing Tailscale…";
            } else {
                msg = T(i18n::Key::InstInstalling);
            }
            drawText(msg, gFmtSemi.Get(), pxf(48.0f), pxf(148.0f), float(cw) - pxf(96.0f), pxf(24.0f), cInk,
                     DWRITE_TEXT_ALIGNMENT_CENTER);
            float barW = float(cw) - pxf(144.0f), barH = pxf(6.0f);
            fillRoundRect(pxf(72.0f), pxf(184.0f), barW, barH, barH * 0.5f, cLine, cLine, 0.0f, 0.0f);
            fillRoundRect(pxf(72.0f), pxf(184.0f), barW * (float(pct) / 100.0f), barH, barH * 0.5f, cAccent, cAccent,
                          0.0f, 0.0f);
        } else if (gState == State::Done) {
            std::wstring msg = gMode == Mode::Install ? T(i18n::Key::InstDoneTitle) : T(i18n::Key::InstUninstallDone);
            drawText(msg, gFmtSemi.Get(), pxf(48.0f), pxf(158.0f), float(cw) - pxf(96.0f), pxf(26.0f), cGood,
                     DWRITE_TEXT_ALIGNMENT_CENTER);
        } else if (gState == State::Error) {
            drawText(gErrorMsg, gFmtRegular.Get(), pxf(48.0f), pxf(158.0f), float(cw) - pxf(96.0f), pxf(26.0f), cWarn,
                     DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        gRT->EndDraw();
    }

    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(gWnd, &ps);
}

void drawButtonItem(const DRAWITEMSTRUCT &d) {
    ensureD2D();
    if (!gRT) return;
    RECT r = d.rcItem;
    int bw = std::max(1L, r.right - r.left), bh = std::max(1L, r.bottom - r.top);
    HDC mem = CreateCompatibleDC(d.hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d.hDC, bw, bh);
    auto oldBmp = SelectObject(mem, bmp);
    RECT lr{0, 0, bw, bh};

    gRT->BindDC(mem, &lr);
    gRT->BeginDraw();
    gRT->SetTransform(D2D1::Matrix3x2F::Identity());

    bool hot = (d.hwndItem == gHot);
    bool pressed = (d.itemState & ODS_SELECTED) != 0;
    bool enabled = !(d.itemState & ODS_DISABLED);

    wchar_t txtBuf[256]{};
    GetWindowTextW(d.hwndItem, txtBuf, ARRAYSIZE(txtBuf));
    std::wstring txt(txtBuf);

    if (d.CtlID == IdClose) {
        gRT->Clear(d2dColor(cBg));
        if (hot || pressed) {
            fillRoundRect(pxf(1.0f), pxf(1.0f), float(bw) - pxf(2.0f), float(bh) - pxf(2.0f), pxf(6.0f),
                          pressed ? RGB(196, 43, 40) : RGB(224, 62, 58), cLine, 0.0f, 0.0f);
        }
        auto br = makeBrush((hot || pressed) ? cAccentText : cMuted);
        auto st = roundStroke();
        float cx = float(bw) * 0.5f, cy = float(bh) * 0.5f, rad = pxf(4.2f);
        gRT->DrawLine(D2D1::Point2F(cx - rad, cy - rad), D2D1::Point2F(cx + rad, cy + rad), br.Get(), pxf(1.3f), st.Get());
        gRT->DrawLine(D2D1::Point2F(cx + rad, cy - rad), D2D1::Point2F(cx - rad, cy + rad), br.Get(), pxf(1.3f), st.Get());
    } else if (d.CtlID == IdLanguage) {
        gRT->Clear(d2dColor(cBg));
        if (hot || pressed) {
            fillRoundRect(pxf(1.0f), pxf(1.0f), float(bw) - pxf(2.0f), float(bh) - pxf(2.0f), pxf(6.0f),
                          pressed ? cTint : cBtnHover, cLine, 0.0f, 0.0f);
        }
        auto br = makeBrush((hot || pressed) ? cInk : cMuted);
        auto st = roundStroke();
        float cx = float(bw) * 0.5f, cy = float(bh) * 0.5f, rad = pxf(6.2f);
        float sw = std::max(1.1f, pxf(1.15f));
        gRT->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), br.Get(), sw);
        gRT->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad * 0.48f, rad), br.Get(), sw);
        gRT->DrawLine(D2D1::Point2F(cx - rad, cy), D2D1::Point2F(cx + rad, cy), br.Get(), sw, st.Get());
        gRT->DrawLine(D2D1::Point2F(cx - rad * 0.84f, cy - rad * 0.48f),
                      D2D1::Point2F(cx + rad * 0.84f, cy - rad * 0.48f), br.Get(), sw, st.Get());
        gRT->DrawLine(D2D1::Point2F(cx - rad * 0.84f, cy + rad * 0.48f),
                      D2D1::Point2F(cx + rad * 0.84f, cy + rad * 0.48f), br.Get(), sw, st.Get());
    } else if (d.CtlID == IdRemoteUnlock || d.CtlID == IdDesktopShortcut || d.CtlID == IdInstallTailscale) {
        gRT->Clear(d2dColor(cCard));
        bool checked = (d.CtlID == IdRemoteUnlock)     ? gOptRemoteUnlock
                       : (d.CtlID == IdDesktopShortcut) ? gOptDesktopShortcut
                                                        : (gOptInstallTailscale || isTailscaleInstalled());
        float cb = pxf(16.0f);
        drawCheckbox(pxf(1.0f), (float(bh) - cb) * 0.5f, cb, checked, hot);
        drawText(txt, gFmtRegular.Get(), cb + pxf(10.0f), 0.0f, float(bw) - cb - pxf(12.0f), float(bh), cInk);
    } else if (d.CtlID == IdChangeDir) {
        gRT->Clear(d2dColor(cCard));
        drawText(txt, gFmtSmall.Get(), 0.0f, 0.0f, float(bw), float(bh), hot ? cAccent : cMuted,
                 DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else if (d.CtlID == IdPrivacy) {
        gRT->Clear(d2dColor(cBg));
        drawText(txt, gFmtSmall.Get(), 0.0f, 0.0f, float(bw), float(bh), hot ? cInk : cMuted);
    } else if (d.CtlID == IdAction) {
        gRT->Clear(d2dColor(cBg));
        if (enabled) {
            COLORREF topC = pressed ? RGB(8, 145, 178) : hot ? RGB(34, 211, 238) : RGB(6, 182, 212);
            COLORREF botC = pressed ? RGB(13, 148, 136) : hot ? RGB(52, 211, 153) : RGB(16, 185, 129);
            fillGradientButton(0.0f, 0.0f, float(bw), float(bh), pxf(9.0f), topC, botC);
        } else {
            fillRoundRect(0.0f, 0.0f, float(bw), float(bh), pxf(9.0f), cCard, cLine, 1.0f, 1.0f);
        }
        drawText(txt, gFmtSemi.Get(), 0.0f, 0.0f, float(bw), float(bh), enabled ? cAccentText : cMuted,
                 DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    gRT->EndDraw();
    BitBlt(d.hDC, r.left, r.top, bw, bh, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK wndProc(HWND w, UINT msg, WPARAM a, LPARAM b) {
    switch (msg) {
    case WM_CREATE: {
        gWnd = w;
        gDpi = GetDpiForWindow(w);
        initColors();
        initFonts();
        BOOL dark = gDark ? TRUE : FALSE;
        DwmSetWindowAttribute(w, 20, &dark, sizeof dark);
        DWORD corner = 2;
        DwmSetWindowAttribute(w, 33, &corner, sizeof corner);

        gCloseBtn = makeBtn(IdClose, L"");
        gLangBtn = makeBtn(IdLanguage, L"");
        gRemoteBtn = makeBtn(IdRemoteUnlock, T(i18n::Key::InstRemoteUnlockOpt));
        gDesktopBtn = makeBtn(IdDesktopShortcut, T(i18n::Key::InstDesktopShortcutOpt));
        gTailscaleBtn = makeBtn(IdInstallTailscale, tailscaleOptLabel());
        gChangeBtn = makeBtn(IdChangeDir, T(i18n::Key::InstChangeFolder));
        gPrivacyBtn = makeBtn(IdPrivacy, T(i18n::Key::InstPrivacyLink));
        gActionBtn = makeBtn(IdAction, T(i18n::Key::InstInstallBtn));
        layoutControls();
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(w, msg, a, b);
        return hit == HTCLIENT ? HTCAPTION : hit;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paintWindow();
        return 0;
    case WM_DRAWITEM:
        drawButtonItem(*(DRAWITEMSTRUCT *)b);
        return TRUE;
    case WM_DPICHANGED: {
        gDpi = HIWORD(a);
        initFonts();
        auto r = reinterpret_cast<const RECT *>(b);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER);
        layoutControls();
        return 0;
    }
    case WM_TIMER:
        if (a == kProgressTimerId && gState == State::Working) {
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        break;
    case kInstallDoneMsg: {
        KillTimer(w, kProgressTimerId);
        closeSharedProgress();
        bool ok = a != 0;
        std::unique_ptr<std::wstring> err(reinterpret_cast<std::wstring *>(b));
        if (ok) {
            gState = State::Done;
            if (gMode == Mode::Install && gWasUserHostRunning && !gAutoRelaunched) {
                auto app = tv::fs::join(gInstallDir, L"NexoDesk.exe");
                if (tv::fs::exists(app)) {
                    gAutoRelaunched = true;
                    ShellExecuteW(nullptr, L"open", app.c_str(), L"--tray", gInstallDir.c_str(), SW_SHOWNORMAL);
                }
            }
        } else if (err && *err == L"CANCELLED") {
            gState = State::Ready;
        } else {
            gState = State::Error;
            gErrorMsg = err ? *err : L"Operation failed.";
        }
        layoutControls();
        return 0;
    }
    case WM_COMMAND: {
        if (HIWORD(a) != BN_CLICKED) break;
        int id = LOWORD(a);
        if (id == IdClose && gState != State::Working) {
            DestroyWindow(w);
            return 0;
        }
        if (id == IdLanguage) {
            HMENU menu = CreatePopupMenu();
            const auto &opts = i18n::allOptions();
            std::vector<std::string> codes;
            for (const auto &opt : opts) {
                if (std::string_view(opt.code) == "system") continue;
                codes.emplace_back(opt.code);
                UINT flags = MF_STRING | (gLang == opt.code ? MF_CHECKED : MF_UNCHECKED);
                AppendMenuW(menu, flags, 100 + codes.size(), opt.label);
            }
            RECT br{};
            GetWindowRect(gLangBtn, &br);
            int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN,
                                       br.right, br.bottom + px(4), w, nullptr);
            DestroyMenu(menu);
            if (cmd > 100 && size_t(cmd - 101) < codes.size()) {
                gLang = codes[size_t(cmd - 101)];
                layoutControls();
            }
            return 0;
        }
        if (id == IdRemoteUnlock && gState == State::Ready) {
            gOptRemoteUnlock = !gOptRemoteUnlock;
            InvalidateRect(gRemoteBtn, nullptr, FALSE);
            return 0;
        }
        if (id == IdDesktopShortcut && gState == State::Ready) {
            gOptDesktopShortcut = !gOptDesktopShortcut;
            InvalidateRect(gDesktopBtn, nullptr, FALSE);
            return 0;
        }
        if (id == IdInstallTailscale && gState == State::Ready && !isTailscaleInstalled()) {
            gOptInstallTailscale = !gOptInstallTailscale;
            InvalidateRect(gTailscaleBtn, nullptr, FALSE);
            return 0;
        }
        if (id == IdChangeDir && gState == State::Ready) {
            pickInstallFolder();
            return 0;
        }
        if (id == IdPrivacy) {
            ShellExecuteW(w, L"open", L"https://nexodesk.app/privacy", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == IdAction) {
            if (gState == State::Done) {
                if (gMode == Mode::Install) {
                    auto app = tv::fs::join(gInstallDir, L"NexoDesk.exe");
                    if (tv::fs::exists(app))
                        ShellExecuteW(nullptr, L"open", app.c_str(), nullptr, gInstallDir.c_str(), SW_SHOWNORMAL);
                }
                DestroyWindow(w);
            } else if (gState == State::Error) {
                DestroyWindow(w);
            } else if (gState == State::Ready) {
                startWork();
            }
            return 0;
        }
        break;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, a, b);
}

} // namespace

int installer::runInstaller(HINSTANCE instance, int show) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    gLang = i18n::detectSystemLanguage();
    gVersion = i18n::toWide(tv::updater::currentVersion());
    gInstallDir = defaultInstallDir();
    gOptInstallTailscale = !isTailscaleInstalled();

    int argc = 0;
    bool silent = false;
    bool openPanelAfterSilent = false;
    std::optional<bool> silentRemoteUnlock;
    bool runInstallWorker = false, runUninstallWorker = false;
    std::wstring workerDir = gInstallDir;
    bool workerSvc = true, workerDesk = false, workerTs = false;
    bool fromBootstrap = false;
    bool gotSetupExe = false;
    bool gotPayloadDir = false;
    if (LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        auto ieq = [](const wchar_t* a, const wchar_t* b) { return _wcsicmp(a, b) == 0; };
        for (int i = 1; i < argc; ++i) {
            std::wstring_view arg(argv[i]);
            if (arg == L"--setup") continue;
            else if (arg == L"--from-bootstrap" && i <= 2) fromBootstrap = true;
            else if (arg == L"--setup-exe" && i + 1 < argc) {
                ++i;
                if (!gotSetupExe) { gSetupExe = argv[i]; gotSetupExe = true; }
            } else if (arg == L"--payload-dir" && i + 1 < argc) {
                ++i;
                if (!gotPayloadDir) { gPayloadDir = argv[i]; gotPayloadDir = true; }
            } else if (arg == L"--parent-pid" && i + 1 < argc) {
                ++i;
                if (!fromBootstrap) gSetupUiPid = wcstoul(argv[i], nullptr, 10);
            } else if (arg == L"--uninstall") gMode = Mode::Uninstall;
            else if (ieq(argv[i], L"/VERYSILENT") || ieq(argv[i], L"/SILENT") ||
                     ieq(argv[i], L"/S") || ieq(argv[i], L"/quiet") || ieq(argv[i], L"/q") ||
                     ieq(argv[i], L"--silent")) silent = true;
            else if (arg == L"--open-panel") openPanelAfterSilent = true;
            else if (arg == L"--remote-unlock") silentRemoteUnlock = true;
            else if (arg == L"--no-remote-unlock") silentRemoteUnlock = false;
            else if (arg == L"--lang" && i + 1 < argc) gLang = i18n::resolveLanguage(i18n::toUtf8(argv[++i]));
            else if (arg == L"--run-uninstall" && !fromBootstrap) runUninstallWorker = true;
            else if (arg == L"--run-install" && !fromBootstrap) {
                runInstallWorker = true;
                if (i + 1 < argc) workerDir = argv[++i];
                if (i + 1 < argc) workerSvc = (std::wstring_view(argv[++i]) == L"1");
                if (i + 1 < argc) workerDesk = (std::wstring_view(argv[++i]) == L"1");
                if (i + 1 < argc) workerTs = (std::wstring_view(argv[++i]) == L"1");
            }
        }
        LocalFree(argv);
    }

    if (runInstallWorker) {
        if (gSetupUiPid != 0) openSharedProgress(gSetupUiPid, false);
        setProgress(0, 15);
        std::wstring err;
        bool ok = performInstall(workerDir, workerSvc, workerDesk, err);
        if (ok) {
            setProgress(0, workerTs ? 25 : 100);
            if (workerTs) installTailscaleBestEffort();
        }
        closeSharedProgress();
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (runUninstallWorker) {
        std::wstring err;
        bool ok = performUninstall(err);
        CoUninitialize();
        return ok ? 0 : 1;
    }
    if (silent) {
        if (!isElevated()) {
            SHELLEXECUTEINFOW sei{sizeof sei};
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.lpVerb = L"runas";
            auto exe = selfPath();
            sei.lpFile = exe.c_str();
            std::wstring elevParams = L"--setup --parent-pid " + std::to_wstring(GetCurrentProcessId());
            if (!gSetupExe.empty()) elevParams += L" --setup-exe " + quoteWin32Arg(gSetupExe);
            if (!gPayloadDir.empty()) elevParams += L" --payload-dir " + quoteWin32Arg(gPayloadDir);
            elevParams += gMode == Mode::Uninstall ? L" --uninstall /VERYSILENT" : L" /VERYSILENT";
            if (gMode == Mode::Install) {
                if (openPanelAfterSilent) elevParams += L" --open-panel";
                if (silentRemoteUnlock.has_value())
                    elevParams += *silentRemoteUnlock ? L" --remote-unlock" : L" --no-remote-unlock";
            }
            sei.lpParameters = elevParams.c_str();
            sei.nShow = SW_HIDE;
            if (!ShellExecuteExW(&sei)) { CoUninitialize(); return 1; }
            DWORD code = 1;
            if (sei.hProcess) {
                WaitForSingleObject(sei.hProcess, 120000);
                GetExitCodeProcess(sei.hProcess, &code);
                CloseHandle(sei.hProcess);
            }
            CoUninitialize();
            return int(code);
        }
        std::wstring err;
        bool installSvc = silentRemoteUnlock.value_or(isServiceInstalled());
        bool ok = gMode == Mode::Uninstall ? performUninstall(err)
                                           : performInstall(gInstallDir, installSvc, false, err);
        if (ok && gMode == Mode::Install) {
            auto app = tv::fs::join(gInstallDir, L"NexoDesk.exe");
            if (tv::fs::exists(app))
                ShellExecuteW(nullptr, L"open", app.c_str(), openPanelAfterSilent ? nullptr : L"--tray",
                              gInstallDir.c_str(), SW_SHOWNORMAL);
        }
        CoUninitialize();
        return ok ? 0 : 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    RegisterClassW(&wc);

    gDpi = GetDpiForSystem();
    DWORD sc = 100, sz = sizeof(sc);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", RRF_RT_REG_DWORD,
                 nullptr, &sc, &sz);
    gTextScale = std::clamp<int>(sc, 100, 225);

    int w = px(480), h = px(364);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + (work.right - work.left - w) / 2;
    int y = work.top + (work.bottom - work.top - h) / 2;

    HWND hwnd = CreateWindowExW(0, kClassName, L"NexoDesk Setup", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                                x, y, w, h, nullptr, nullptr, instance, nullptr);
    if (!hwnd) { CoUninitialize(); return 1; }
    ShowWindow(hwnd, show);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && gState != State::Working) {
            DestroyWindow(hwnd);
            continue;
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    gFmtTitle.Reset(); gFmtSub.Reset(); gFmtRegular.Reset(); gFmtSemi.Reset(); gFmtSmall.Reset(); gFmtMono.Reset();
    gRT.Reset(); gDW.Reset(); gD2D.Reset();
    CoUninitialize();
    return 0;
}
