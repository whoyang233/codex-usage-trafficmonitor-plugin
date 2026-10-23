#include "CodexUsagePlugin.h"

#include <chrono>
#include <iostream>
#include <fstream>
#include <filesystem>
#include <stdexcept>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

mini_json::Value Json(const std::string& text) {
    mini_json::Value value;
    Check(mini_json::parse(text, value), "invalid test JSON");
    return value;
}

CodexUsageSnapshot Parse(const std::string& text, const char* plan = "pro") {
    const auto account = Json(std::string("{\"account\":{\"type\":\"chatgpt\",\"planType\":\"") + plan + "\"}}");
    return ParseCodexUsageResponse(account, Json(text));
}

void CheckRemaining(const CodexUsageSnapshot& snapshot, int fiveHour, int weekly) {
    Check(snapshot.primaryRemaining == fiveHour, "incorrect 5h remaining");
    Check(snapshot.weeklyRemaining == weekly, "incorrect weekly remaining");
    Check(snapshot.valid == (fiveHour >= 0 || weekly >= 0), "incorrect validity");
    CodexAppServerClient client;
    CodexUsageItem five(CodexUsageItem::Kind::Primary5h, client);
    CodexUsageItem week(CodexUsageItem::Kind::Weekly7d, client);
    five.UpdateFromSnapshot(snapshot);
    week.UpdateFromSnapshot(snapshot);
    const auto value = [](int remaining) {
        return remaining < 0 ? std::wstring(L"--%") : std::to_wstring(remaining) + L"%";
    };
    Check(five.GetItemValueText() == value(fiveHour), "incorrect 5h display");
    Check(week.GetItemValueText() == value(weekly), "incorrect weekly display");
    const auto unknown = CodexUsageSnapshot{};
    five.UpdateFromSnapshot(unknown);
    week.UpdateFromSnapshot(unknown);
    Check(std::wstring(five.GetItemValueText()) == L"--%", "stale 5h display");
    Check(std::wstring(week.GetItemValueText()) == L"--%", "stale weekly display");
}

void CompatibilityTests() {
    // Observed Pro Lite response: only a weekly window, in the primary slot.
    const std::string weekly = R"({"limitId":"codex","primary":{"usedPercent":1,"windowDurationMins":10080,"resetsAt":1792575753},"secondary":null})";
    for (const char* plan : {"pro", "prolite", "promax", "plus"}) {
        const auto snapshot = Parse("{\"rateLimitsByLimitId\":{\"codex\":" + weekly + "}}", plan);
        CheckRemaining(snapshot, -1, 99);
        Check(snapshot.weeklyWindowMins == 10080, "lost weekly duration");
        Check(!snapshot.weeklyResetsAtLocal.empty(), "lost weekly reset time");
        Check(snapshot.primaryResetsAtLocal.empty(), "weekly reset assigned to 5h");
    }

    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":25,"windowDurationMins":300},"secondary":{"usedPercent":42,"windowDurationMins":10080}}})"), 75, 58);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":42,"windowDurationMins":10080},"secondary":{"usedPercent":25,"windowDurationMins":300}}})"), 75, 58);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":25},"secondary":{"usedPercent":42,"windowDurationMins":null}}})"), 75, 58);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":0,"windowDurationMins":300},"secondary":null}})"), 100, -1);

    for (const char* map : {"{}", "null", R"({"codex":null})", R"({"codex":{"primary":null}})", R"({"codex_other":{"primary":{"usedPercent":90,"windowDurationMins":300}}})"}) {
        CheckRemaining(Parse("{\"rateLimitsByLimitId\":" + std::string(map) + ",\"rateLimits\":" + weekly + "}"), -1, 99);
    }
    CheckRemaining(Parse(R"({"rateLimitsByLimitId":{"codex_other":{"primary":{"usedPercent":90,"windowDurationMins":300}},"codex":{"primary":{"usedPercent":5,"windowDurationMins":300}}},"rateLimits":{"primary":{"usedPercent":80,"windowDurationMins":300}}})"), 95, -1);
    CheckRemaining(Parse(R"({"rateLimitsByLimitId":{"codex_other":{"primary":{"usedPercent":90,"windowDurationMins":300}}}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"limitId":"codex_other","primary":{"usedPercent":90,"windowDurationMins":300}}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":null,"windowDurationMins":300},"secondary":{"windowDurationMins":10080}}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":"25","windowDurationMins":300},"secondary":false}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":25,"windowDurationMins":60},"secondary":{"usedPercent":25,"windowDurationMins":"10080"}}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":-1,"windowDurationMins":300},"secondary":{"usedPercent":1e308,"windowDurationMins":10080}}})"), 100, 0);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":1e309,"windowDurationMins":300}}})"), -1, -1);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":1,"windowDurationMins":10080},"secondary":{"usedPercent":50,"windowDurationMins":10080}}})"), -1, 99);
    CheckRemaining(Parse(R"({"rateLimits":{"primary":{"usedPercent":24.6,"windowDurationMins":300}}})"), 75, -1);

    const auto metadata = ParseCodexUsageResponse(Json("{}"), Json(R"({"rateLimits":{"primary":{"usedPercent":1,"windowDurationMins":10080,"resetsAt":null},"planType":"prolite","credits":{"hasCredits":true}},"rateLimitResetCredits":{"availableCount":2}})"));
    CheckRemaining(metadata, -1, 99);
    Check(metadata.planType == "prolite", "missing bucket plan metadata");
    Check(metadata.hasCredits && metadata.resetCreditsAvailable == 2, "lost credits metadata");
    Check(metadata.weeklyResetsAtLocal.empty(), "null reset converted to time");
    Check(Parse(R"({"rateLimits":{},"rateLimitResetCredits":{"availableCount":true}})").resetCreditsAvailable == -1, "boolean credit count accepted");
    CheckRemaining(Parse("{}"), -1, -1);
}

