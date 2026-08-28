#include "CodexUsagePlugin.h"

#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
using std::min;
using std::max;
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// The DLL's own module handle, captured in DllMain. Needed so LoadImageW
// finds the icon resource embedded in THIS dll rather than in TrafficMonitor.exe.
HMODULE g_hModule = nullptr;

extern "C" BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

namespace {

constexpr int kRequestTimeoutMs = 20000;

// ---------------------------------------------------------------------------
// GDI+ one-time init (anti-aliased rounded rectangles for the progress bar).
// ---------------------------------------------------------------------------
struct GdiplusInit {
    ULONG_PTR token = 0;
    GdiplusInit() {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&token, &input, nullptr);
    }
    ~GdiplusInit() {
        if (token) Gdiplus::GdiplusShutdown(token);
    }
};
GdiplusInit g_gdiplusInit;

// Build an anti-aliased rounded-rect path (pill shape) into the given path.
void MakeRoundRectPath(Gdiplus::GraphicsPath& path, int x, int y, int w, int h, int r) {
    using namespace Gdiplus;
    int d = r * 2;
    if (d > w) d = w;
    if (d > h) d = h;
    path.AddArc(x, y, d, d, 180, 90);                 // top-left
    path.AddArc(x + w - d, y, d, d, 270, 90);          // top-right
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);   // bottom-right
    path.AddArc(x, y + h - d, d, d, 90, 90);           // bottom-left
    path.CloseFigure();
}

// ---------------------------------------------------------------------------
// String conversion helpers (UTF-8 <-> UTF-16).
// ---------------------------------------------------------------------------
std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                 nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                        &out[0], n);
    return out;
}

std::string WideToUtf8(const wchar_t* s, int len = -1) {
    if (!s || (len < 0 && !*s)) return std::string();
    int src = (len < 0) ? static_cast<int>(wcslen(s)) : len;
    if (src == 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s, src, nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, src, &out[0], n, nullptr, nullptr);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    return WideToUtf8(s.c_str(), static_cast<int>(s.size()));
}

// Serialise a JSON value back to compact text (only what we need to send,
// which is fixed small payloads). Numbers, strings, objects, arrays, bool, null.
std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Format a unix-seconds epoch into a local-time ISO-ish string (readable).
// ---------------------------------------------------------------------------
std::string FormatLocalTime(time_t epoch) {
    if (epoch <= 0) return std::string();
    struct tm tmv {};
    if (localtime_s(&tmv, &epoch) != 0) return std::string();
    char buf[64];
    std::strftime(buf, sizeof(buf), "%m-%d %H:%M", &tmv);
    return buf;
}

// ---------------------------------------------------------------------------
// Locate codex.exe. Mirror the Node launcher's resolution order:
//   1. PATH lookup
//   2. %LOCALAPPDATA%\OpenAI\Codex\bin\<latest>\codex.exe
// ---------------------------------------------------------------------------
std::wstring FindCodexInPath() {
    wchar_t buffer[MAX_PATH];
    DWORD n = SearchPathW(nullptr, L"codex.exe", nullptr, MAX_PATH, buffer, nullptr);
    if (n > 0 && n < MAX_PATH) return std::wstring(buffer, n);
    return std::wstring();
}

std::wstring FindCodexInLocalAppData() {
    wchar_t* appdata = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appdata)) || !appdata)
        return std::wstring();
    std::wstring root = appdata;
    root += L"\\OpenAI\\Codex\\bin";
    CoTaskMemFree(appdata);

    WIN32_FIND_DATAW fd;
    std::wstring pattern = root + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return std::wstring();

    std::wstring best;
    FILETIME bestTime{};
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring exe = root + L"\\" + fd.cFileName + L"\\codex.exe";
            DWORD attr = GetFileAttributesW(exe.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
                if (best.empty() || ::CompareFileTime(&fd.ftLastWriteTime, &bestTime) > 0) {
                    best = exe;
                    bestTime = fd.ftLastWriteTime;
                }
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return best;
}

std::wstring ResolveCodexExecutable() {
    std::wstring path = FindCodexInPath();
    if (!path.empty()) return path;
    return FindCodexInLocalAppData();
}

