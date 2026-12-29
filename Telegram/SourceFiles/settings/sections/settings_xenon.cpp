#include "settings/sections/settings_xenon.h"

#include "ayu/ui/boxes/edit_mark_box.h"
#include "ayu/deleted_messages.h"
#include "base/options.h"
#include "boxes/peers/edit_peer_permissions_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/xenon_chat_settings.h"
#include "core/xenon_updates.h"
#include "core/xenon_settings_backup.h"
#include "data/components/sponsored_messages.h"
#include "data/data_document.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "data/stickers/data_stickers.h"
#include "dialogs/dialogs_entry.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_top_bar_blur.h"
#include "history/view/history_view_top_bar_widget.h"
#include "history/view/history_view_bottom_info.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_main.h"
#include "settings/sections/settings_text_animations.h"
#include "settings/settings_builder.h"
#include "settings/settings_common_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/main_window.h"
#include "window/window_fps_counter.h"
#include "window/window_session_controller.h"

#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

namespace Settings {
namespace {

using namespace Builder;

class Xenon final : public Section<Xenon> {
public:
	Xenon(QWidget *parent, not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();

};

const auto kMeta = BuildHelper({
	.id = Xenon::Id(),
	.parentId = MainId(),
	.title = &tr::lng_settings_xenon,
	.icon = &st::menuIconStar,
}, [](SectionBuilder &builder) {
	using namespace Core::XenonSettingsBackup;
	const auto controller = builder.controller();
	builder.addButton({
		.id = u"xenon/backup_settings"_q,
		.title = rpl::single(u"Backup settings to saved messages"_q),
		.onClick = [=] { Backup(controller); },
		.keywords = { u"backup"_q, u"settings"_q, u"saved"_q },
	});
	builder.addButton({
		.id = u"xenon/restore_settings"_q,
		.title = rpl::single(u"Restore settings from saved messages"_q),
		.onClick = [=] { Restore(controller); },
		.keywords = { u"restore"_q, u"settings"_q, u"saved"_q },
	});
	const auto automatic = builder.addButton({
		.id = u"xenon/automatic_settings_backup"_q,
		.title = rpl::single(u"Automatically backup settings"_q),
		.toggled = rpl::single(Automatic()),
	});
	if (automatic) {
		automatic->toggledChanges() | rpl::on_next([](bool enabled) { SetAutomatic(enabled); }, automatic->lifetime());
	}
	builder.scope([&] {
		builder.addButton({
			.id = u"xenon/backup_interval"_q,
			.title = rpl::single(u"Backup interval"_q),
			.label = rpl::single(rpl::empty_value()) | rpl::then(Changes()) | rpl::map([] { return IntervalText(); }),
			.onClick = [=] { ChooseInterval(controller); },
		});
		const auto changesOnly = builder.addButton({
			.id = u"xenon/backup_only_changes"_q,
			.title = rpl::single(u"Automatically backup only when settings change"_q),
			.toggled = rpl::single(OnlyChanges()),
		});
		if (changesOnly) {
			changesOnly->toggledChanges() | rpl::on_next([](bool enabled) { SetOnlyChanges(enabled); }, changesOnly->lifetime());
		}
	}, automatic ? automatic->toggledValue() : rpl::producer<bool>(nullptr));
	builder.addDivider();
	builder.addSectionButton({
		.title = tr::lng_xenon_text_animations(),
		.targetSection = TextAnimationsId(),
		.icon = { &st::menuIconChatBubble },
		.keywords = { u"text"_q, u"animation"_q, u"explosion"_q, u"slide"_q },
	});
	builder.addDivider();
	if (Core::XenonUpdates::Supported()) {
		builder.addSubsectionTitle({
			.id = u"xenon/updates"_q,
			.title = tr::lng_xenon_updates(),
		});
		const auto check = builder.addButton({
			.id = u"xenon/check_updates_automatically"_q,
			.title = tr::lng_xenon_check_updates_automatically(),
			.toggled = rpl::single(Core::XenonUpdates::AutomaticallyCheck()),
			.keywords = { u"update"_q, u"automatic"_q },
		});
		if (check) {
			check->toggledChanges() | rpl::on_next([](bool checked) {
				Core::XenonUpdates::SetAutomaticallyCheck(checked);
			}, check->lifetime());
		}
		const auto install = builder.addButton({
			.id = u"xenon/install_updates_automatically"_q,
			.title = tr::lng_xenon_install_updates_automatically(),
			.toggled = rpl::single(Core::XenonUpdates::AutomaticallyInstall()),
			.keywords = { u"update"_q, u"automatic"_q, u"install"_q },
		});
		if (install) {
			install->toggledChanges() | rpl::on_next([](bool checked) {
				Core::XenonUpdates::SetAutomaticallyInstall(checked);
			}, install->lifetime());
		}
		builder.addDividerText(tr::lng_xenon_install_updates_about());
		builder.addButton({
			.id = u"xenon/check_updates_now"_q,
			.title = tr::lng_settings_check_now(),
			.label = Core::XenonUpdates::Status(),
			.onClick = [] { Core::XenonUpdates::CheckNow(); },
			.keywords = { u"update"_q, u"check"_q, u"version"_q },
		});
		if (Core::XenonUpdates::CanForceUpdate()) {
			builder.addButton({
				.id = u"xenon/force_update"_q,
				.title = tr::lng_xenon_force_update(),
				.onClick = [] { Core::XenonUpdates::ForceUpdate(); },
				.keywords = { u"update"_q, u"force"_q, u"reinstall"_q },
			});
		}
		builder.addDividerText(rpl::single(Core::XenonUpdates::BuildDescription()));
	}
	const auto addArchiveToggle = [&](QString id,
			rpl::producer<QString> title,
			std::string key,
			bool value) {
		const auto button = builder.addButton({
			.id = std::move(id),
			.title = std::move(title),
			.toggled = rpl::single(value),
			.keywords = { u"deleted"_q, u"edited"_q, u"history"_q },
		});
		if (button) {
			button->toggledChanges() | rpl::on_next([=](bool checked) {
				Core::App().settings().writePref<bool>(key, checked);
				Core::App().saveSettingsDelayed();
			}, button->lifetime());
		}
	};
	addArchiveToggle(
		u"xenon/save_deleted_messages"_q,
		tr::lng_xenon_save_history(),
		"xenon-save-deleted-messages",
		AyuMessages::SaveDeletedMessages());
	addArchiveToggle(
		u"xenon/save_deleted_for_bots"_q,
		tr::lng_xenon_save_history_bots(),
		"xenon-save-deleted-for-bots",
		AyuMessages::SaveForBots());
	addArchiveToggle(
		u"xenon/transparent_deleted_messages"_q,
		tr::lng_xenon_transparent_deleted(),
		"xenon-transparent-deleted-messages",
		AyuMessages::SemiTransparentDeletedMessages());
	builder.addButton({
		.id = u"xenon/deleted_mark"_q,
		.title = tr::lng_xenon_deleted_mark(),
		.label = AyuMessages::DeletedMarkValue() | rpl::map([](QString mark) {
			return mark.isEmpty()
				? tr::lng_xenon_default_deleted_mark(tr::now)
				: mark;
		}),
		.onClick = [] {
			Ui::show(Box<EditMarkBox>(
				tr::lng_xenon_deleted_mark(),
				AyuMessages::DeletedMark(),
				QString(),
				[](const QString &value) {
					AyuMessages::SetDeletedMark(value);
				}));
		},
	});
	builder.addDividerText(tr::lng_xenon_save_history_about());

	auto &readOnAppearance = base::options::lookup<bool>(
		HistoryView::kOptionReadOnAppearance);
	const auto read = builder.addButton({
		.id = u"xenon/read_on_appearance"_q,
		.title = tr::lng_settings_xenon_read_on_appearance(),
		.toggled = rpl::single(readOnAppearance.value()),
		.keywords = { u"read"_q, u"unread"_q, u"message"_q, u"scroll"_q },
	});
	if (read) {
		read->toggledChanges() | rpl::on_next([
			option = &readOnAppearance
		](bool checked) {
			option->set(checked);
		}, read->lifetime());
	}
	builder.addDividerText(tr::lng_settings_xenon_read_on_appearance_about());

	const auto addChatToggle = [&](QString id,
			QString title,
			base::options::toggle &option,
			QStringList keywords) {
		const auto button = builder.addButton({
			.id = std::move(id),
			.title = rpl::single(std::move(title)),
			.toggled = rpl::single(option.value())
				| rpl::then(option.changes() | rpl::map([&option] {
					return option.value();
				})),
			.keywords = std::move(keywords),
		});
		if (button) {
			button->toggledChanges() | rpl::on_next([&option](bool enabled) {
				option.set(enabled);
			}, button->lifetime());
		}
		return button;
	};
	addChatToggle(
		u"xenon/hide_record_button"_q,
		u"Hide record button"_q,
		Core::XenonChatSettings::HideRecordButton,
		{ u"voice"_q, u"video"_q, u"microphone"_q });
	addChatToggle(
		u"xenon/hide_blocked_messages"_q,
		u"Hide messages from blocked users"_q,
		Core::XenonChatSettings::HideBlockedMessages,
		{ u"blocked"_q, u"messages"_q });
	addChatToggle(
		u"xenon/hide_greeting_stickers"_q,
		u"Hide greeting stickers"_q,
		Core::XenonChatSettings::HideGreetingStickers,
		{ u"hello"_q, u"welcome"_q, u"intro"_q });
	const auto snow = builder.addButton({
		.id = u"xenon/snow_in_chats"_q,
		.title = rpl::single(u"Snow in chats"_q),
		.toggled = Core::XenonChatSettings::SnowInChatsValue(),
		.keywords = { u"snowflakes"_q, u"winter"_q, u"menu"_q },
	});
	if (snow) {
		snow->toggledChanges() | rpl::on_next([](bool enabled) {
			Core::XenonChatSettings::SetSnowInChats(enabled);
		}, snow->lifetime());
	}
	builder.scope([&] {
		builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
			using namespace Core::XenonChatSettings;
			auto control = MakeSliderWithLabel(
				ctx.container,
				st::settingsScale,
				st::settingsScaleLabel,
				st::normalFont->spacew * 2,
				st::settingsScaleLabel.style.font->width(u"200"_q),
				true);
			const auto slider = control.slider;
			const auto label = control.label;
			slider->setAccessibleName(u"Snow density"_q);
			slider->setPseudoDiscrete(
				kMaxSnowflakes,
				[](int index) { return index + 1; },
				std::clamp(SnowflakeCount.value(), 1, kMaxSnowflakes),
				[](int value) { SnowflakeCount.set(value); });
			SnowflakeCountValue() | rpl::on_next([=](int value) {
				label->setText(QString::number(value));
			}, slider->lifetime());
			return {
				.widget = std::move(control.widget),
				.margin = st::settingsBigScalePadding,
			};
		});
		addChatToggle(
			u"xenon/snow_accumulation"_q,
			u"Snow accumulation"_q,
			Core::XenonChatSettings::SnowAccumulation,
			{ u"snowman"_q, u"snowballs"_q, u"winter"_q });
		addChatToggle(
			u"xenon/snow_above_messages"_q,
			u"Snow above messages"_q,
			Core::XenonChatSettings::SnowAboveMessages,
			{ u"snowman"_q, u"snowballs"_q, u"accumulation"_q });
		addChatToggle(
			u"xenon/claude_snow"_q,
			u"Claude snow"_q,
			Core::XenonChatSettings::ClaudeSnow,
			{ u"snowflakes"_q, u"winter"_q });
	}, snow ? snow->toggledValue() : rpl::producer<bool>(nullptr));
	builder.addDividerText(rpl::single(
		u"Snow appears in chats and the main menu from December 24 through January 7. Manual changes last until the next seasonal switch."_q));

