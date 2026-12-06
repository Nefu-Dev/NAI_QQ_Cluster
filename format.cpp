// ============================================================================
// format.cpp — TwoLineFormatter
// ============================================================================
#include "format.h"
#include "utils.h"
#include "NAI_QQ_Cluster.h"

namespace nai {

std::string TwoLineEntry::to_string() const {
    return marker + "\n" + content;
}

std::string TwoLineFormatter::persona_line(const std::string& t) {
    return std::string("【") + kPersonaMarker + "】" + fold_single_line(t);
}
std::string TwoLineFormatter::summary_line(const std::string& t) {
    return std::string("【") + kSummaryMarker + "】" + fold_single_line(t);
}
std::string TwoLineFormatter::user_line(const std::string& t) {
    return std::string("【") + kUserMarker + "】\n" + fold_single_line(t);
}
std::string TwoLineFormatter::assistant_line(const std::string& t, bool scheduled) {
    std::string marker = std::string("【") + kAssistantMarker +
                         (scheduled ? (":" + std::string(kScheduledTag)) : "") + "】";
    return marker + "\n" + fold_single_line(t);
}

std::string TwoLineFormatter::fold_single_line(const std::string& text) {
    std::string out = StringUtils::replace_all(text, "\r\n", " ");
    out = StringUtils::replace_all(out, "\n", " ");
    out = StringUtils::replace_all(out, "\r", " ");
    return StringUtils::trim(out);
}

std::string TwoLineFormatter::build_context(const std::string& persona,
                                            const std::string& summary,
                                            const std::vector<TwoLineEntry>& turns) {
    std::string ctx;
    ctx.reserve(2048);
    if (!persona.empty()) { ctx += persona_line(persona); ctx += "\n"; }
    if (!summary.empty()) { ctx += summary_line(summary); ctx += "\n"; }
    for (const auto& e : turns) {
        ctx += e.marker + "\n" + fold_single_line(e.content) + "\n";
    }
    // Trim the trailing newline for a clean single user.content string.
    if (!ctx.empty() && ctx.back() == '\n') ctx.pop_back();
    return ctx;
}

std::vector<TwoLineEntry> TwoLineFormatter::parse_context(const std::string& context) {
    std::vector<TwoLineEntry> turns;
    std::vector<std::string> lines = StringUtils::split_lines(context);
    // Iterate in pairs: marker line followed by content line.
    for (size_t i = 0; i + 1 < lines.size(); i += 2) {
        const std::string& marker = lines[i];
        const std::string& content = lines[i + 1];
        TwoLineEntry e;
        if (StringUtils::starts_with(marker, std::string("【") + kUserMarker + "】")) {
            e.kind = EntryKind::User; e.marker = std::string("【") + kUserMarker + "】";
        } else if (StringUtils::starts_with(marker, std::string("【") + kSummaryMarker + "】")) {
            e.kind = EntryKind::Summary; e.marker = std::string("【") + kSummaryMarker + "】";
        } else if (StringUtils::starts_with(marker, std::string("【") + kPersonaMarker + "】")) {
            e.kind = EntryKind::Persona; e.marker = std::string("【") + kPersonaMarker + "】";
        } else if (StringUtils::starts_with(marker, std::string("【") + kAssistantMarker)) {
            if (marker.find(kScheduledTag) != std::string::npos) {
                e.kind = EntryKind::Scheduled;
                e.marker = std::string("【") + kAssistantMarker + kScheduledTag + "】";
            } else {
                e.kind = EntryKind::Assistant;
                e.marker = std::string("【") + kAssistantMarker + "】";
            }
        } else {
            // Unknown marker line — skip both lines (cannot pair safely).
            --i; continue;
        }
        e.content = content;
        if (e.kind == EntryKind::User || e.kind == EntryKind::Assistant ||
            e.kind == EntryKind::Scheduled) {
            turns.push_back(std::move(e));
        }
    }
    return turns;
}

} // namespace nai