// ---------------------------------------------------------------------------
// Programmatic ChatGPT-style icon: teal rounded square with a white
// six-petal rosette (no external .ico resource needed).
// Returns an HICON (caller owns) plus the backing HBITMAP (kept alive).
// ---------------------------------------------------------------------------
HICON CreateChatGPTIcon(int size, HBITMAP* outBmp) {
    if (size < 16) size = 16;

    // --- Color bitmap (32-bit ARGB DIB) ---
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { DeleteDC(mem); ReleaseDC(nullptr, screen); return nullptr; }
    HBITMAP oldBmp = static_cast<HBITMAP>(SelectObject(mem, bmp));
    memset(bits, 0, static_cast<size_t>(size) * size * 4);

    const COLORREF teal = RGB(0x10, 0xA3, 0x7F);
    const COLORREF white = RGB(0xFF, 0xFF, 0xFF);
    int corner = size / 5;

    // Teal rounded-square background.
    HRGN rgn = CreateRoundRectRgn(0, 0, size + 1, size + 1, corner * 2, corner * 2);
    HBRUSH tealBrush = CreateSolidBrush(teal);
    FillRgn(mem, rgn, tealBrush);
    DeleteObject(tealBrush);

    // White six-petal rosette.
    HBRUSH whiteBrush = CreateSolidBrush(white);
    SelectObject(mem, whiteBrush);
    SelectObject(mem, GetStockObject(NULL_PEN));

    int cx = size / 2;
    int cy = size / 2;
    int R = (size * 3) / 16;
    int dist = R;
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < 6; ++i) {
        double a = i * (pi / 3.0) - pi / 2.0;
        int px = cx + static_cast<int>(dist * std::cos(a));
        int py = cy + static_cast<int>(dist * std::sin(a));
        Ellipse(mem, px - R, py - R, px + R + 1, py + R + 1);
    }
    DeleteObject(whiteBrush);
    DeleteObject(rgn);
    SelectObject(mem, oldBmp);
    DeleteDC(mem);

    // Fix alpha channel: painted pixels -> opaque, corners -> transparent.
    DWORD* px = static_cast<DWORD*>(bits);
    int total = size * size;
    for (int i = 0; i < total; ++i) {
        DWORD c = px[i];
        BYTE b = c & 0xFF;
        BYTE g = (c >> 8) & 0xFF;
        BYTE r = (c >> 16) & 0xFF;
        if (r == 0 && g == 0 && b == 0)
            px[i] = 0;
        else
            px[i] = (c & 0x00FFFFFF) | 0xFF000000;
    }

    // --- Monochrome mask bitmap (1 = transparent, 0 = opaque) ---
    HDC maskDC = CreateCompatibleDC(screen);
    HBITMAP maskBmp = CreateBitmap(size, size, 1, 1, nullptr);
    HBITMAP oldMask = static_cast<HBITMAP>(SelectObject(maskDC, maskBmp));
    // Start all-white (transparent).
    HBRUSH whiteM = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    RECT fullRc{0, 0, size, size};
    FillRect(maskDC, &fullRc, whiteM);
    // Black-out the rounded-rect area (opaque).
    HRGN maskRgn = CreateRoundRectRgn(0, 0, size + 1, size + 1, corner * 2, corner * 2);
    HBRUSH blackM = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    FillRgn(maskDC, maskRgn, blackM);
    DeleteObject(maskRgn);
    SelectObject(maskDC, oldMask);
    DeleteDC(maskDC);

    ReleaseDC(nullptr, screen);

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = bmp;
    ii.hbmMask = maskBmp;
    HICON icon = CreateIconIndirect(&ii);

    if (outBmp) *outBmp = bmp;
    else DeleteObject(bmp);
    DeleteObject(maskBmp);
    return icon;
}

// ---------------------------------------------------------------------------
// In-memory dialog template + dialog proc for the settings dialog.
// Avoids needing a .rc resource file.
// ---------------------------------------------------------------------------
struct SettingsDialogState {
    int pollIntervalSec;
};

template <typename T>
static void DlgWrite(std::vector<BYTE>& buf, const T& v) {
    const BYTE* p = reinterpret_cast<const BYTE*>(&v);
    buf.insert(buf.end(), p, p + sizeof(T));
}
static void DlgAlign(std::vector<BYTE>& buf, size_t align) {
    while (buf.size() % align) buf.push_back(0);
}
static void DlgWriteStr(std::vector<BYTE>& buf, const wchar_t* s) {
    for (; *s; ++s) DlgWrite(buf, *s);
    DlgWrite(buf, static_cast<wchar_t>(0));
}
// Write a predefined control class via the 0xFFFF ordinal form.
static void DlgWriteClass(std::vector<BYTE>& buf, WORD atom) {
    DlgWrite(buf, static_cast<WORD>(0xFFFF));
    DlgWrite(buf, atom);
}

static std::vector<BYTE> BuildSettingsDlgTemplate() {
    std::vector<BYTE> t;
    // --- DLGTEMPLATE ---
    DlgWrite(t, static_cast<DWORD>(WS_POPUP | WS_VISIBLE | WS_CAPTION | WS_SYSMENU |
                                   DS_MODALFRAME | DS_CENTER));
    DlgWrite(t, static_cast<DWORD>(0));          // dwExtendedStyle
    DlgWrite(t, static_cast<WORD>(4));           // cdit = 4 controls
    DlgWrite(t, static_cast<WORD>(0));           // x
    DlgWrite(t, static_cast<WORD>(0));           // y
    DlgWrite(t, static_cast<WORD>(180));         // cx
    DlgWrite(t, static_cast<WORD>(78));          // cy
    DlgWriteStr(t, L"");                          // menu = none
    DlgWriteStr(t, L"");                          // class = default
    DlgWriteStr(t, L"Codex \u7528\u91cf\u8bbe\u7f6e"); // title

    // --- Static text label ---
    DlgAlign(t, 4);
    DlgWrite(t, static_cast<DWORD>(WS_CHILD | WS_VISIBLE | SS_LEFT));
    DlgWrite(t, static_cast<DWORD>(0));          // exStyle
    DlgWrite(t, static_cast<WORD>(10));          // x
    DlgWrite(t, static_cast<WORD>(14));          // y
    DlgWrite(t, static_cast<WORD>(160));         // cx
    DlgWrite(t, static_cast<WORD>(8));            // cy
    DlgWrite(t, static_cast<WORD>(0));           // id (unused for static)
    DlgWriteClass(t, 0x0082);                    // Static
    DlgWriteStr(t, L"\u8f6e\u8be2\u95f4\u9694\uff08\u79d2\uff0c15\u20133600\uff09");
    DlgWrite(t, static_cast<WORD>(0));           // extraCount

    // --- Edit control ---
    DlgAlign(t, 4);
    DlgWrite(t, static_cast<DWORD>(WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP |
                                   ES_AUTOHSCROLL | ES_NUMBER));
    DlgWrite(t, static_cast<DWORD>(0));
    DlgWrite(t, static_cast<WORD>(10));
    DlgWrite(t, static_cast<WORD>(28));
    DlgWrite(t, static_cast<WORD>(60));
    DlgWrite(t, static_cast<WORD>(14));
    DlgWrite(t, static_cast<WORD>(1001));        // id
    DlgWriteClass(t, 0x0081);                    // Edit
    DlgWriteStr(t, L"");                          // title (empty)
    DlgWrite(t, static_cast<WORD>(0));           // extraCount

    // --- OK button ---
    DlgAlign(t, 4);
    DlgWrite(t, static_cast<DWORD>(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON));
    DlgWrite(t, static_cast<DWORD>(0));
    DlgWrite(t, static_cast<WORD>(80));
    DlgWrite(t, static_cast<WORD>(52));
    DlgWrite(t, static_cast<WORD>(42));
    DlgWrite(t, static_cast<WORD>(14));
    DlgWrite(t, static_cast<WORD>(IDOK));
    DlgWriteClass(t, 0x0080);                    // Button
    DlgWriteStr(t, L"\u786e\u5b9a");
    DlgWrite(t, static_cast<WORD>(0));

    // --- Cancel button ---
    DlgAlign(t, 4);
    DlgWrite(t, static_cast<DWORD>(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON));
    DlgWrite(t, static_cast<DWORD>(0));
    DlgWrite(t, static_cast<WORD>(128));
    DlgWrite(t, static_cast<WORD>(52));
    DlgWrite(t, static_cast<WORD>(42));
    DlgWrite(t, static_cast<WORD>(14));
    DlgWrite(t, static_cast<WORD>(IDCANCEL));
    DlgWriteClass(t, 0x0080);                    // Button
    DlgWriteStr(t, L"\u53d6\u6d88");
    DlgWrite(t, static_cast<WORD>(0));

    return t;
}

