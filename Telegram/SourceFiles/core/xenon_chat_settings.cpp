#include "core/xenon_chat_settings.h"

namespace Core::XenonChatSettings {

base::options::toggle HideRecordButton({
	.id = "xenon-hide-record-button",
});
base::options::toggle HideBlockedMessages({
	.id = "xenon-hide-blocked-messages",
});
base::options::toggle HideGreetingStickers({
	.id = "xenon-hide-greeting-stickers",
});

} // namespace Core::XenonChatSettings
