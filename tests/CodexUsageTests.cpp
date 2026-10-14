#include "CodexUsagePlugin.h"

#include <chrono>
#include <iostream>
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
                Check(std::wstring(plugin.GetItem(1)->GetItemValueText()) == text, "incorrect live weekly item");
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
        std::cout << "All quota parsing and display compatibility tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