static INT_PTR CALLBACK SettingsDlgProc(HWND hDlg, UINT msg, WPARAM wp, LPARAM lp) {
    SettingsDialogState* st = reinterpret_cast<SettingsDialogState*>(
        GetWindowLongPtrW(hDlg, DWLP_USER));
    switch (msg) {
        case WM_INITDIALOG: {
            st = reinterpret_cast<SettingsDialogState*>(lp);
            SetWindowLongPtrW(hDlg, DWLP_USER, reinterpret_cast<LONG_PTR>(st));
            wchar_t buf[16];
            swprintf_s(buf, L"%d", st->pollIntervalSec);
            SetDlgItemTextW(hDlg, 1001, buf);
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) {
                wchar_t buf[16]{};
                GetDlgItemTextW(hDlg, 1001, buf, 16);
                int v = _wtoi(buf);
                if (v < 15) v = 15;
                if (v > 3600) v = 3600;
                st->pollIntervalSec = v;
                EndDialog(hDlg, IDOK);
                return TRUE;
            } else if (LOWORD(wp) == IDCANCEL) {
                EndDialog(hDlg, IDCANCEL);
                return TRUE;
            }
            break;
        case WM_CLOSE:
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
    }
    return FALSE;
}

} // namespace

// ===========================================================================
// CodexAppServerClient
// ===========================================================================
CodexAppServerClient::CodexAppServerClient() {
    m_hWakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

CodexAppServerClient::~CodexAppServerClient() {
    Stop();
    if (m_hNul && m_hNul != INVALID_HANDLE_VALUE) CloseHandle(m_hNul);
    if (m_hWakeEvent) CloseHandle(m_hWakeEvent);
}

bool CodexAppServerClient::EnsureStarted() {
    std::lock_guard<std::mutex> lk(m_startMutex);
    if (m_started.load()) return true;

    m_codexPath = ResolveCodexExecutable();
    if (m_codexPath.empty()) {
        std::lock_guard<std::mutex> sl(m_snapshotMutex);
        m_snapshot.valid = false;
        m_snapshot.lastError = "Codex CLI not found";
        return false;
    }

    if (!SpawnProcess()) {
        std::lock_guard<std::mutex> sl(m_snapshotMutex);
        m_snapshot.valid = false;
        m_snapshot.lastError = "Failed to spawn codex app-server";
        return false;
    }

    m_stop.store(false);
    m_readerThread = std::thread([this] { ReaderLoop(); });
    m_pollerThread = std::thread([this] { PollLoop(); });

    m_started.store(true);
    return true;
}

void CodexAppServerClient::Stop() {
    if (!m_started.exchange(false)) return;
    m_stop.store(true);
    if (m_hWakeEvent) SetEvent(m_hWakeEvent);
    // Wake any blocked requests so the poller can exit promptly.
    InvalidateProcess("stopping");
    // Let the poller drain first; it joins the reader during respawn. We then
    // join whichever of the two is still joinable to avoid racing on the handle.
    if (m_pollerThread.joinable()) m_pollerThread.join();
    if (m_readerThread.joinable()) m_readerThread.join();
    KillProcess();
}

bool CodexAppServerClient::SpawnProcess() {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    // stdout pipe: child writes, parent reads.
    HANDLE hChildStdoutWrite = nullptr;  // inherited by child
    if (!CreatePipe(&m_hStdoutRead, &hChildStdoutWrite, &sa, 0)) return false;
    SetHandleInformation(m_hStdoutRead, HANDLE_FLAG_INHERIT, 0);  // parent side not inherited

    // stdin pipe: parent writes, child reads.
    HANDLE hChildStdinRead = nullptr;  // inherited by child
    if (!CreatePipe(&hChildStdinRead, &m_hStdinWrite, &sa, 0)) {
        CloseHandle(m_hStdoutRead); m_hStdoutRead = nullptr;
        CloseHandle(hChildStdoutWrite);
        return false;
    }
    SetHandleInformation(m_hStdinWrite, HANDLE_FLAG_INHERIT, 0);  // parent side not inherited

    // Redirect stderr to NUL to silence app-server internals.
    m_hNul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         &sa, OPEN_EXISTING, 0, nullptr);
    if (m_hNul == INVALID_HANDLE_VALUE) m_hNul = nullptr;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hChildStdinRead;
    si.hStdOutput = hChildStdoutWrite;
    si.hStdError = (m_hNul && m_hNul != INVALID_HANDLE_VALUE) ? m_hNul : nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + m_codexPath + L"\" app-server --stdio";

    // CREATE_NO_WINDOW + hiding handles to keep the child invisible.
    BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                             nullptr, nullptr, &si, &pi);
    // Parent must close the child-side handles so the child owns them fully
    // and so EOF is signalled to us when the child exits.
    CloseHandle(hChildStdinRead);
    CloseHandle(hChildStdoutWrite);
    if (!ok) {
        if (m_hNul && m_hNul != INVALID_HANDLE_VALUE) { CloseHandle(m_hNul); m_hNul = nullptr; }
        CloseHandle(m_hStdinWrite); m_hStdinWrite = nullptr;
        CloseHandle(m_hStdoutRead); m_hStdoutRead = nullptr;
        return false;
    }
    m_hProcess = pi.hProcess;
    m_hProcessThread = pi.hThread;
    m_processAlive.store(true);
    return true;
}

