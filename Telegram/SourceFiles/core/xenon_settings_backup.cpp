#include "core/xenon_settings_backup.h"

#include "apiwrap.h"
#include "api/api_common.h"
#include "api/api_messages_search.h"
#include "base/options.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "chat_helpers/compose/compose_show.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/version.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/view/media/history_view_media.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "settings.h"
#include "storage/localimageloader.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "window/window_session_controller.h"
#include "styles/style_settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>
#include <QtCore/QSaveFile>
#include <map>

namespace Core::XenonSettingsBackup {
namespace {
constexpr auto kMaximumSize = 8 * 1024 * 1024;
constexpr auto kMaximumMinutes = 525600;
const auto kMarker = u"#XenonSettingsBackup"_q;
base::options::toggle AutoBackup({ .id = "xenon-settings-auto-backup" });
base::options::toggle ChangedOnly({ .id = "xenon-settings-backup-changes-only", .defaultValue = true });
base::options::option<int> Interval({ .id = "xenon-settings-backup-interval", .defaultValue = 1440 });

QString Duration(int minutes) {
	if (!(minutes % 1440)) return QString::number(minutes / 1440) + u" days"_q;
	if (!(minutes % 60)) return QString::number(minutes / 60) + u" hours"_q;
	return QString::number(minutes) + u" minutes"_q;
}
QByteArray Digest(const QByteArray &bytes) {
	return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}
QByteArray Payload(not_null<Main::Session*> session) {
	return QJsonDocument(QJsonObject{
		{ u"application"_q, QString::fromLatin1(App().settings().serialize().toBase64()) },
		{ u"account"_q, QString::fromLatin1(session->settings().serialize().toBase64()) },
		{ u"options"_q, base::options::serialize() },
	}).toJson(QJsonDocument::Compact);
}

class Service;
std::map<Main::Session*, Service*> Services;
class Service final : public base::has_weak_ptr {
public:
	explicit Service(not_null<Main::Session*> session)
	: _session(session)
	, _tick([=] { tick(); })
	, _timeout([=] { finish(u"Could not load the settings backup. Please try again."_q); })
	, _download([=] { checkDownload(); }) {
		const auto id = QString::number(_session->uniqueId());
		_statePath = cWorkingDir() + u"tdata/xenon-backup-"_q + id + u".json"_q;
		QFile file(_statePath);
		if (file.open(QIODevice::ReadOnly) && file.size() <= 4096) {
			const auto state = QJsonDocument::fromJson(file.readAll()).object();
			_lastTime = state.value(u"time"_q).toString().toLongLong();
			_lastHash = state.value(u"hash"_q).toString().toLatin1();
		}
		Services.emplace(session.get(), this);
		_tick.callEach(60 * 1000);
	}
	~Service() { Services.erase(_session.get()); }

	void backup(std::shared_ptr<ChatHelpers::Show> show = nullptr) {
		if (!_pendingHash.isEmpty()) {
			if (show) show->showToast(u"A settings backup is already being sent."_q);
			return;
		}
		const auto payload = Payload(_session);
		const auto hash = Digest(payload);
		if (!show && ChangedOnly.value() && hash == _lastHash) return;
		const auto date = QDateTime::currentDateTimeUtc();
		const auto content = QJsonDocument(QJsonObject{
			{ u"format"_q, u"xenon-settings-backup"_q },
			{ u"schema"_q, 1 },
			{ u"version"_q, AppVersion },
			{ u"account"_q, QString::number(_session->uniqueId()) },
			{ u"created"_q, date.toString(Qt::ISODate) },
			{ u"sha256"_q, QString::fromLatin1(hash) },
			{ u"payload"_q, QString::fromLatin1(payload.toBase64()) },
		}).toJson(QJsonDocument::Compact);
		if (content.size() > kMaximumSize) {
			if (show) show->showToast(u"Settings are too large to back up."_q);
			return;
		}
		auto list = Ui::PreparedList();
		list.files.emplace_back(QString());
		auto &file = list.files.back();
		file.displayName = u"xenon-settings-"_q + date.toString(u"yyyyMMdd-HHmmss"_q) + u".json"_q;
		file.content = content;
		file.size = content.size();
		file.type = Ui::PreparedFile::Type::File;
		file.caption.text = kMarker + u"\nSHA256: "_q + QString::fromLatin1(hash);
		auto action = Api::SendAction(_session->data().history(_session->user()));
		action.clearDraft = false;
		action.options.silent = true;
		action.options.sendConfirmed = true;
		_session->api().sendFiles(std::move(list), SendMediaType::File, nullptr, action);
		_pendingHash = hash;
		_pendingAt = date.toSecsSinceEpoch();
		if (show) show->showToast(u"Settings backup queued in Saved Messages."_q);
	}