	auto &hideAds = base::options::lookup<bool>(Data::kOptionHideAds);
	const auto ads = builder.addButton({
		.id = u"xenon/hide_ads"_q,
		.title = rpl::single(u"Hide ads"_q),
		.toggled = rpl::single(hideAds.value()),
		.keywords = { u"ads"_q, u"sponsored"_q, u"advertising"_q },
	});
	if (ads) {
		ads->toggledChanges() | rpl::on_next([option = &hideAds](bool checked) {
			option->set(checked);
		}, ads->lifetime());
	}
	builder.addDivider();
	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		auto controls = CreateEditSendConfirmations(
			ctx.container,
			SendConfirmationFlags());
		std::move(controls.changes) | rpl::on_next([](uint32 flags) {
			Core::App().settings().writePref<QByteArray>(
				"xenon-send-confirmations",
				QByteArray::number(flags));
			Core::App().saveSettingsDelayed();
		}, controls.widget->lifetime());
		return { .widget = std::move(controls.widget) };
	});
	builder.addDivider();
	const auto stickers = &builder.session()->data().stickers();
	const auto localGifs = builder.addButton({
		.id = u"xenon/local_saved_gifs"_q,
		.title = tr::lng_settings_local_saved_gifs(),
		.toggled = rpl::single(stickers->keepLocalSavedGifs())
			| rpl::then(stickers->savedGifsUpdated() | rpl::map([=] {
				return stickers->keepLocalSavedGifs();
			})),
		.keywords = { u"gif"_q, u"local"_q, u"limit"_q },
	});
	if (localGifs) {
		localGifs->toggledChanges() | rpl::on_next([=](bool enabled) {
			stickers->setKeepLocalSavedGifs(enabled);
		}, localGifs->lifetime());
	}
	builder.addDividerText(tr::lng_settings_local_saved_gifs_about());
	builder.addDivider();