void CodexAppServerClient::KillProcess() {
    m_processAlive.store(false);
    if (m_hStdinWrite && m_hStdinWrite != INVALID_HANDLE_VALUE) {
        CloseHandle(m_hStdinWrite);
        m_hStdinWrite = nullptr;
    }
    if (m_hStdoutRead && m_hStdoutRead != INVALID_HANDLE_VALUE) {
        CloseHandle(m_hStdoutRead);
        m_hStdoutRead = nullptr;
    }
    if (m_hProcess) {
        // Ask politely first, then force.
        if (m_hProcessThread && m_hProcessThread != INVALID_HANDLE_VALUE) {
            CloseHandle(m_hProcessThread); m_hProcessThread = nullptr;
        }
        TerminateProcess(m_hProcess, 0);
        WaitForSingleObject(m_hProcess, 3000);
        CloseHandle(m_hProcess); m_hProcess = nullptr;
    }
    if (m_hNul && m_hNul != INVALID_HANDLE_VALUE) {
        CloseHandle(m_hNul); m_hNul = nullptr;
    }
}

void CodexAppServerClient::InvalidateProcess(const std::string& reason) {
    m_processAlive.store(false);
    m_initialized.store(false);
    // Wake any waiters.
    std::lock_guard<std::mutex> lk(m_pendingMutex);
    for (auto& kv : m_pending) {
        std::lock_guard<std::mutex> pl(kv.second->mtx);
        if (!kv.second->done) {
            kv.second->done = true;
            kv.second->error = true;
            kv.second->errorMsg = reason;
            kv.second->cv.notify_all();
        }
    }
    m_pending.clear();
}

bool CodexAppServerClient::WriteLine(const std::string& line) {
    if (!m_processAlive.load() || !m_hStdinWrite || m_hStdinWrite == INVALID_HANDLE_VALUE)
        return false;
    std::lock_guard<std::mutex> lk(m_writeMutex);
    std::string out = line + "\n";
    DWORD written = 0;
    return WriteFile(m_hStdinWrite, out.data(), static_cast<DWORD>(out.size()), &written, nullptr) && written == out.size();
}

bool CodexAppServerClient::SendRequest(int id, const std::string& method, const std::string& paramsJson) {
    std::ostringstream ss;
    ss << "{\"method\":\"" << JsonEscape(method) << "\",\"id\":" << id
       << ",\"params\":" << paramsJson << "}";
    return WriteLine(ss.str());
}

void CodexAppServerClient::SendNotify(const std::string& method, const std::string& paramsJson) {
    std::ostringstream ss;
    ss << "{\"method\":\"" << JsonEscape(method) << "\",\"params\":" << paramsJson << "}";
    WriteLine(ss.str());
}

bool CodexAppServerClient::Request(const std::string& method, const std::string& paramsJson,
                                    mini_json::Value& result, std::string& err, int timeoutMs) {
    if (!m_processAlive.load()) {
        err = "process not alive";
        return false;
    }
    int id = m_nextId.fetch_add(1);
    auto p = std::make_shared<Pending>();
    p->id = id;
    {
        std::lock_guard<std::mutex> lk(m_pendingMutex);
        m_pending[id] = p;
    }
    if (!SendRequest(id, method, paramsJson)) {
        std::lock_guard<std::mutex> lk(m_pendingMutex);
        m_pending.erase(id);
        err = "write failed";
        return false;
    }
    bool ok = false;
    {
        std::unique_lock<std::mutex> lk(p->mtx);
        if (!p->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return p->done; })) {
            err = "timeout";
            std::lock_guard<std::mutex> pl(m_pendingMutex);
            m_pending.erase(id);
            return false;
        }
        if (p->error) { err = p->errorMsg; return false; }
        result = p->result;
        ok = true;
    }
    std::lock_guard<std::mutex> pl(m_pendingMutex);
    m_pending.erase(id);
    return ok;
}

void CodexAppServerClient::ReaderLoop() {
    // Each iteration snapshots the current stdout handle; if the process is
    // respawned, KillProcess closes the old handle and we exit this loop.
    // PollLoop then joins us and spawns a fresh reader.
    std::string accum;
    accum.reserve(4096);
    char buf[4096];
    while (!m_stop.load()) {
        HANDLE h = m_hStdoutRead;
        if (!h || h == INVALID_HANDLE_VALUE) break;
        DWORD avail = 0;
        // PeekNamedPipe lets us avoid blocking when the child is gone.
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            // pipe closed
            break;
        }
        if (avail == 0) {
            // Also check that the process is still alive.
            if (m_hProcess) {
                DWORD ec = 0;
                if (GetExitCodeProcess(m_hProcess, &ec) && ec != STILL_ACTIVE) {
                    InvalidateProcess("app-server exited");
                    break;
                }
            }
            Sleep(50);
            continue;
        }
        DWORD toRead = (avail < sizeof(buf)) ? avail : sizeof(buf);
        DWORD got = 0;
        if (!ReadFile(h, buf, toRead, &got, nullptr) || got == 0) break;
        accum.append(buf, got);
        for (;;) {
            size_t nl = accum.find('\n');
            if (nl == std::string::npos) break;
            std::string line = accum.substr(0, nl);
            accum.erase(0, nl + 1);
            // parse JSON-RPC response.
            mini_json::Value msg;
            if (mini_json::parse(line, msg) && msg.is_object()) {
                const mini_json::Value* jid = msg.find("id");
                if (jid && jid->is_number()) {
                    int id = static_cast<int>(jid->as_int());
                    std::shared_ptr<Pending> p;
                    {
                        std::lock_guard<std::mutex> lk(m_pendingMutex);
                        auto it = m_pending.find(id);
                        if (it != m_pending.end()) p = it->second;
                    }
                    if (p) {
                        std::lock_guard<std::mutex> lk(p->mtx);
                        const mini_json::Value* e = msg.find("error");
                        if (e) {
                            p->error = true;
                            const mini_json::Value* em = e->find("message");
                            p->errorMsg = em ? em->as_string() : "app-server error";
                        } else {
                            const mini_json::Value* r = msg.find("result");
                            if (r) p->result = *r;
                        }
                        p->done = true;
                        p->cv.notify_all();
                    }
                }
            }
        }
    }
    InvalidateProcess("reader loop ended");
}

