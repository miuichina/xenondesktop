#include "core/xenon_chat_settings.h"

#include "base/timer_rpl.h"

#include <QtCore/QDate>

namespace Core::XenonChatSettings {

base::options::toggle AnimateChatPanels({
	.id = "xenon-animate-chat-panels",
	.defaultValue = false,
});
base::options::toggle AnimateWordByWord({
	.id = "xenon-animate-word-by-word",
	.defaultValue = false,
});
base::options::toggle HideRecordButton({
	.id = "xenon-hide-record-button",
});
base::options::toggle HideBlockedMessages({
	.id = "xenon-hide-blocked-messages",
});
base::options::toggle HideGreetingStickers({
	.id = "xenon-hide-greeting-stickers",
});
base::options::toggle SnowAccumulation({
	.id = "xenon-snow-accumulation",
});
base::options::toggle SnowAboveMessages({
	.id = "xenon-snow-above-messages",
});
base::options::toggle ClaudeSnow({
	.id = "xenon-claude-snow",
});
base::options::option<int> SnowflakeCount({
	.id = "xenon-snowflake-count",
	.defaultValue = 50,
});

namespace {

base::options::option<int> SnowOverrideUntil({
	.id = "xenon-snow-override-until",
});

struct SnowSeason {
	bool enabled;
	QDate nextChange;
};

[[nodiscard]] SnowSeason Season(QDate today) {
	const auto year = today.year();
	const auto end = QDate(year, 1, 8);
	const auto start = QDate(year, 12, 24);
	if (today < end) {
		return { true, end };
	} else if (today < start) {
		return { false, start };
	}
	return { true, QDate(year + 1, 1, 8) };
}

} // namespace

rpl::producer<int> SnowflakeCountValue() {
	return rpl::single() | rpl::then(
		SnowflakeCount.changes()
	) | rpl::map([] {
		return std::clamp(SnowflakeCount.value(), 1, kMaxSnowflakes);
	}) | rpl::distinct_until_changed();
}

rpl::producer<bool> SnowInChatsValue() {
	return rpl::single() | rpl::then(rpl::merge(
		SnowOverrideUntil.changes(),
		base::timer_each(60 * crl::time(1000))
	)) | rpl::map([] {
		const auto season = Season(QDate::currentDate());
		const auto overridden = SnowOverrideUntil.value()
			== season.nextChange.toJulianDay();
		return season.enabled != overridden;
	}) | rpl::distinct_until_changed();
}

void SetSnowInChats(bool enabled) {
	const auto season = Season(QDate::currentDate());
	SnowOverrideUntil.set((enabled == season.enabled)
		? 0
		: int(season.nextChange.toJulianDay()));
}

} // namespace Core::XenonChatSettings