	auto &showFps = base::options::lookup<bool>(Window::kOptionShowFps);
	const auto fps = builder.addButton({
		.id = u"xenon/show_fps"_q,
		.title = tr::lng_settings_xenon_show_fps(),
		.toggled = rpl::single(showFps.value()),
		.keywords = { u"fps"_q, u"frames"_q, u"performance"_q },
	});
	if (fps) {
		fps->toggledChanges() | rpl::on_next([option = &showFps](bool checked) {
			option->set(checked);
		}, fps->lifetime());
	}
	builder.addDividerText(tr::lng_settings_xenon_show_fps_about());

	auto &messageQueue = base::options::lookup<bool>(Data::kOptionMessageQueue);
	const auto queue = builder.addButton({
		.id = u"xenon/message_queue"_q,
		.title = rpl::single(u"Enable message queue"_q),
		.toggled = rpl::single(messageQueue.value()),
		.keywords = { u"message"_q, u"queue"_q, u"slow mode"_q },
	});
	if (queue) {
		queue->toggledChanges() | rpl::on_next([option = &messageQueue](bool enabled) {
			option->set(enabled);
		}, queue->lifetime());
	}

	auto &messageTimeSeconds = base::options::lookup<bool>(
		HistoryView::kOptionMessageTimeSeconds);
	const auto seconds = builder.addButton({
		.id = u"xenon/message_time_seconds"_q,
		.title = rpl::single(u"Show seconds in message time"_q),
		.toggled = rpl::single(messageTimeSeconds.value()),
		.keywords = { u"time"_q, u"seconds"_q, u"timestamp"_q },
	});
	if (seconds) {
		seconds->toggledChanges() | rpl::on_next([
			option = &messageTimeSeconds
		](bool checked) {
			option->set(checked);
		}, seconds->lifetime());
	}