void CodexAppServerClient::PollLoop() {
    // initialize handshake
    {
        mini_json::Value res; std::string err;
        if (!Request("initialize",
                     "{\"clientInfo\":{\"name\":\"codex_usage_tmplugin\","
                     "\"title\":\"Codex Usage TMPlugin\",\"version\":\"1.0.0\"}}",
                     res, err, 15000)) {
            std::lock_guard<std::mutex> sl(m_snapshotMutex);
            m_snapshot.valid = false;
            m_snapshot.lastError = "initialize failed: " + err;
        } else {
            SendNotify("initialized", "{}");
            m_initialized.store(true);
            // initial refresh right away
            DoRefresh();
        }
    }

    while (!m_stop.load()) {
        // Wait for poll interval or wake event. Reading the atomic each loop
        // iteration lets the user change the frequency live.
        int interval = m_pollIntervalMs.load();
        if (interval < 1000) interval = 1000;
        if (m_hWakeEvent) {
            WaitForSingleObject(m_hWakeEvent, interval);
        } else {
            Sleep(interval);
        }
        if (m_stop.load()) break;
        if (!m_processAlive.load() || !m_initialized.load()) {
            // The reader thread exits when the process dies. Join it, then
            // respawn the process and a fresh reader before re-initializing.
            if (m_readerThread.joinable()) m_readerThread.join();
            KillProcess();
            if (m_stop.load()) break;
            if (SpawnProcess()) {
                m_readerThread = std::thread([this] { ReaderLoop(); });
                mini_json::Value res; std::string err;
                if (Request("initialize",
                             "{\"clientInfo\":{\"name\":\"codex_usage_tmplugin\","
                             "\"title\":\"Codex Usage TMPlugin\",\"version\":\"1.0.0\"}}",
                             res, err, 15000)) {
                    SendNotify("initialized", "{}");
                    m_initialized.store(true);
                    DoRefresh();
                }
            }
            continue;
        }
        DoRefresh();
    }
}

void CodexAppServerClient::TriggerRefresh() {
    if (m_hWakeEvent) SetEvent(m_hWakeEvent);
}

void CodexAppServerClient::SetPollIntervalMs(int ms) {
    if (ms < 1000) ms = 1000;
    m_pollIntervalMs.store(ms);
    // Wake the poller so the new interval applies immediately.
    if (m_hWakeEvent) SetEvent(m_hWakeEvent);
}

void CodexAppServerClient::DoRefresh() {
    CodexUsageSnapshot snap;
    snap.valid = false;

    mini_json::Value accountRes, rateLimitRes;
    std::string err;

    if (!Request("account/read", "{\"refreshToken\":false}", accountRes, err)) {
        snap.lastError = "account/read: " + err;
        std::lock_guard<std::mutex> sl(m_snapshotMutex);
        m_snapshot = snap;
        return;
    }
    if (!Request("account/rateLimits/read", "{}", rateLimitRes, err)) {
        snap.lastError = "rateLimits/read: " + err;
        std::lock_guard<std::mutex> sl(m_snapshotMutex);
        m_snapshot = snap;
        return;
    }

    // account info
    if (const mini_json::Value* acc = accountRes.find("account")) {
        if (const mini_json::Value* t = acc->find("type")) snap.accountType = t->as_string();
        if (const mini_json::Value* p = acc->find("planType")) snap.planType = p->as_string();
    }
    if (const mini_json::Value* ra = accountRes.find("requiresOpenaiAuth"))
        (void)ra->as_bool();

    // rate limits. Try rateLimitsByLimitId first (matches current server.mjs),
    // fall back to single rateLimits object.
    const mini_json::Value* limitsMap = rateLimitRes.find("rateLimitsByLimitId");
    const mini_json::Value* limitsObj = rateLimitRes.find("rateLimits");

    const mini_json::Value* codexLimit = nullptr;
    if (limitsMap && limitsMap->is_object()) {
        for (const auto& kv : limitsMap->obj) {
            if (kv.first == "codex" || !codexLimit) {
                codexLimit = &kv.second;
                if (kv.first == "codex") break;
            }
        }
    } else if (limitsObj && limitsObj->is_object()) {
        codexLimit = limitsObj;
    }

    if (codexLimit) {
        auto read_window = [](const mini_json::Value* w, int& used, int& remaining,
                              int& windowMins, std::string& resetsLocal) {
            if (!w) return;
            const mini_json::Value* up = w->find("usedPercent");
            if (up && up->is_number()) {
                used = static_cast<int>(up->num + 0.5);
                if (used < 0) used = 0;
                if (used > 100) used = 100;
                remaining = 100 - used;
            }
            const mini_json::Value* wd = w->find("windowDurationMins");
            if (wd && wd->is_number()) windowMins = static_cast<int>(wd->as_int());
            const mini_json::Value* ra = w->find("resetsAt");
            if (ra && ra->is_number()) resetsLocal = FormatLocalTime(static_cast<time_t>(ra->as_int()));
        };
        read_window(codexLimit->find("primary"), snap.primaryUsed, snap.primaryRemaining,
                    snap.primaryWindowMins, snap.primaryResetsAtLocal);
        read_window(codexLimit->find("secondary"), snap.weeklyUsed, snap.weeklyRemaining,
                    snap.weeklyWindowMins, snap.weeklyResetsAtLocal);
        if (const mini_json::Value* c = codexLimit->find("credits")) {
            if (const mini_json::Value* hc = c->find("hasCredits")) snap.hasCredits = hc->as_bool(false);
        }
    }

    if (const mini_json::Value* rc = rateLimitRes.find("rateLimitResetCredits")) {
        if (const mini_json::Value* ac = rc->find("availableCount"))
            snap.resetCreditsAvailable = static_cast<int>(ac->as_int(-1));
    }

    snap.valid = (snap.primaryUsed >= 0 || snap.weeklyUsed >= 0);
    if (!snap.valid) snap.lastError = "no usage data parsed";

    {
        std::lock_guard<std::mutex> sl(m_snapshotMutex);
        m_snapshot = snap;
    }
}

