/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_chat_transition.h"

#include "history/history_item.h"
#include "history/view/history_view_blocked.h"
#include "history/view/history_view_element.h"
#include "ui/chat/chat_style.h"
#include "ui/painter.h"

namespace HistoryView {
namespace {

constexpr auto kSwitchDuration = crl::time(300);
constexpr auto kMessageDuration = crl::time(200);
constexpr auto kMessageDelay = crl::time(50);

void PaintPrevious(
		QPainter &p,
		const ChatSnapshot &previous,
		float64 progress) {
	const auto &image = previous.image;
	const auto ratio = image.devicePixelRatioF();
	const auto size = image.deviceIndependentSize().toSize();
	const auto top = previous.top;
	const auto bottom = previous.bottom;
	const auto paint = [&](int y, int height, int shift) {
		if (height > 0) {
			p.drawPixmap(
				QRect(0, y + shift, size.width(), height),
				image,
				QRectF(0, y * ratio, image.width(), height * ratio));
		}
	};
	paint(0, top, anim::interpolate(0, -top, progress));
	paint(bottom, size.height() - bottom,
		anim::interpolate(0, size.height() - bottom, progress));
	p.setOpacity(1. - progress);
	paint(top, bottom - top, 0);
}

} // namespace

void ChatTransition::start(
		not_null<Ui::RpWidget*> section,
		ChatSnapshot previous,
		Fn<void()> position) {
	stop();
	_started = crl::now();
	if (!previous.image.isNull()) {
		_outgoing = std::make_unique<Ui::RpWidget>(section);
		_outgoing->setAttribute(Qt::WA_TransparentForMouseEvents);
		_outgoing->setGeometry(section->rect());
		_outgoing->paintRequest() | rpl::on_next([
			this,
			previous = std::move(previous)
		] {
			auto p = QPainter(_outgoing.get());
			PaintPrevious(p, previous, progress());
		}, _outgoing->lifetime());
		_outgoing->show();
	}
	_slide.start([this, position] {
		if (!animating()) {
			_outgoing = nullptr;
		} else if (_outgoing) {
			_outgoing->update();
		}
		position();
	}, 0., 1., kSwitchDuration, anim::easeOutQuint);
	position();
}

void ChatTransition::stop() {
	_slide.stop();
	_outgoing = nullptr;
	_started = 0;
}

void MessageReveal::request() {
	_elapsed.stop();
	_delays.clear();
	_pending = true;
}

void MessageReveal::add(not_null<const Element*> view) {
	if (!view->isHidden() && !IsHiddenByBlock(view)) {
		_delays.emplace(view->data()->fullId(), _delays.size() * kMessageDelay);
	}
}

void MessageReveal::start(not_null<Ui::RpWidget*> list, bool loadedEmpty) {
	// Wait for history without animating later arrivals in a loaded empty chat.
	_pending = _delays.empty() && !loadedEmpty;
	if (_delays.empty()) {
		return;
	}
	const auto duration = (int(_delays.size()) - 1) * kMessageDelay
		+ kMessageDuration;
	_elapsed.start([this, list, duration](float64 elapsed) {
		if (elapsed >= duration) {
			_delays.clear();
			_elapsed.stop();
		}
		list->update();
	}, 0., float64(duration), duration, anim::linear);
}

float64 MessageReveal::opacity(not_null<const Element*> view) const {
	if (_delays.empty()) {
		return 1.;
	}
	const auto i = _delays.find(view->data()->fullId());
	if (i == _delays.end()) {
		return 1.;
	}
	const auto elapsed = _elapsed.value(i->second + kMessageDuration) - i->second;
	return anim::easeOutQuint(1., std::clamp(elapsed / kMessageDuration, 0., 1.));
}

void MessageReveal::draw(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context) const {
	const auto alpha = opacity(view);
	if (alpha <= 0.) {
		return;
	} else if (alpha >= 1.) {
		view->draw(p, context);
		return;
	}
	// Blend the complete row once, including media that changes painter opacity.
	const auto clip = context.clip.intersected(
		QRect(0, 0, view->width(), view->height()));
	if (clip.isEmpty()) {
		return;
	}
	const auto ratio = p.device()->devicePixelRatioF();
	auto buffer = QImage(clip.size() * ratio, QImage::Format_ARGB32_Premultiplied);
	buffer.setDevicePixelRatio(ratio);
	buffer.fill(Qt::transparent);
	{
		auto row = QPainter(&buffer);
		row.translate(-clip.topLeft());
		view->draw(row, context);
	}
	const auto fade = ScopedPainterOpacity(p, alpha);
	p.drawImage(clip.topLeft(), buffer);
}

} // namespace HistoryView