	auto &blurEffects = base::options::lookup<bool>(
		HistoryView::kOptionBlurEffects);
	auto &realtimeBlur = base::options::lookup<bool>(HistoryView::kOptionRealtimeBlur);
	const auto blur = builder.addButton({
		.id = u"xenon/blur_effects"_q,
		.title = tr::lng_settings_xenon_blur_effects(),
		.toggled = rpl::single(blurEffects.value()),
		.keywords = { u"blur"_q, u"effects"_q, u"glass"_q },
	});
	if (blur) {
		blur->toggledChanges(
		) | rpl::on_next([option = &blurEffects](bool checked) {
			option->set(checked);
		}, blur->lifetime());
	}
	const auto realtime = builder.addButton({
		.id = u"xenon/realtime_blur"_q,
		.title = tr::lng_settings_xenon_realtime_blur(),
		.toggled = rpl::single(realtimeBlur.value()),
		.keywords = { u"blur"_q, u"live"_q, u"realtime"_q },
		.shown = blur ? blur->toggledValue() : rpl::producer<bool>(nullptr),
	});
	if (realtime) {
		realtime->toggledChanges() | rpl::on_next([option = &realtimeBlur](bool checked) {
			option->set(checked);
		}, realtime->lifetime());
	}
#if !defined Q_OS_WIN && !defined Q_OS_MAC
	builder.addDividerText(tr::lng_settings_xenon_realtime_blur_linux_about());
	auto &chatWallpaperBlur = base::options::lookup<bool>(HistoryView::kOptionChatWallpaperBlur);
	const auto wallpaperBlur = builder.addButton({
		.id = u"xenon/chat_wallpaper_blur"_q,
		.title = tr::lng_settings_xenon_chat_wallpaper_blur(),
		.toggled = rpl::single(chatWallpaperBlur.value()),
		.keywords = { u"wallpaper"_q, u"blur"_q, u"background"_q },
	});
	if (wallpaperBlur) {
		wallpaperBlur->toggledChanges() | rpl::on_next([
			option = &chatWallpaperBlur
		](bool checked) {
			option->set(checked);
		}, wallpaperBlur->lifetime());
	}
	builder.addDividerText(tr::lng_settings_xenon_chat_wallpaper_blur_about());
#endif
	builder.scope([&] {
		builder.addSubsectionTitle({
			.id = u"xenon/blur_intensity"_q,
			.title = tr::lng_settings_xenon_blur_intensity(),
			.keywords = { u"blur"_q, u"intensity"_q },
		});
		builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
			auto &option = base::options::lookup<int>(
				HistoryView::kOptionBlurIntensity);
			auto control = MakeSliderWithLabel(
				ctx.container,
				st::settingsScale,
				st::settingsScaleLabel,
				st::normalFont->spacew * 2,
				st::settingsScaleLabel.style.font->width(u"200%"_q),
				true);
			const auto slider = control.slider;
			const auto label = control.label;
			slider->setAccessibleName(
				tr::lng_settings_xenon_blur_intensity(tr::now));
			slider->setPseudoDiscrete(
				200,
				[](int index) { return index + 1; },
				std::clamp(option.value(), 1, 200),
				[option = &option](int value) { option->set(value); });
			rpl::merge(
				rpl::single(rpl::empty_value()),
				option.changes()
			) | rpl::on_next([label, option = &option] {
				label->setText(QString::number(
					std::clamp(option->value(), 1, 200)) + '%');
			}, slider->lifetime());
			return {
				.widget = std::move(control.widget),
				.margin = st::settingsBigScalePadding,
			};
		});
	}, blur ? blur->toggledValue() : rpl::producer<bool>(nullptr));
	builder.addDivider();