bool CodexAppServerClient::GetSnapshot(CodexUsageSnapshot& out) {
    std::lock_guard<std::mutex> sl(m_snapshotMutex);
    out = m_snapshot;
    return out.valid;
}

// ===========================================================================
// CodexUsageItem
// ===========================================================================
CodexUsageItem::CodexUsageItem(Kind kind, CodexAppServerClient& client)
    : m_kind(kind), m_client(client) {
    if (kind == Kind::Primary5h) {
        m_label = L"5H:";
        m_value = L"--%";
    } else {
        m_label = L"7D:";
        m_value = L"--%";
    }
}

const wchar_t* CodexUsageItem::GetItemName() const {
    return (m_kind == Kind::Primary5h) ? L"Codex 5h\u9650\u989d" : L"Codex 7d\u9650\u989d";
}

const wchar_t* CodexUsageItem::GetItemId() const {
    return (m_kind == Kind::Primary5h) ? L"codex5hLimitRem" : L"codex7dLimitRem";
}

const wchar_t* CodexUsageItem::GetItemLableText() const {
    return m_label.c_str();
}

const wchar_t* CodexUsageItem::GetItemValueText() const {
    return m_value.c_str();
}

const wchar_t* CodexUsageItem::GetItemValueSampleText() const {
    return L"100%";
}

int CodexUsageItem::IsDrawResourceUsageGraph() const {
    return 0;  // custom draw handles the bar; don't double-draw
}

float CodexUsageItem::GetResourceUsageGraphValue() const {
    // Graph shows usage fraction. 0..1.
    if (m_graphUsed < 0) return 0.0f;
    return m_graphUsed / 100.0f;
}

int CodexUsageItem::OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) {
    if (type == MT_LCLICKED || type == MT_DBCLICKED) {
        m_client.TriggerRefresh();
        return 1;
    }
    return 0;
}

void CodexUsageItem::UpdateFromSnapshot(const CodexUsageSnapshot& snap) {
    m_graphUsed = -1;
    m_remaining = -1;
    if (m_kind == Kind::Primary5h) {
        if (snap.primaryRemaining >= 0) {
            wchar_t buf[16];
            swprintf_s(buf, L"%d%%", snap.primaryRemaining);
            m_value = buf;
            m_graphUsed = snap.primaryUsed;
            m_remaining = snap.primaryRemaining;
        } else {
            m_value = L"--%";
        }
    } else {
        if (snap.weeklyRemaining >= 0) {
            wchar_t buf[16];
            swprintf_s(buf, L"%d%%", snap.weeklyRemaining);
            m_value = buf;
            m_graphUsed = snap.weeklyUsed;
            m_remaining = snap.weeklyRemaining;
        } else {
            m_value = L"--%";
        }
    }
}

// ---------------------------------------------------------------------------
// Custom draw: a horizontal progress bar showing remaining percent, colored
// by threshold (green >=80, yellow 30..79, red <30), plus the numeric label.
// ---------------------------------------------------------------------------
bool CodexUsageItem::IsCustomDraw() const {
    return true;
}

// Fixed bar pixel width (at 96 DPI) so the bar never changes size when
// the numeric value changes between e.g. "5%" and "100%".
static const int kBarWidth = 48;

int CodexUsageItem::GetItemWidth() const {
    // "5H:" label ~22px + 4 gap + bar 48 = 74
    return 74;
}

int CodexUsageItem::GetItemWidthEx(void* hDC) const {
    HDC dc = static_cast<HDC>(hDC);
    if (!dc) return GetItemWidth();
    SIZE labelSz{};
    GetTextExtentPoint32W(dc, m_label.c_str(), static_cast<int>(m_label.size()), &labelSz);
    int labelW = (labelSz.cx > 0) ? labelSz.cx : 22;
    return labelW + 4 + kBarWidth;
}

