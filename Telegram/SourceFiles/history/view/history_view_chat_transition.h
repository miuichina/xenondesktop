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

#include <QtGui/QImage>
#include <QtGui/QPixmap>

class Painter;

namespace Ui {
class ChatTheme;
class InputField;
struct ChatPaintContext;
} // namespace Ui

namespace HistoryView {

class Element;
class TopBarWidget;
struct BlurBackdrop;

enum class ChatCapture {
	Outgoing,
	Incoming,
	Closing,
};

struct ChatPanel {
	struct Part {
		QImage image;
		QPoint position;
		bool unchanged = false;
		QString content = {};
		crl::time delay = 0;
		float64 opacity = 1.;
		bool indicator = false;
	};

	struct Status {
		[[nodiscard]] crl::time prepareTransition(Status &from);
		[[nodiscard]] Status transitionFrame(
			const Status &from,
			float64 elapsed) const;
		void paintTransition(
			QPainter &p,
			const Status &from,
			float64 elapsed) const;

		QRect rect;
		std::vector<Part> words;
	};

	[[nodiscard]] static ChatPanel Grab(
		not_null<QWidget*> section,
		QRect area,
		Ui::InputField *field,
		std::initializer_list<QWidget*> buttons,
		bool captureBackground = true);

	QPixmap background;
	Fn<void(Painter&)> paintBackdrop;
	Part text;
	std::vector<Part> title;
	int lineHeight = 0;
	Status status;
	std::vector<Part> buttons;
};

struct ChatSnapshot {
	[[nodiscard]] static ChatSnapshot Grab(
		ChatCapture mode,
		not_null<QWidget*> section,
		not_null<QWidget*> scroll,
		not_null<TopBarWidget*> bar,
		Fn<ChatPanel(QRect)> compose);

	QRect geometry;
	int top = 0;
	int bottom = 0;
	QPixmap image;
	ChatPanel header;
	ChatPanel footer;
};

class ChatTransition final {
public:
	void open(Fn<void()> position);
	void replace(
		not_null<Ui::RpWidget*> section,
		ChatSnapshot previous,
		ChatSnapshot current,
		not_null<Ui::ChatTheme*> theme,
		Ui::InputField *field,
		Fn<BlurBackdrop(QRect)> backdrop);
	void close(not_null<Ui::RpWidget*> parent, ChatSnapshot previous);
	void finishPanels(Fn<void()> position);
	void stop();
	[[nodiscard]] bool animating() const { return _slide.animating(); }
	[[nodiscard]] float64 progress() const { return _slide.value(1.); }
	[[nodiscard]] crl::time started() const { return _started; }

private:
	void showOverlay(
		not_null<Ui::RpWidget*> parent,
		QRect geometry,
		crl::time duration,
		Fn<void(Painter&, float64)> paint);

	crl::time _started = 0;
	std::unique_ptr<Ui::RpWidget> _outgoing;
	Ui::Animations::Simple _slide;
	Ui::Animations::Simple _overlayTime;
};

class MessageReveal final {
public:
	void setup(not_null<QWidget*> section, Fn<void(bool)> invalidate);
	void request();
	[[nodiscard]] bool acceptsLoads() const;
	void loaded(FullMsgId id);
	void forget(FullMsgId id);
	void viewportChanged();
	[[nodiscard]] bool pending() const { return _opening || _checkLoaded; }
	[[nodiscard]] bool animating() const { return _opening || !_starts.empty(); }
	[[nodiscard]] QRect area(
		not_null<QWidget*> list,
		int visibleTop,
		int visibleBottom) const;
	void add(not_null<const Element*> view);
	void start(not_null<Ui::RpWidget*> list, bool loadedEmpty);
	[[nodiscard]] float64 opacity(not_null<const Element*> view) const;
	void draw(
		QPainter &p,
		not_null<const Element*> view,
		const Ui::ChatPaintContext &context) const;

private:
	QWidget *_section = nullptr;
	Fn<void(bool)> _invalidate;
	bool _opening = false;
	bool _checkLoaded = false;
	base::flat_set<FullMsgId> _loaded;
	std::vector<FullMsgId> _batch;
	base::flat_map<FullMsgId, float64> _starts;
	Ui::Animations::Simple _elapsed;
};

} // namespace HistoryView
