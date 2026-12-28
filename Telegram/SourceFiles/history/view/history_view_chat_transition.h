/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_msg_id.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

#include <QtGui/QPixmap>

namespace Ui {
struct ChatPaintContext;
} // namespace Ui

namespace HistoryView {

class Element;

struct ChatSnapshot {
	QPixmap image;
	int top = 0;
	int bottom = 0;
};

class ChatTransition final {
public:
	void start(
		not_null<Ui::RpWidget*> section,
		ChatSnapshot previous,
		Fn<void()> position);
	void stop();
	[[nodiscard]] bool animating() const { return _slide.animating(); }
	[[nodiscard]] float64 progress() const { return _slide.value(1.); }
	[[nodiscard]] crl::time started() const { return _started; }

private:
	crl::time _started = 0;
	std::unique_ptr<Ui::RpWidget> _outgoing;
	Ui::Animations::Simple _slide;
};

class MessageReveal final {
public:
	void request();
	[[nodiscard]] bool pending() const { return _pending; }
	void add(not_null<const Element*> view);
	void start(not_null<Ui::RpWidget*> list, bool loadedEmpty);
	[[nodiscard]] float64 opacity(not_null<const Element*> view) const;
	void draw(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context) const;

private:
	bool _pending = false;
	base::flat_map<FullMsgId, crl::time> _delays;
	Ui::Animations::Simple _elapsed;
};

} // namespace HistoryView