#ifdef Q_OS_WIN
	auto &wallpaperOption = base::options::lookup<bool>(Window::kOptionWallpaperBackdrop);
	const auto mica = wallpaperOption.restartRequired();
	const auto wallpaper = builder.addButton({
		.id = u"xenon/wallpaper_backdrop"_q,
		.title = mica
			? tr::lng_settings_xenon_mica_backdrop()
			: tr::lng_settings_xenon_wallpaper_backdrop(),
		.toggled = rpl::single(wallpaperOption.value()),
		.keywords = { u"wallpaper"_q, u"desktop"_q, u"blur"_q, u"mica"_q },
	});
	if (wallpaper) {
		wallpaper->toggledChanges() | rpl::on_next([
			controller,
			mica,
			option = &wallpaperOption
		](bool checked) {
			option->set(checked);
			if (mica && checked != Window::UseWallpaperBackdrop()) {
				controller->show(Ui::MakeConfirmBox({
					.text = tr::lng_settings_need_restart(),
					.confirmed = [] { Core::Restart(); },
					.confirmText = tr::lng_settings_restart_now(),
					.cancelText = tr::lng_settings_restart_later(),
				}));
			}
		}, wallpaper->lifetime());
	}
	builder.addDividerText(mica
		? tr::lng_settings_xenon_mica_backdrop_about()
		: tr::lng_settings_xenon_wallpaper_backdrop_about());
	builder.scope([&] {
		builder.addSubsectionTitle({
			.id = u"xenon/wallpaper_blur"_q,
			.title = tr::lng_settings_xenon_wallpaper_blur(),
		});
		builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
			auto &option = base::options::lookup<int>(
				Window::kOptionWallpaperBlur);
			auto control = MakeSliderWithLabel(
				ctx.container,
				st::settingsScale,
				st::settingsScaleLabel,
				st::normalFont->spacew * 2,
				st::settingsScaleLabel.style.font->width(u"100%"_q),
				true);
			const auto slider = control.slider;
			const auto label = control.label;
			slider->setAccessibleName(
				tr::lng_settings_xenon_wallpaper_blur(tr::now));
			slider->setPseudoDiscrete(
				101,
				[](int index) { return index; },
				std::clamp(option.value(), 0, 100),
				[option = &option](int value) { option->set(value); });
			rpl::merge(
				rpl::single(rpl::empty_value()),
				option.changes()
			) | rpl::on_next([label, option = &option] {
				label->setText(QString::number(
					std::clamp(option->value(), 0, 100)) + '%');
			}, slider->lifetime());
			return {
				.widget = std::move(control.widget),
				.margin = st::settingsBigScalePadding,
			};
		});
		builder.addSubsectionTitle({
			.id = u"xenon/wallpaper_tint_opacity"_q,
			.title = tr::lng_settings_xenon_wallpaper_tint_opacity(),
		});
		builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
			auto &option = base::options::lookup<int>(
				Window::kOptionWallpaperTintOpacity);
			auto control = MakeSliderWithLabel(
				ctx.container,
				st::settingsScale,
				st::settingsScaleLabel,
				st::normalFont->spacew * 2,
				st::settingsScaleLabel.style.font->width(u"100%"_q),
				true);
			const auto slider = control.slider;
			const auto label = control.label;
			slider->setAccessibleName(
				tr::lng_settings_xenon_wallpaper_tint_opacity(tr::now));
			slider->setPseudoDiscrete(
				101,
				[](int index) { return index; },
				std::clamp(option.value(), 0, 100),
				[option = &option](int value) { option->set(value); });
			rpl::merge(
				rpl::single(rpl::empty_value()),
				option.changes()
			) | rpl::on_next([label, option = &option] {
				label->setText(QString::number(
					std::clamp(option->value(), 0, 100)) + '%');
			}, slider->lifetime());
			return {
				.widget = std::move(control.widget),
				.margin = st::settingsBigScalePadding,
			};
		});
	}, mica
		? rpl::single(false)
		: wallpaper ? wallpaper->toggledValue() : rpl::producer<bool>(nullptr));
	builder.addDivider();
