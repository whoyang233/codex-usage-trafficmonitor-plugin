#pragma once
#include "mini_json.hpp"

#include <cmath>
#include <ctime>
#include <limits>
#include <string>

// ---------------------------------------------------------------------------
// Cached, thread-safe snapshot of Codex usage data fetched from app-server.
// ---------------------------------------------------------------------------
struct CodexUsageSnapshot {
    bool valid = false;
    std::string lastError;

    // Percent values are 0..100, or -1 when unknown.
    // primary* is the logical 5h item; weekly* is the logical 7d item,
    // regardless of which app-server slot carries each window.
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
    bool hasPrimaryWindow = false; // Includes a reported 5h window with unknown usage.
    std::string planType;
    std::string accountType;
};

namespace codex_usage_detail {

inline std::string FormatLocalTime(time_t epoch) {
    if (epoch <= 0) return std::string();
    struct tm tmv {};
    if (localtime_s(&tmv, &epoch) != 0) return std::string();
    char buf[64];
    std::strftime(buf, sizeof(buf), "%m-%d %H:%M", &tmv);
    return buf;
}

// Explicit durations take precedence over primary/secondary positions.
// Older servers may omit the duration; retain their historical slot mapping.
inline int WindowKind(const mini_json::Value* window, int legacyKind) {
    if (!window || !window->is_object()) return 0;
    const auto* used = window->find("usedPercent");
    if (!used || !used->is_number() || !std::isfinite(used->num)) return 0;
    const auto* duration = window->find("windowDurationMins");
    if (!duration || duration->is_null()) return legacyKind;
    if (!duration->is_number()) return 0;
    if (duration->num == 300) return 1;
    if (duration->num == 10080) return 2;
    return 0;
}

inline bool HasUsage(const mini_json::Value* bucket) {
    return bucket && bucket->is_object() &&
        (WindowKind(bucket->find("primary"), 1) != 0 ||
         WindowKind(bucket->find("secondary"), 2) != 0);
}

inline const mini_json::Value* SelectCodexLimit(const mini_json::Value& response) {
    const auto* buckets = response.find("rateLimitsByLimitId");
    if (buckets && buckets->is_object()) {
        const auto* codex = buckets->find("codex");
        if (HasUsage(codex)) return codex;
    }
    // Empty/null/unusable maps must not hide a valid legacy response.
    // Never substitute an arbitrary model-specific bucket for Codex usage.
    const auto* legacy = response.find("rateLimits");
    if (HasUsage(legacy)) {
        const auto* id = legacy->find("limitId");
        if (!id || id->is_null() || id->as_string() == "codex") return legacy;
    }
    return nullptr;
}

inline void ReadWindow(const mini_json::Value* window, int legacyKind,
                       CodexUsageSnapshot& snapshot) {
    const int kind = WindowKind(window, legacyKind);
    if (kind == 0) return;
    int& used = kind == 1 ? snapshot.primaryUsed : snapshot.weeklyUsed;
    int& remaining = kind == 1 ? snapshot.primaryRemaining : snapshot.weeklyRemaining;
    int& mins = kind == 1 ? snapshot.primaryWindowMins : snapshot.weeklyWindowMins;
    std::string& resets = kind == 1 ? snapshot.primaryResetsAtLocal : snapshot.weeklyResetsAtLocal;
    if (used >= 0) return; // Do not overwrite the same duration with another slot.
    double percent = window->find("usedPercent")->num;
    percent = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    used = static_cast<int>(percent + 0.5);
    remaining = 100 - used;
    const auto* duration = window->find("windowDurationMins");
    if (duration && duration->is_number()) mins = static_cast<int>(duration->num);
    const auto* epoch = window->find("resetsAt");
    if (epoch && epoch->is_number() && std::isfinite(epoch->num) && epoch->num > 0 &&
        epoch->num < static_cast<double>((std::numeric_limits<time_t>::max)()))
        resets = FormatLocalTime(static_cast<time_t>(epoch->num));
}

} // namespace codex_usage_detail

inline CodexUsageSnapshot ParseCodexUsageResponse(const mini_json::Value& accountResponse,
                                                  const mini_json::Value& usageResponse) {
    CodexUsageSnapshot snapshot;
    if (const auto* account = accountResponse.find("account")) {
        if (const auto* type = account->find("type")) snapshot.accountType = type->as_string();
        if (const auto* plan = account->find("planType")) snapshot.planType = plan->as_string();
    }
    const auto* limit = codex_usage_detail::SelectCodexLimit(usageResponse);
    if (limit) {
        for (const char* slot : {"primary", "secondary"}) {
            const auto* window = limit->find(slot);
            if (!window || !window->is_object()) continue;
            const auto* duration = window->find("windowDurationMins");
            if ((duration && duration->is_number() && duration->num == 300) ||
                ((!duration || duration->is_null()) && std::string(slot) == "primary"))
                snapshot.hasPrimaryWindow = true;
        }
        codex_usage_detail::ReadWindow(limit->find("primary"), 1, snapshot);
        codex_usage_detail::ReadWindow(limit->find("secondary"), 2, snapshot);
        if (const auto* plan = limit->find("planType")) {
            if (!plan->as_string().empty()) snapshot.planType = plan->as_string();
        }
        if (const auto* credits = limit->find("credits")) {
            if (const auto* hasCredits = credits->find("hasCredits"))
                snapshot.hasCredits = hasCredits->as_bool(false);
        }
    }
    if (const auto* credits = usageResponse.find("rateLimitResetCredits")) {
        if (const auto* available = credits->find("availableCount")) {
            if (available->is_number() && std::isfinite(available->num) && available->num >= 0 &&
                available->num <= (std::numeric_limits<int>::max)())
                snapshot.resetCreditsAvailable = static_cast<int>(available->num);
        }
    }
    snapshot.valid = snapshot.primaryUsed >= 0 || snapshot.weeklyUsed >= 0;
    if (!snapshot.valid) snapshot.lastError = "no Codex 5h/7d usage windows available";
    return snapshot;
}

// Only a successful weekly-only response can collapse the 5h row.
// Authentication/network failures and unknown plans keep both placeholders.
inline bool UseWeeklyOnlyLayout(const CodexUsageSnapshot& snapshot) {
    if (!snapshot.valid || snapshot.primaryRemaining >= 0 ||
        snapshot.hasPrimaryWindow || snapshot.weeklyRemaining < 0) return false;
    const auto& plan = snapshot.planType;
    return plan == "pro" || plan == "prolite" || plan == "promax" ||
        plan == "team" || plan == "business" || plan == "self_serve_business_prolite" ||
        plan == "self_serve_business_usage_based" || plan == "enterprise" ||
        plan == "ent26" || plan == "enterprise_cbp_automation" ||
        plan == "enterprise_cbp_usage_based" || plan == "edu_pro";
}