void CodexUsageItem::DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode) {
    HDC dc = static_cast<HDC>(hDC);
    if (!dc) return;

    int savedDC = SaveDC(dc);
    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, GetCurrentObject(dc, OBJ_FONT)));

    // ---- Measure label text ----
    SIZE labelSz{};
    GetTextExtentPoint32W(dc, m_label.c_str(), static_cast<int>(m_label.size()), &labelSz);
    int labelW = (labelSz.cx > 0) ? labelSz.cx : 22;
    int textH = labelSz.cy;
    int labelY = y + (h - textH) / 2;

    // ---- Bar geometry ----
    int barX = x + labelW + 4;
    int barMaxW = kBarWidth;
    if (barX + barMaxW > x + w) barMaxW = (x + w) - barX;
    if (barMaxW < 16) barMaxW = 16;

    int barH = h - 2;
    if (barH < 14) barH = 14;
    if (barH > 16) barH = 16;
    int barY = y + (h - barH) / 2;
    int radius = 3;  // slight corner rounding

    // ---- Colors ----
    COLORREF remainColor, remainTextColor, usedColor, usedTextColor;

    if (dark_mode) {
        usedColor = RGB(70, 70, 72);
        usedTextColor = RGB(170, 170, 170);
    } else {
        usedColor = RGB(205, 205, 208);
        usedTextColor = RGB(95, 95, 95);
    }

    if (m_remaining >= 80) {
        remainColor = RGB(0x2E, 0xC4, 0x6A);
        remainTextColor = RGB(0xFF, 0xFF, 0xFF);
    } else if (m_remaining >= 30) {
        remainColor = RGB(0xF1, 0xC4, 0x0F);
        remainTextColor = RGB(0x33, 0x33, 0x33);
    } else if (m_remaining >= 0) {
        remainColor = RGB(0xE5, 0x3E, 0x3E);
        remainTextColor = RGB(0xFF, 0xFF, 0xFF);
    } else {
        remainColor = dark_mode ? RGB(80, 80, 80) : RGB(180, 180, 180);
        remainTextColor = dark_mode ? RGB(160, 160, 160) : RGB(120, 120, 120);
    }

    // ---- Compute remaining fill width ----
    int remainW = 0;
    if (m_remaining >= 0) {
        remainW = barMaxW * m_remaining / 100;
        if (remainW > barMaxW) remainW = barMaxW;
        if (remainW < 0) remainW = 0;
    }
    int remainX = barX + barMaxW - remainW;

    // ================================================================
    // GDI+ anti-aliased bar drawing
    // ================================================================
    using namespace Gdiplus;
    Graphics graphics(dc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    auto toColor = [](COLORREF c) -> Color {
        return Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
    };

    // Build the pill path once.
    GraphicsPath pillPath;
    MakeRoundRectPath(pillPath, barX, barY, barMaxW, barH, radius);

    // 1. Fill the entire pill with the "used" (consumed) color.
    SolidBrush usedBrush(toColor(usedColor));
    graphics.FillPath(&usedBrush, &pillPath);

    // 2. Fill the remaining portion (right side), clipped to the pill.
    if (remainW > 0) {
        graphics.SetClip(&pillPath);
        SolidBrush remainBrush(toColor(remainColor));
        Rect remainRect(remainX, barY, remainW + 1, barH);
        graphics.FillRectangle(&remainBrush, remainRect);
        graphics.ResetClip();
    }

    // 3. Draw the pill outline (anti-aliased).
    Color outlineColor = dark_mode ? Color(255, 35, 35, 35) : Color(255, 165, 165, 165);
    Pen outlinePen(outlineColor, 1.0f);
    graphics.DrawPath(&outlinePen, &pillPath);

    // ================================================================
    // Draw text (label + percentage) using GDI for crisp font rendering
    // ================================================================
    COLORREF labelColor = dark_mode ? RGB(210, 210, 210) : RGB(80, 80, 80);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, labelColor);
    TextOutW(dc, x, labelY, m_label.c_str(), static_cast<int>(m_label.size()));

    // Percentage text centered on the bar.
    std::wstring valStr = (m_remaining >= 0) ? m_value : L"--%";
    SIZE valSz{};
    GetTextExtentPoint32W(dc, valStr.c_str(), static_cast<int>(valStr.size()), &valSz);
    int valX = barX + (barMaxW - valSz.cx) / 2;
    int valY = barY + (barH - valSz.cy) / 2;
    int textCenterX = remainX;  // boundary between used and remaining

    // Right half text (on remaining color).
    if (remainW > 0) {
        HRGN rgnRight = CreateRectRgn(textCenterX, barY, barX + barMaxW + 1, barY + barH + 1);
        SelectClipRgn(dc, rgnRight);
        SetTextColor(dc, remainTextColor);
        TextOutW(dc, valX, valY, valStr.c_str(), static_cast<int>(valStr.size()));
        SelectClipRgn(dc, nullptr);
        DeleteObject(rgnRight);
    }
    // Left half text (on used color).
    if (remainW < barMaxW) {
        HRGN rgnLeft = CreateRectRgn(barX, barY, textCenterX, barY + barH + 1);
        SelectClipRgn(dc, rgnLeft);
        SetTextColor(dc, usedTextColor);
        TextOutW(dc, valX, valY, valStr.c_str(), static_cast<int>(valStr.size()));
        SelectClipRgn(dc, nullptr);
        DeleteObject(rgnLeft);
    }

    SelectObject(dc, oldFont);
    RestoreDC(dc, savedDC);
}

// ===========================================================================
// CodexUsagePlugin
// ===========================================================================
CodexUsagePlugin::CodexUsagePlugin()
    : m_primaryItem(CodexUsageItem::Kind::Primary5h, m_client),
      m_weeklyItem(CodexUsageItem::Kind::Weekly7d, m_client) {}

CodexUsagePlugin& CodexUsagePlugin::Instance() {
    static CodexUsagePlugin instance;
    return instance;
}

IPluginItem* CodexUsagePlugin::GetItem(int index) {
    switch (index) {
        case 0: return &m_primaryItem;
        case 1: return &m_weeklyItem;
        default: return nullptr;
    }
}