	void restore(std::shared_ptr<ChatHelpers::Show> show) {
		if (_show) {
			show->showToast(u"A settings backup is already being loaded."_q);
			return;
		}
		_show = std::move(show);
		_show->showToast(u"Looking for the latest settings backup in Saved Messages..."_q);
		_timeout.callOnce(45 * 1000);
		_restoreLifetime.destroy();
		_search = std::make_unique<Api::MessagesSearch>(_session->data().history(_session->user()));
		_search->messagesFounds() | rpl::on_next([=](const Api::FoundMessages &result) {
			for (const auto id : result.messages) {
				const auto item = _session->data().message(id);
				const auto media = item ? item->media() : nullptr;
				const auto document = media ? media->document() : nullptr;
				if (!document || !document->filename().startsWith(u"xenon-settings-"_q)) continue;
				if (document->size <= 0 || document->size > kMaximumSize) continue;
				_document = document;
				_media = document->createMediaView();
				document->forceToCache(true);
				document->save(Data::FileOrigin(id), QString());
				_download.callEach(250);
				checkDownload();
				return;
			}
			if (!result.nextToken.isEmpty()) {
				_search->searchMore();
			} else {
				finish(u"No Xenon settings backups were found in Saved Messages."_q);
			}
		}, _restoreLifetime);
		_search->searchMessages({ .query = kMarker });
	}

private:
	void persist() {
		QSaveFile file(_statePath);
		if (file.open(QIODevice::WriteOnly)) {
			const auto bytes = QJsonDocument(QJsonObject{
				{ u"time"_q, QString::number(_lastTime) },
				{ u"hash"_q, QString::fromLatin1(_lastHash) },
			}).toJson(QJsonDocument::Compact);
			if (file.write(bytes) == bytes.size()) file.commit();
		}
	}
	void tick() {
		const auto now = QDateTime::currentSecsSinceEpoch();
		if (!_pendingHash.isEmpty()) {
			if (_confirmBusy && now - _confirmAt < 45) return;
			_confirmBusy = true;
			_confirmAt = now;
			_confirmationLifetime.destroy();
			_confirmation = std::make_unique<Api::MessagesSearch>(_session->data().history(_session->user()));
			_confirmation->messagesFounds() | rpl::on_next([=](const Api::FoundMessages &result) {
				_confirmBusy = false;
				for (const auto id : result.messages) {
					const auto item = _session->data().message(id);
					if (item && item->originalText().text.contains(QString::fromLatin1(_pendingHash))) {
						_lastHash = _pendingHash;
						_lastTime = QDateTime::currentSecsSinceEpoch();
						_pendingHash.clear();
						persist();
						return;
					}
				}
				// Failed/cancelled sends do not become the baseline for changes-only.
				if (QDateTime::currentSecsSinceEpoch() - _pendingAt >= 900) _pendingHash.clear();
			}, _confirmationLifetime);
			_confirmation->searchMessages({ .query = kMarker });
			return;
		}
		if (AutoBackup.value() && now - _lastTime >= std::clamp(Interval.value(), 1, kMaximumMinutes) * qint64(60)) {
			backup();
		}
	}
	void finish(QString message) {
		const auto show = std::exchange(_show, nullptr);
		_download.cancel();
		_timeout.cancel();
		_restoreLifetime.destroy();
		_media = nullptr;
		_document = nullptr;
		if (show && !message.isEmpty()) show->showToast(std::move(message));
	}
	void checkDownload() {
		if (!_show || !_document || !_media) return;
		auto bytes = _media->bytes();
		if (bytes.isEmpty()) {
			QFile file(_document->filepath(true));
			if (file.open(QIODevice::ReadOnly) && file.size() <= kMaximumSize) bytes = file.readAll();
		}
		if (bytes.isEmpty()) return;
		const auto show = _show;
		finish(QString());
		const auto outer = QJsonDocument::fromJson(bytes).object();
		const auto payload = QByteArray::fromBase64(outer.value(u"payload"_q).toString().toLatin1());
		const auto version = outer.value(u"version"_q).toInt();
		const auto values = QJsonDocument::fromJson(payload).object();
		const auto core = QByteArray::fromBase64(values.value(u"application"_q).toString().toLatin1());
		const auto account = QByteArray::fromBase64(values.value(u"account"_q).toString().toLatin1());
		const auto options = values.value(u"options"_q).toString();
		if (bytes.size() > kMaximumSize || outer.value(u"format"_q) != u"xenon-settings-backup"_q
			|| outer.value(u"schema"_q).toInt() != 1 || version <= 0 || version > AppVersion
			|| outer.value(u"account"_q).toString() != QString::number(_session->uniqueId())
			|| Digest(payload) != outer.value(u"sha256"_q).toString().toLatin1()
			|| core.isEmpty() || account.isEmpty() || !QJsonDocument::fromJson(options.toUtf8()).isObject()) {
			show->showToast(u"This settings backup is damaged, incompatible, or belongs to another account."_q);
			return;
		}
		// Decode into temporary instances before changing live settings.
		auto validatedCore = Core::Settings();
		validatedCore.addFromSerialized(core, version);
		auto validatedAccount = Main::SessionSettings();
		validatedAccount.addFromSerialized(account, version);
		if (version == AppVersion && (validatedCore.serialize() != core || validatedAccount.serialize() != account)) {
			show->showToast(u"This backup contains invalid settings."_q);
			return;
		}
		const auto weak = base::make_weak(this);
		show->show(Ui::MakeConfirmBox({
			.text = u"Restore settings from "_q + QLocale().toString(QDateTime::fromString(outer.value(u"created"_q).toString(), Qt::ISODate).toLocalTime(), QLocale::ShortFormat) + u"? Current settings will be replaced."_q,
			.confirmed = [=](Fn<void()> close) {
				close();
				if (!weak) return;
				if (!base::options::deserialize(options)) {
					show->showToast(u"Could not restore the backup options."_q);
					return;
				}
				App().settings().addFromSerialized(core, version);
				_session->settings().addFromSerialized(account, version);
				App().saveSettings();
				_session->saveSettingsDelayed(0);
				_lastHash = Digest(Payload(_session));
				_lastTime = QDateTime::currentSecsSinceEpoch();
				persist();
				show->show(Ui::MakeConfirmBox({
					.text = u"Settings restored. Restart Xenon to apply all changes."_q,
					.confirmed = [] { Core::Restart(); },
					.confirmText = u"Restart"_q,
					.cancelText = u"Later"_q,
				}));
			},
			.confirmText = u"Restore"_q,
			.cancelText = u"Cancel"_q,
		}));
	}
	const not_null<Main::Session*> _session;
	base::Timer _tick, _timeout, _download;
	QString _statePath;
	qint64 _lastTime = 0, _pendingAt = 0, _confirmAt = 0;
	QByteArray _lastHash, _pendingHash;
	bool _confirmBusy = false;
	std::unique_ptr<Api::MessagesSearch> _search, _confirmation;
	std::shared_ptr<ChatHelpers::Show> _show;
	std::shared_ptr<Data::DocumentMedia> _media;
	DocumentData *_document = nullptr;
	rpl::lifetime _restoreLifetime, _confirmationLifetime;
};
Service *Get(not_null<Main::Session*> session) {
	const auto i = Services.find(session.get());
	return i == Services.end() ? session->lifetime().make_state<Service>(session) : i->second;
}
} // namespace

void Start(not_null<Main::Session*> session) { Get(session); }
void Backup(not_null<Window::SessionController*> controller) { Get(&controller->session())->backup(controller->uiShow()); }
void Restore(not_null<Window::SessionController*> controller) { Get(&controller->session())->restore(controller->uiShow()); }
bool Automatic() { return AutoBackup.value(); }
void SetAutomatic(bool enabled) { AutoBackup.set(enabled); }
bool OnlyChanges() { return ChangedOnly.value(); }
void SetOnlyChanges(bool enabled) { ChangedOnly.set(enabled); }
rpl::producer<> Changes() { return rpl::merge(AutoBackup.changes(), ChangedOnly.changes(), Interval.changes()); }
QString IntervalText() { return Duration(std::clamp(Interval.value(), 1, kMaximumMinutes)); }
void ChooseInterval(not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Automatic backup interval"_q));
		const auto presets = { 15, 60, 360, 1440, 10080 };
		const auto current = std::clamp(Interval.value(), 1, kMaximumMinutes);
		const auto group = std::make_shared<Ui::RadiobuttonGroup>(ranges::contains(presets, current) ? current : 0);
		for (const auto minutes : presets) {
			box->addRow(object_ptr<Ui::Radiobutton>(box, group, minutes, Duration(minutes)));
		}
		box->addRow(object_ptr<Ui::Radiobutton>(box, group, 0, u"Custom interval (minutes)"_q));
		const auto input = box->addRow(object_ptr<Ui::InputField>(box, st::settingsDeviceName,
			rpl::single(u"1–525600 minutes"_q), QString::number(current)));
		input->setMaxLength(6);
		input->focusedChanges() | rpl::filter([](bool focused) { return focused; })
			| rpl::on_next([=] { group->setValue(0); }, box->lifetime());
		box->addButton(rpl::single(u"Save"_q), [=] {
			auto ok = true;
			const auto value = group->current() ? group->current() : input->getLastText().toInt(&ok);
			if (!ok || value < 1 || value > kMaximumMinutes) { input->showError(); return; }
			Interval.set(value);
			box->closeBox();
		});
		box->addButton(rpl::single(u"Cancel"_q), [=] { box->closeBox(); });
	}));
}
} // namespace Core::XenonSettingsBackup