#endif
	const auto animate = addChatToggle(
		u"xenon/animate_chat_panels"_q,
		u"Animate chat opening"_q,
		Core::XenonChatSettings::AnimateChatPanels,
		{ u"animation"_q, u"chat"_q, u"panels"_q, u"messages"_q, u"snow"_q });
	builder.scope([&] {
		addChatToggle(
			u"xenon/animate_word_by_word"_q,
			u"Animate word by word"_q,
			Core::XenonChatSettings::AnimateWordByWord,
			{ u"animation"_q, u"chat"_q, u"title"_q, u"status"_q });
	}, animate ? animate->toggledValue() : rpl::producer<bool>(nullptr));
	auto &smoothScroll = base::options::lookup<bool>("xenon-smooth-scroll");
	const auto smooth = builder.addButton({
		.id = u"xenon/smooth_scroll"_q,
		.title = rpl::single(u"Smooth scroll"_q),
		.toggled = rpl::single(smoothScroll.value()),
		.keywords = { u"scroll"_q, u"smooth"_q, u"animation"_q },
	});
	if (smooth) {
		smooth->toggledChanges() | rpl::on_next([
			option = &smoothScroll
		](bool checked) {
			option->set(checked);
		}, smooth->lifetime());
	}
	builder.addDivider();
	auto &md3Loading = base::options::lookup<bool>(
		"xenon-md3-loading-indicators");
	const auto md3 = builder.addButton({
		.id = u"xenon/md3_loading_indicators"_q,
		.title = rpl::single(u"MD3 loading indicators"_q),
		.toggled = rpl::single(md3Loading.value()),
		.keywords = { u"material"_q, u"md3"_q, u"loading"_q },
	});
	if (md3) {
		md3->toggledChanges() | rpl::on_next([
			option = &md3Loading
		](bool checked) {
			option->set(checked);
		}, md3->lifetime());
	}
	auto &md3Waves = base::options::lookup<bool>(
		"xenon-md3-loading-waves");
	const auto waves = builder.addButton({
		.id = u"xenon/md3_loading_waves"_q,
		.title = rpl::single(u"MD3 loading indicator waves"_q),
		.toggled = rpl::single(md3Waves.value()),
		.keywords = { u"material"_q, u"wave"_q, u"loading"_q },
		.shown = md3 ? md3->toggledValue() : rpl::producer<bool>(nullptr),
	});
	if (waves) {
		waves->toggledChanges() | rpl::on_next([
			option = &md3Waves
		](bool checked) {
			option->set(checked);
		}, waves->lifetime());
	}
	builder.addDivider();

	auto &unreadOnTop = base::options::lookup<bool>(
		Dialogs::kOptionDialogsUnreadOnTop);
	const auto main = builder.addButton({
		.id = u"xenon/unread_on_top"_q,
		.title = tr::lng_settings_xenon_unread_on_top(),
		.toggled = rpl::single(unreadOnTop.value()),
		.keywords = { u"unread"_q, u"top"_q, u"chats"_q },
	});
	if (main) {
		main->toggledChanges(
		) | rpl::on_next([option = &unreadOnTop](bool checked) {
			option->set(checked);
		}, main->lifetime());
	}
	builder.addDividerText(tr::lng_settings_xenon_unread_on_top_about());

	auto &includeArchive = base::options::lookup<bool>(
		Dialogs::kOptionDialogsUnreadOnTopIncludeArchive);
	const auto sub = builder.addButton({
		.id = u"xenon/unread_on_top_archive"_q,
		.title = tr::lng_settings_xenon_unread_on_top_archive(),
		.toggled = rpl::single(includeArchive.value()),
		.keywords = { u"archive"_q, u"unread"_q },
		.shown = main
			? main->toggledValue()
			: rpl::producer<bool>(nullptr),
	});
	if (sub) {
		sub->toggledChanges(
		) | rpl::on_next([option = &includeArchive](bool checked) {
			option->set(checked);
		}, sub->lifetime());
	}
	builder.addDividerText(
		tr::lng_settings_xenon_unread_on_top_archive_about());
});