void CodexUsagePlugin::DataRequired() {
    // Backwards-compat: if the host never called OnInitialize (API < 7),
    // lazily start the background client on first poll.
    m_client.EnsureStarted();

    // Called on the main thread every poll cycle; cheaply copy cached values.
    CodexUsageSnapshot snap;
    m_client.GetSnapshot(snap);
    m_primaryItem.UpdateFromSnapshot(snap);
    m_weeklyItem.UpdateFromSnapshot(snap);

    // Refresh tooltip text.
    if (snap.valid) {
        std::wostringstream ss;
        ss << L"Codex \u7528\u91cf";
        if (snap.primaryRemaining >= 0)
            ss << L"\n5h \u5269\u4f59: " << snap.primaryRemaining << L"%";
        if (!snap.primaryResetsAtLocal.empty())
            ss << L" (\u91cd\u7f6e " << Utf8ToWide(snap.primaryResetsAtLocal) << L")";
        if (snap.weeklyRemaining >= 0)
            ss << L"\n7d \u5269\u4f59: " << snap.weeklyRemaining << L"%";
        if (!snap.weeklyResetsAtLocal.empty())
            ss << L" (\u91cd\u7f6e " << Utf8ToWide(snap.weeklyResetsAtLocal) << L")";
        if (snap.resetCreditsAvailable >= 0)
            ss << L"\n\u91cd\u7f6e\u989d\u5ea6: " << snap.resetCreditsAvailable;
        m_tooltip = ss.str();
    } else {
        m_tooltip = L"Codex \u7528\u91cf\u6682\u4e0d\u53ef\u7528";
        if (!snap.lastError.empty())
            m_tooltip += L"\n" + Utf8ToWide(snap.lastError);
    }
}

const wchar_t* CodexUsagePlugin::GetInfo(PluginInfoIndex index) {
    switch (index) {
        case TMI_NAME:        return L"Codex Usage";
        case TMI_DESCRIPTION: return L"\u663e\u793a Codex 5\u5c0f\u65f6/\u6bcf\u5468\u9650\u989d\u5269\u4f59\u767e\u5206\u6bd4";
        case TMI_AUTHOR:      return L"Codex Usage Monitor";
        case TMI_COPYRIGHT:   return L"MIT";
        case TMI_VERSION:     return L"1.0.0";
        case TMI_URL:         return L"https://github.com/zhongyang219/TrafficMonitor";
        default:              return L"";
    }
}

const wchar_t* CodexUsagePlugin::GetTooltipInfo() {
    return m_tooltip.c_str();
}

void CodexUsagePlugin::OnInitialize(ITrafficMonitor* pApp) {
    m_app = pApp;
    m_client.EnsureStarted();
}

void CodexUsagePlugin::OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) {
    if (index == EI_CONFIG_DIR && data) {
        LoadConfig(std::wstring(data));
    }
}

void CodexUsagePlugin::LoadConfig(const std::wstring& configDir) {
    m_configDir = configDir;
    std::wstring ini = configDir;
    if (!ini.empty() && ini.back() != L'\\') ini.push_back(L'\\');
    ini += L"codex_usage.ini";

    int v = GetPrivateProfileIntW(L"settings", L"pollIntervalSec", 60, ini.c_str());
    if (v < 15) v = 15;
    if (v > 3600) v = 3600;
    m_pollIntervalSec = v;
    m_pollIntervalMs.store(v * 1000);
    m_client.SetPollIntervalMs(v * 1000);
}

void CodexUsagePlugin::SaveConfig() const {
    if (m_configDir.empty()) return;
    std::wstring ini = m_configDir;
    if (!ini.empty() && ini.back() != L'\\') ini.push_back(L'\\');
    ini += L"codex_usage.ini";
    wchar_t buf[16];
    swprintf_s(buf, L"%d", m_pollIntervalSec);
    WritePrivateProfileStringW(L"settings", L"pollIntervalSec", buf, ini.c_str());
}

int CodexUsagePlugin::GetCommandCount() {
    return 1;
}

const wchar_t* CodexUsagePlugin::GetCommandName(int command_index) {
    if (command_index == 0) return L"\u7acb\u5373\u5237\u65b0 Codex \u7528\u91cf";
    return nullptr;
}

void CodexUsagePlugin::OnPluginCommand(int command_index, void* hWnd, void* para) {
    if (command_index == 0) {
        m_client.TriggerRefresh();
    }
    (void)hWnd; (void)para;
}

ITMPlugin::OptionReturn CodexUsagePlugin::ShowOptionsDialog(void* hParent) {
    SettingsDialogState st;
    st.pollIntervalSec = m_pollIntervalSec;
    std::vector<BYTE> tpl = BuildSettingsDlgTemplate();
    INT_PTR ret = DialogBoxIndirectParamW(
        static_cast<HINSTANCE>(g_hModule),
        reinterpret_cast<LPCDLGTEMPLATEW>(tpl.data()),
        static_cast<HWND>(hParent),
        SettingsDlgProc,
        reinterpret_cast<LPARAM>(&st));
    if (ret == IDOK && st.pollIntervalSec != m_pollIntervalSec) {
        m_pollIntervalSec = st.pollIntervalSec;
        m_pollIntervalMs.store(st.pollIntervalSec * 1000);
        m_client.SetPollIntervalMs(st.pollIntervalSec * 1000);
        SaveConfig();
        return ITMPlugin::OR_OPTION_CHANGED;
    }
    return ITMPlugin::OR_OPTION_UNCHANGED;
}

void CodexUsagePlugin::EnsureIcon() {
    if (m_icon) return;
    // Load the embedded ChatGPT .ico resource. Windows automatically picks
    // the best-fitting sub-image (16x16 for small-icon contexts like the
    // plugin manager list and context menus), so it stays crisp and small.
    HINSTANCE hInst = static_cast<HINSTANCE>(g_hModule);
    if (!hInst) hInst = GetModuleHandleW(nullptr);
    HICON icon = static_cast<HICON>(LoadImageW(
        hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    if (icon) m_icon = icon;
}

void* CodexUsagePlugin::GetPluginIcon() {
    EnsureIcon();
    return m_icon;
}

void* CodexUsagePlugin::GetCommandIcon(int command_index) {
    if (command_index == 0) {
        EnsureIcon();
        return m_icon;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Exported entry point.
// ---------------------------------------------------------------------------
ITMPlugin* TMPluginGetInstance() {
    return &CodexUsagePlugin::Instance();
}
