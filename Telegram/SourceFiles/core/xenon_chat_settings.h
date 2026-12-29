#pragma once

#include "base/options.h"

namespace Core::XenonChatSettings {

extern base::options::toggle AnimateChatPanels;
extern base::options::toggle AnimateWordByWord;
extern base::options::toggle HideRecordButton;
extern base::options::toggle HideBlockedMessages;
extern base::options::toggle HideGreetingStickers;
extern base::options::toggle SnowAccumulation;
extern base::options::toggle SnowAboveMessages;
extern base::options::toggle ClaudeSnow;
inline constexpr auto kMaxSnowflakes = 200;
extern base::options::option<int> SnowflakeCount;

[[nodiscard]] rpl::producer<int> SnowflakeCountValue();
[[nodiscard]] rpl::producer<bool> SnowInChatsValue();
void SetSnowInChats(bool enabled);

} // namespace Core::XenonChatSettings