struct Surface {
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    HFONT font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = nullptr;
    void* pixels = nullptr;
    int width, height;
    Surface(int w, int h) : width(w), height(h) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        Check(dc && bitmap && font, "offscreen drawing surface failed");
        oldBitmap = SelectObject(dc, bitmap);
        oldFont = SelectObject(dc, font);
    }
    ~Surface() {
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
        DeleteObject(font);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    void Clear(COLORREF color) {
        RECT rect{0, 0, width, height};
        HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc, &rect, brush);
        DeleteObject(brush);
    }
};

CodexUsageSnapshot WeeklySnapshot(const char* plan = "pro") {
    return Parse(R"({"rateLimits":{"primary":{"usedPercent":50,"windowDurationMins":10080},"secondary":null}})", plan);
}

void UsageCacheTests() {
    CodexUsageSnapshotCache cache;
    CodexUsageSnapshot timeout;
    timeout.lastError = "rateLimits/read: timeout";
    cache.Update(timeout);
    Check(!cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == -1,
          "empty cache invented a successful quota");
    Check(cache.Snapshot().lastError == timeout.lastError, "initial failure has no error");

    auto good = WeeklySnapshot("prolite");
    good.weeklyResetsAtLocal = "10-30 12:00";
    good.resetCreditsAvailable = 2;
    good.hasCredits = true;
    cache.Update(good);
    cache.Update(timeout);
    const auto& retained = cache.Snapshot();
    Check(retained.valid && retained.weeklyRemaining == good.weeklyRemaining &&
          retained.weeklyUsed == good.weeklyUsed && retained.primaryRemaining == -1,
          "first timeout replaced the last successful usage");
    Check(retained.planType == good.planType && retained.accountType == good.accountType &&
          retained.weeklyWindowMins == good.weeklyWindowMins &&
          retained.weeklyResetsAtLocal == good.weeklyResetsAtLocal &&
          retained.resetCreditsAvailable == 2 && retained.hasCredits && retained.lastError.empty(),
          "first timeout changed tooltip or metadata");
    CodexAppServerClient client;
    CodexUsageItem item(CodexUsageItem::Kind::Adaptive, client);
    for (int redraw = 0; redraw < 20; ++redraw) {
        item.UpdateFromSnapshot(cache.Snapshot());
        Check(std::wstring(item.GetItemValueText()) == L"50%" && item.GetItemWidth() == 48,
              "redrawing cached usage changed the weekly-only display");
    }

    // A different failure category still belongs to the same failure streak.
    const auto empty = Parse("{}");
    cache.Update(empty);
    Check(!cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == -1 &&
          cache.Snapshot().primaryRemaining == -1 && cache.Snapshot().weeklyUsed == -1 &&
          cache.Snapshot().primaryUsed == -1, "second failure did not clear percentages");
    Check(cache.Snapshot().planType.empty() && cache.Snapshot().weeklyResetsAtLocal.empty() &&
          cache.Snapshot().resetCreditsAvailable == -1 && !cache.Snapshot().hasCredits,
          "second failure retained old tooltip metadata");
    Check(cache.Snapshot().lastError == empty.lastError, "second failure did not expose latest error");
    item.UpdateFromSnapshot(cache.Snapshot());
    Check(std::wstring(item.GetItemValueText()) == L"5H: --% 7D: --%",
          "cleared cache still draws the old quota");
    cache.Update(timeout);
    Check(!cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == -1,
          "later failures resurrected stale quota");

    // Success between failures breaks the streak and replaces the old result.
    cache.Update(good);
    cache.Update(empty);
    good.weeklyRemaining = 80;
    good.weeklyUsed = 20;
    cache.Update(good);
    cache.Update(timeout);
    Check(cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == 80,
          "success did not reset the failure streak");
    cache.Update(timeout);
    Check(!cache.Snapshot().valid, "two consecutive timeouts were not cleared");

    // Both 0% and 100% remaining are valid results and reset the failure count.
    for (int remaining : {0, 100}) {
        good.weeklyRemaining = remaining;
        good.weeklyUsed = 100 - remaining;
        cache.Update(good);
        cache.Update(empty);
        Check(cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == remaining,
              "0/100% quota was not retained through one failure");
    }

    // Invalid inputs must never leave partial display fields after clearing.
    auto malformed = good;
    malformed.valid = false;
    malformed.lastError = "initialize failed: timeout";
    cache.Update(malformed);
    Check(!cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == -1,
          "invalid response left stale numeric fields after the second failure");
    cache.Update(good);
    Check(cache.Snapshot().valid && cache.Snapshot().weeklyRemaining == 100,
          "successful recovery did not restore cleared usage");
}