Xenon::Xenon(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

rpl::producer<QString> Xenon::title() {
	return tr::lng_settings_xenon();
}

void Xenon::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

} // namespace

uint32 SendConfirmationFlags() {
	return Core::App().settings().readPref<QByteArray>(
		"xenon-send-confirmations").toUInt();
}

std::optional<SendConfirmation> BundleSendConfirmation(
		const Ui::PreparedBundle &bundle) {
	const auto enabled = SendConfirmationFlags();
	if (bundle.totalCount > 0
		&& (enabled & uint32(SendConfirmation::Media))) {
		return SendConfirmation::Media;
	}
	for (const auto &group : bundle.groups) {
		for (const auto &file : group.list.files) {
			if (!file.information) {
				continue;
			}
			if (file.isSticker()) {
				if (enabled & uint32(SendConfirmation::Stickers)) {
					return SendConfirmation::Stickers;
				}
			} else if (file.isGifv() || file.sendsVideoAsGif()) {
				if (enabled & uint32(SendConfirmation::Gifs)) {
					return SendConfirmation::Gifs;
				}
			} else if (file.information) {
				const auto image = std::get_if<Ui::PreparedFileInformation::Image>(
					&file.information->media);
				if (image && image->animated
					&& (enabled & uint32(SendConfirmation::Gifs))) {
					return SendConfirmation::Gifs;
				}
			}
		}
	}
	return std::nullopt;
}

SendConfirmation DocumentSendConfirmation(not_null<DocumentData*> document) {
	return document->sticker()
		? SendConfirmation::Stickers
		: document->isVoiceMessage()
		? SendConfirmation::Voice
		: document->isAnimation()
		? SendConfirmation::Gifs
		: SendConfirmation::Media;
}

bool ConfirmSend(
		not_null<Window::SessionController*> controller,
		SendConfirmation type,
		bool approved,
		Fn<void()> send) {
	return ConfirmSend(
		controller->uiShow(),
		type,
		approved,
		std::move(send));
}

bool ConfirmSend(
		const std::shared_ptr<Ui::Show> &show,
		SendConfirmation type,
		bool approved,
		Fn<void()> send) {
	const auto enabled = SendConfirmationFlags();
	const auto media = (type != SendConfirmation::Messages)
		&& (enabled & uint32(SendConfirmation::Media));
	if (approved || (!(enabled & uint32(type)) && !media)) {
		return false;
	}
	const auto name = media
		? u"media"_q
		: (type == SendConfirmation::Gifs)
		? u"GIF"_q
		: (type == SendConfirmation::Stickers)
		? u"sticker"_q
		: (type == SendConfirmation::Voice)
		? u"voice message"_q
		: u"message"_q;
	show->show(Ui::MakeConfirmBox({
		.text = u"Send this "_q + name + u"?"_q,
		.confirmed = [send = std::move(send)](Fn<void()> close) {
			close();
			send();
		},
		.confirmText = rpl::single(u"Send"_q),
		.cancelText = rpl::single(u"Cancel"_q),
	}));
	return true;
}

Type XenonId() {
	return Xenon::Id();
}

} // namespace Settings
