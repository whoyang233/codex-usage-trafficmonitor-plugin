#pragma once
#include "CodexUsageParser.h"

// One update represents one completed refresh attempt. Callers serialize access.
class CodexUsageSnapshotCache {
public:
    void Update(const CodexUsageSnapshot& result) {
        if (result.valid) {
            m_snapshot = result;
            m_consecutiveFailures = 0;
            return;
        }

        if (m_consecutiveFailures < 2) ++m_consecutiveFailures;
        if (!m_snapshot.valid || m_consecutiveFailures >= 2) {
            // Clear every display field, even if an invalid response carries data.
            m_snapshot = CodexUsageSnapshot{};
            m_snapshot.lastError = result.lastError;
        }
        // The first failure preserves the entire last successful snapshot,
        // including its window layout, plan and reset-time tooltip fields.
    }

    const CodexUsageSnapshot& Snapshot() const { return m_snapshot; }

private:
    CodexUsageSnapshot m_snapshot;
    int m_consecutiveFailures = 0;
};
