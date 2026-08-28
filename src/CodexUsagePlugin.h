#pragma once
#include "PluginInterface.h"
#include "mini_json.hpp"

// HANDLE and Windows process APIs are used in private members below.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ---------------------------------------------------------------------------
// Cached, thread-safe snapshot of Codex usage data fetched from app-server.
// ---------------------------------------------------------------------------
struct CodexUsageSnapshot {
    bool valid = false;
    std::string lastError;

    // Percent values are 0..100, or -1 when unknown.
    int primaryUsed = -1;
    int primaryRemaining = -1;
    int weeklyUsed = -1;
    int weeklyRemaining = -1;

    std::string primaryResetsAtLocal;  // human-readable local time
    std::string weeklyResetsAtLocal;
    int primaryWindowMins = 0;
    int weeklyWindowMins = 0;

    int resetCreditsAvailable = -1;
    bool hasCredits = false;
    std::string planType;
    std::string accountType;
};

// ---------------------------------------------------------------------------
// Built-in client that spawns `codex app-server --stdio` and speaks the
// newline-delimited JSON-RPC protocol directly. No external service needed.
// ---------------------------------------------------------------------------
class CodexAppServerClient {
public:
    CodexAppServerClient();
    ~CodexAppServerClient();

    CodexAppServerClient(const CodexAppServerClient&) = delete;
    CodexAppServerClient& operator=(const CodexAppServerClient&) = delete;

    // Starts background poller + reader threads (idempotent, thread-safe).
    bool EnsureStarted();

    // Signals shutdown, terminates the child process and joins threads.
    void Stop();

    // Returns a copy of the latest snapshot (thread-safe).
    bool GetSnapshot(CodexUsageSnapshot& out);

    // Wakes the poller to refresh immediately.
    void TriggerRefresh();

    // Updates the poll interval (milliseconds). Takes effect on the next wait.
    void SetPollIntervalMs(int ms);

private:
    struct Pending {
        int id = 0;
        std::mutex mtx;
        std::condition_variable cv;
        mini_json::Value result;
        bool error = false;
        std::string errorMsg;
        bool done = false;
    };

    // lifecycle
    bool SpawnProcess();
    void KillProcess();
    void InvalidateProcess(const std::string& reason);

    // threads
    void ReaderLoop();
    void PollLoop();
    void DoRefresh();

    // json-rpc
    bool WriteLine(const std::string& line);
    bool SendRequest(int id, const std::string& method, const std::string& paramsJson);
    void SendNotify(const std::string& method, const std::string& paramsJson);
    bool Request(const std::string& method, const std::string& paramsJson,
                 mini_json::Value& result, std::string& err, int timeoutMs = 20000);

    // state
    std::atomic<bool> m_started{false};
    std::atomic<bool> m_stop{false};
    std::mutex m_startMutex;

    HANDLE m_hProcess = nullptr;
    HANDLE m_hProcessThread = nullptr;
    HANDLE m_hStdinWrite = nullptr;
    HANDLE m_hStdoutRead = nullptr;
    HANDLE m_hNul = nullptr;
    std::mutex m_writeMutex;
    std::atomic<bool> m_processAlive{false};
    std::atomic<bool> m_initialized{false};
    std::wstring m_codexPath;

    std::thread m_readerThread;
    std::thread m_pollerThread;
    HANDLE m_hWakeEvent = nullptr;
    std::atomic<int> m_pollIntervalMs{60 * 1000};

    std::mutex m_pendingMutex;
    std::map<int, std::shared_ptr<Pending>> m_pending;
    std::atomic<int> m_nextId{1};

    std::mutex m_snapshotMutex;
    CodexUsageSnapshot m_snapshot;
};

// ---------------------------------------------------------------------------
// A single taskbar display item backed by the shared client.
// ---------------------------------------------------------------------------
class CodexUsageItem : public IPluginItem {
public:
    enum class Kind { Primary5h, Weekly7d };

    CodexUsageItem(Kind kind, CodexAppServerClient& client);

    const wchar_t* GetItemName() const override;
    const wchar_t* GetItemId() const override;
    const wchar_t* GetItemLableText() const override;
    const wchar_t* GetItemValueText() const override;
    const wchar_t* GetItemValueSampleText() const override;
    bool IsCustomDraw() const override;
    int GetItemWidth() const override;
    int GetItemWidthEx(void* hDC) const override;
    void DrawItem(void* hDC, int x, int y, int w, int h, bool dark_mode) override;
    int IsDrawResourceUsageGraph() const override;
    float GetResourceUsageGraphValue() const override;
    int OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) override;

    // Called by the plugin on the main thread to refresh cached text.
    void UpdateFromSnapshot(const CodexUsageSnapshot& snap);

private:
    Kind m_kind;
    CodexAppServerClient& m_client;
    std::wstring m_label;
    std::wstring m_value;
    int m_graphUsed = -1;        // 0..100, used percent for the bar fill
    int m_remaining = -1;        // 0..100, remaining percent for the text label
};

// ---------------------------------------------------------------------------
// Plugin entry point: implements ITMPlugin, owns the client and items.
// ---------------------------------------------------------------------------
class CodexUsagePlugin : public ITMPlugin {
public:
    CodexUsagePlugin();
    static CodexUsagePlugin& Instance();

    // ITMPlugin
    IPluginItem* GetItem(int index) override;
    void DataRequired() override;
    const wchar_t* GetInfo(PluginInfoIndex index) override;
    const wchar_t* GetTooltipInfo() override;
    void OnInitialize(ITrafficMonitor* pApp) override;
    void OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) override;
    OptionReturn ShowOptionsDialog(void* hParent) override;
    int GetCommandCount() override;
    const wchar_t* GetCommandName(int command_index) override;
    void* GetCommandIcon(int command_index) override;
    void OnPluginCommand(int command_index, void* hWnd, void* para) override;
    void* GetPluginIcon() override;

    CodexAppServerClient& Client() { return m_client; }
    std::atomic<int>& PollIntervalMs() { return m_pollIntervalMs; }

private:
    void EnsureIcon();
    void LoadConfig(const std::wstring& configDir);
    void SaveConfig() const;

    CodexAppServerClient m_client;
    CodexUsageItem m_primaryItem;
    CodexUsageItem m_weeklyItem;
    ITrafficMonitor* m_app = nullptr;
    std::wstring m_tooltip;
    void* m_icon = nullptr;       // HICON, programmatic ChatGPT mark
    void* m_iconBmp = nullptr;   // HBITMAP backing the icon

    // User-configurable settings (persisted to ini).
    int m_pollIntervalSec = 60;          // 15..3600
    std::wstring m_configDir;
    std::atomic<int> m_pollIntervalMs{60 * 1000};
};

#ifdef __cplusplus
extern "C" {
#endif
__declspec(dllexport) ITMPlugin* TMPluginGetInstance();

#ifdef __cplusplus
}
#endif