void DisplayTests() {
    CodexAppServerClient client;
    CodexUsageItem item(CodexUsageItem::Kind::Adaptive, client);
    Check(std::wstring(item.GetItemId()) == L"codexUsage", "unstable adaptive item ID");
    Check(item.IsDoubleLineExclusive() == 1, "adaptive item does not occupy full height");
    for (const char* plan : {"pro", "prolite", "promax", "business", "enterprise"}) {
        auto snapshot = WeeklySnapshot(plan);
        Check(UseWeeklyOnlyLayout(snapshot), "eligible weekly-only account did not collapse");
        item.UpdateFromSnapshot(snapshot);
        Check(std::wstring(item.GetItemValueText()) == L"50%", "5h placeholder still shown");
        Check(item.GetItemWidth() == 48, "weekly-only item did not shrink");
    }
    for (const char* plan : {"free", "plus", "go", "unknown", ""}) {
        Check(!UseWeeklyOnlyLayout(WeeklySnapshot(plan)), "unknown or lower plan collapsed");
    }
    auto snapshot = WeeklySnapshot();
    snapshot.valid = false;
    Check(!UseWeeklyOnlyLayout(snapshot), "error response hid the 5h placeholder");
    snapshot = WeeklySnapshot();
    snapshot.hasPrimaryWindow = true;
    Check(!UseWeeklyOnlyLayout(snapshot), "reported but unknown 5h window was hidden");
    auto unknownFive = Parse(R"({"rateLimits":{"primary":{"usedPercent":null,"windowDurationMins":300},"secondary":{"usedPercent":50,"windowDurationMins":10080}}})");
    Check(unknownFive.hasPrimaryWindow && !UseWeeklyOnlyLayout(unknownFive), "null 5h usage was mistaken for absent window");

    item.UpdateFromSnapshot(WeeklySnapshot());
    Surface surface(90, 70);
    const COLORREF sentinel = RGB(17, 23, 29);
    surface.Clear(sentinel);
    const COLORREF originalText = RGB(11, 22, 33);
    SetTextColor(surface.dc, originalText);
    item.DrawItem(surface.dc, 10, 10, 48, 40, true);
    Check(GetPixel(surface.dc, 55, 14) == RGB(0xF1, 0xC4, 0x0F), "vertical remaining fill does not start at top");
    Check(GetPixel(surface.dc, 55, 45) == RGB(80, 80, 80), "vertical fill does not end at the expected fraction");
    Check(GetPixel(surface.dc, 14, 14) == sentinel, "solid background still covers the host taskbar");
    Check(GetTextColor(surface.dc) == originalText, "drawing modified host text color");
    for (int y = 0; y < surface.height; ++y) {
        for (int x = 0; x < surface.width; ++x) {
            if (x < 10 || x >= 58 || y < 10 || y >= 50)
                Check(GetPixel(surface.dc, x, y) == sentinel, "drawing escaped its assigned rectangle");
        }
    }
    for (bool dark : {false, true}) {
        surface.Clear(RGB(30, 30, 30));
        item.SetMonochrome(true);
        item.SetLabelTextColor(RGB(255, 0, 0));
        item.SetValueTextColor(RGB(0, 255, 0));
        item.DrawItem(surface.dc, 10, 10, 48, 40, dark);
        for (int y = 10; y < 50; ++y) {
            for (int x = 10; x < 58; ++x) {
                const COLORREF pixel = GetPixel(surface.dc, x, y);
                Check(GetRValue(pixel) == GetGValue(pixel) && GetGValue(pixel) == GetBValue(pixel), "monochrome drawing contains color");
            }
        }
    }
    item.SetLabelTextColor(RGB(255, 255, 255));
    item.SetValueTextColor(RGB(255, 255, 255));
    for (int remaining : {0, 100}) {
        snapshot = WeeklySnapshot();
        snapshot.weeklyRemaining = remaining;
        item.UpdateFromSnapshot(snapshot);
        surface.Clear(RGB(30, 30, 30));
        item.DrawItem(surface.dc, 10, 10, 48, 40, true);
        const COLORREF expected = remaining == 0 ? RGB(80, 80, 80) : RGB(200, 200, 200);
        Check(GetPixel(surface.dc, 55, 14) == expected && GetPixel(surface.dc, 55, 45) == expected, "0/100% full-height rendering incorrect");
    }
    snapshot.primaryRemaining = 75;
    snapshot.hasPrimaryWindow = true;
    item.UpdateFromSnapshot(snapshot);
    Check(item.GetItemWidth() == 74 && std::wstring(item.GetItemValueText()).find(L"5H: 75%") != std::wstring::npos, "5h row did not return when available");
    item.UpdateFromSnapshot(CodexUsageSnapshot{});
    Check(std::wstring(item.GetItemValueText()) == L"5H: --% 7D: --%", "account error retained old quota");
    item.DrawItem(surface.dc, 5, 5, 1, 1, true);
    item.DrawItem(surface.dc, 5, 5, 0, 0, true);
    CodexUsagePlugin plugin;
    Check(plugin.GetItem(0) != nullptr && plugin.GetItem(1) == nullptr, "obsolete display items still registered");
    // Only generated test files are written; real TrafficMonitor settings are untouched.
    const auto configDir = std::filesystem::current_path() /
        (L"codex-display-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    Check(std::filesystem::create_directory(configDir), "temporary config directory failed");
    const auto ini = configDir / L"codex_usage.ini";
    plugin.OnExtenedInfo(ITMPlugin::EI_CONFIG_DIR, configDir.c_str());
    Check(plugin.IsCommandChecked(1) == 0, "monochrome is not optional by default");
    plugin.OnPluginCommand(1, nullptr, nullptr);
    Check(plugin.IsCommandChecked(1) == 1, "monochrome menu state not updated");
    Check(GetPrivateProfileIntW(L"settings", L"monochrome", -1, ini.c_str()) == 1, "monochrome setting not saved");
    CodexUsagePlugin reloaded;
    reloaded.OnExtenedInfo(ITMPlugin::EI_CONFIG_DIR, configDir.c_str());
    Check(reloaded.IsCommandChecked(1) == 1, "monochrome setting not restored");
    reloaded.OnPluginCommand(1, nullptr, nullptr);
    Check(GetPrivateProfileIntW(L"settings", L"monochrome", -1, ini.c_str()) == 0, "monochrome setting not disabled");
    Check(GetPrivateProfileIntW(L"settings", L"pollIntervalSec", -1, ini.c_str()) == 60, "display setting changed polling interval");
    DeleteFileW(ini.c_str());
    RemoveDirectoryW(configDir.c_str());

}

void SavePreview(const char* filename) {
    Surface surface(620, 170);
    surface.Clear(RGB(25, 25, 25));
    SetBkMode(surface.dc, TRANSPARENT);
    SetTextColor(surface.dc, RGB(255, 255, 255));
    CodexAppServerClient client;
    CodexUsageItem item(CodexUsageItem::Kind::Adaptive, client);
    const wchar_t* titles[] = {L"5H + 7D", L"Weekly only", L"Monochrome", L"0%", L"100%"};
    for (int i = 0; i < 5; ++i) {
        auto snapshot = WeeklySnapshot();
        snapshot.weeklyRemaining = i == 3 ? 0 : (i == 4 ? 100 : 50);
        if (i == 0) {
            snapshot.primaryRemaining = 85;
            snapshot.primaryUsed = 15;
            snapshot.hasPrimaryWindow = true;
        }
        item.SetMonochrome(i >= 2);
        item.UpdateFromSnapshot(snapshot);
        const int x = 16 + i * 120;
        TextOutW(surface.dc, x, 18, titles[i], static_cast<int>(wcslen(titles[i])));
        item.DrawItem(surface.dc, x + 8, 50, item.GetItemWidth(), 40, true);
    }
    const wchar_t* context[] = {L"↑: 37.0 KB/s", L"↓: 33.6 KB/s", L"CPU: 8 %", L"内存: 45 %"};
    TextOutW(surface.dc, 16, 118, context[0], static_cast<int>(wcslen(context[0])));
    TextOutW(surface.dc, 16, 138, context[1], static_cast<int>(wcslen(context[1])));
    TextOutW(surface.dc, 126, 118, context[2], static_cast<int>(wcslen(context[2])));
    TextOutW(surface.dc, 126, 138, context[3], static_cast<int>(wcslen(context[3])));
    auto weekly = WeeklySnapshot();
    weekly.weeklyRemaining = 94;
    item.SetMonochrome(false);
    item.UpdateFromSnapshot(weekly);
    item.DrawItem(surface.dc, 232, 114, 48, 40, true);
    GdiFlush();
    // A bitmap file keeps this preview independent of extra image libraries.
    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + surface.width * surface.height * 4;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = surface.width;
    info.biHeight = -surface.height;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    std::ofstream file(filename, std::ios::binary);
    file.write(reinterpret_cast<const char*>(&header), sizeof(header));
    file.write(reinterpret_cast<const char*>(&info), sizeof(info));
    file.write(static_cast<const char*>(surface.pixels), surface.width * surface.height * 4);
    Check(static_cast<bool>(file), "preview write failed");
}

int LiveTest() {
    auto& plugin = CodexUsagePlugin::Instance();
    auto& client = plugin.Client();
    Check(client.EnsureStarted(), "app-server failed to start");
    CodexUsageSnapshot snapshot;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    do {
        if (client.GetSnapshot(snapshot)) {
            CheckRemaining(snapshot, snapshot.primaryRemaining, snapshot.weeklyRemaining);
            Check(snapshot.primaryWindowMins == 0 || snapshot.primaryWindowMins == 300, "5h has incorrect duration");
            Check(snapshot.weeklyWindowMins == 0 || snapshot.weeklyWindowMins == 10080, "weekly has incorrect duration");
            plugin.DataRequired();
            const std::wstring tooltip = plugin.GetTooltipInfo();
            Check(tooltip.find(L"Codex") != std::wstring::npos, "missing usage tooltip");
            if (snapshot.primaryRemaining < 0)
                Check(tooltip.find(L"5h \u7a97\u53e3: \u672a\u63d0\u4f9b") != std::wstring::npos, "missing unavailable 5h explanation");
            if (snapshot.weeklyRemaining >= 0) {
                const auto text = std::to_wstring(snapshot.weeklyRemaining) + L"%";
                Check(std::wstring(plugin.GetItem(0)->GetItemValueText()).find(text) != std::wstring::npos, "incorrect live adaptive item");
                Check(tooltip.find(L"7d \u5269\u4f59: " + text) != std::wstring::npos, "incorrect live weekly tooltip");
            }
            std::cout << "Live usage passed: plan=" << snapshot.planType
                      << " 5h=" << snapshot.primaryRemaining << " weekly=" << snapshot.weeklyRemaining << '\n';
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("live quota read did not produce a valid snapshot");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--live") return LiveTest();
        CompatibilityTests();
        DisplayTests();
        UsageCacheTests();
        if (argc == 3 && std::string(argv[1]) == "--preview") SavePreview(argv[2]);
        std::cout << "All quota parsing and display compatibility tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
