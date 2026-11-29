#pragma once

namespace Main { class Session; }
namespace Window { class SessionController; }

namespace Core::XenonSettingsBackup {
void Start(not_null<Main::Session*> session);
void Backup(not_null<Window::SessionController*> controller);
void Restore(not_null<Window::SessionController*> controller);
void ChooseInterval(not_null<Window::SessionController*> controller);
[[nodiscard]] bool Automatic();
void SetAutomatic(bool enabled);
[[nodiscard]] bool OnlyChanges();
void SetOnlyChanges(bool enabled);
[[nodiscard]] rpl::producer<> Changes();
[[nodiscard]] QString IntervalText();
} // namespace Core::XenonSettingsBackup
