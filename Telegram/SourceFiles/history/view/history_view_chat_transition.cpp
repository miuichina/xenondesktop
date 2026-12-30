/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_chat_transition.h"

#include "core/xenon_chat_settings.h"
#include "history/history_item.h"
#include "history/view/history_view_blocked.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_top_bar_blur.h"
#include "history/view/history_view_top_bar_widget.h"
#include "ui/chat/chat_style.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/widgets/fields/input_field.h"
#include "window/section_widget.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

namespace HistoryView {
namespace {

constexpr auto kSwitchDuration = crl::time(300);
constexpr auto kStatusDelay = crl::time(50);
constexpr auto kWordDelay = crl::time(25);
constexpr auto kDisappearDuration = crl::time(150);
constexpr auto kMessageDuration = crl::time(200);
constexpr auto kMessageDelay = crl::time(35);

[[nodiscard]] bool SameText(const ChatPanel::Part &a, const ChatPanel::Part &b) {
	if (a.image.isNull() || b.image.isNull()) {
		return false;
	} else if (a.indicator || b.indicator) {
		return a.indicator && b.indicator && a.image.size() == b.image.size();
	}
	return (a.content.isEmpty() && b.content.isEmpty())
		? (a.image == b.image)
		: (a.content == b.content);
}

[[nodiscard]] QRect WordRect(const ChatPanel::Part &word) {
	return QRect(word.position, word.image.deviceIndependentSize().toSize());
}

[[nodiscard]] crl::time MatchWords(
		std::vector<ChatPanel::Part> &from,
		std::vector<ChatPanel::Part> &to,
		int lineHeight) {
	auto paired = std::vector<ChatPanel::Part>(to.size());
	const auto pair = [&](int i, ChatPanel::Part &was) {
		paired[i] = base::take(was);
		to[i].unchanged = true;
	};
	const auto count = std::min(from.size(), to.size());
	for (auto i = 0; i != count; ++i) {
		if (SameText(from[i], to[i])) {
			pair(i, from[i]);
		}
	}
	for (auto i = 0; i != to.size(); ++i) {
		if (!to[i].unchanged) {
			const auto was = ranges::find_if(from, [&](const auto &part) {
				return SameText(part, to[i]);
			});
			if (was != end(from)) {
				pair(i, *was);
			}
		}
	}

	const auto stagger = Core::XenonChatSettings::AnimateWordByWord.value();
	const auto step = [&](const ChatPanel::Part &word) {
		return (stagger && !(word.content.size() == 1
			&& word.content.front().isPunct())) ? kWordDelay : crl::time(0);
	};
	auto last = crl::time(0);
	auto delay = crl::time(0);
	for (auto &word : from) {
		if (!word.image.isNull() && !word.indicator) {
			word.delay = delay;
			last = delay;
			delay += step(word);
		}
	}
	const auto clearTime = [&](QRect box, int first) {
		auto result = crl::time(0);
		for (auto j = first; j < from.size(); ++j) {
			const auto &old = from[j];
			if (old.indicator || old.image.isNull()) {
				continue;
			}
			const auto other = WordRect(old);
			if (!box.intersects(other)) {
				continue;
			}
			// Invert easeOutQuint at the point the next word clears this row.
			const auto distance = other.bottom() + 1 - box.top();
			const auto left = std::max(0., 1. - float64(distance) / lineHeight);
			const auto wait = kSwitchDuration * (1. - std::pow(left, .2));
			accumulate_max(result, old.delay + crl::time(std::ceil(wait)));
		}
		return result;
	};
	auto slideDelay = crl::time(0);
	if (lineHeight > 0 && ranges::any_of(to, &ChatPanel::Part::indicator)) {
		for (auto i = 0; i != to.size(); ++i) {
			const auto &word = to[i];
			if (!word.unchanged || word.indicator
				|| paired[i].position.x() == word.position.x()) {
				continue;
			}
			const auto path = WordRect(paired[i]).united(WordRect(word));
			accumulate_max(slideDelay, clearTime(path, 0));
		}
		accumulate_max(last, slideDelay);
	}
	delay = 0;
	for (auto i = 0; i != to.size(); ++i) {
		auto &word = to[i];
		if (word.indicator) {
			continue;
		} else if (word.unchanged) {
			if (paired[i].position.x() != word.position.x()) {
				word.delay = slideDelay;
			}
			continue;
		}
		if (stagger && lineHeight > 0) {
			accumulate_max(delay, clearTime(WordRect(word), i + 1));
		}
		word.delay = delay;
		accumulate_max(last, delay);
		delay += step(word);
	}
	for (auto &part : from) {
		if (!part.image.isNull()) {
			paired.push_back(std::move(part));
		}
	}
	from = std::move(paired);
	return last;
}

void MatchPanel(ChatPanel &from, ChatPanel &to) {
	to.text.unchanged = SameText(from.text, to.text);
	const auto count = std::min(from.buttons.size(), to.buttons.size());
	for (auto i = 0; i != count; ++i) {
		auto &button = to.buttons[i];
		button.unchanged = !button.image.isNull()
			&& (button.image == from.buttons[i].image);
	}
}

void DrawPart(
		QPainter &p,
		const ChatPanel::Part &part,
		QPoint position,
		float64 alpha) {
	if (!part.image.isNull() && alpha > 0.) {
		p.setOpacity(alpha);
		p.drawImage(position, part.image);
	}
}

[[nodiscard]] QPoint MovePart(QPoint a, QPoint b, float64 ratio) {
	return QPoint(
		anim::interpolate(a.x(), b.x(), ratio),
		anim::interpolate(a.y(), b.y(), ratio));
}

template <typename Callback>
void VisitWords(
		const std::vector<ChatPanel::Part> &before,
		const std::vector<ChatPanel::Part> &after,
		int height,
		crl::time start,
		float64 elapsed,
		Callback draw) {
	const auto ratio = [&](const ChatPanel::Part &part) {
		const auto t = (elapsed - start - part.delay) / kSwitchDuration;
		return anim::easeOutQuint(1., std::clamp(t, 0., 1.));
	};
	for (auto i = 0; i != after.size(); ++i) {
		const auto &word = after[i];
		const auto t = ratio(word);
		if (word.unchanged) {
			const auto &old = before[i];
			draw(
				word,
				MovePart(old.position, word.position, t),
				old.opacity + (1. - old.opacity) * t);
		} else {
			const auto dy = anim::interpolate(height, 0, t);
			draw(word, word.position + QPoint(0, dy), t);
		}
	}
	for (auto i = after.size(); i < before.size(); ++i) {
		const auto &word = before[i];
		const auto t = ratio(word);
		const auto dy = anim::interpolate(0, height, t);
		draw(word, word.position - QPoint(0, dy), word.opacity * (1. - t));
	}
}

void PaintWords(
		QPainter &p,
		const std::vector<ChatPanel::Part> &before,
		const std::vector<ChatPanel::Part> &after,
		int height,
		crl::time start,
		float64 elapsed) {
	VisitWords(before, after, height, start, elapsed, [&](
			const ChatPanel::Part &word,
			QPoint position,
			float64 opacity) {
		DrawPart(p, word, position, opacity);
	});
}

void PaintPanel(
		QPainter &p,
		QRect area,
		bool bottom,
		const ChatPanel &from,
		const ChatPanel &to,
		float64 progress,
		float64 elapsed) {
	if (area.isEmpty()) {
		return;
	}
	p.save();
	p.setClipRect(area, Qt::IntersectClip);
	const auto drawBase = [&](const QPixmap &image, float64 alpha) {
		const auto height = image.deviceIndependentSize().toSize().height();
		const auto y = bottom ? area.bottom() + 1 - height : area.y();
		p.setOpacity(alpha);
		p.drawPixmap(0, y, image);
	};
	// The live controls have already painted underneath us. Replace their
	// pixels (including alpha on Mica) before drawing the moving text once.
	p.setCompositionMode(QPainter::CompositionMode_Source);
	// Crop the taller panel at its moving edge instead of stretching its contents.
	if (!bottom && to.paintBackdrop) {
		// The new title background and the exposed pinned controls are live.
		// Only the departing panel still needs its captured pixels.
		drawBase(from.background, 1. - progress);
	} else if (to.paintBackdrop) {
		// The incoming background is already live, including the part behind
		// a growing reply. Only the controls are in the incoming snapshot.
		const auto y = area.bottom() + 1
			- to.background.deviceIndependentSize().toSize().height();
		if (y > area.y()) {
			p.save();
			p.setClipRect(0, area.y(), area.width(), y - area.y(), Qt::IntersectClip);
			drawBase(from.background, 1.);
			p.restore();
		}
		p.save();
		p.setClipRect(0, y, area.width(), area.bottom() + 1 - y, Qt::IntersectClip);
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		drawBase(to.background, 1.);
		p.setCompositionMode(QPainter::CompositionMode_Source);
		drawBase(from.background, 1. - progress);
		p.restore();
	} else if (from.background.height() >= to.background.height()) {
		drawBase(from.background, 1.);
		drawBase(to.background, progress);
	} else {
		drawBase(to.background, 1.);
		drawBase(from.background, 1. - progress);
	}
	p.setCompositionMode(QPainter::CompositionMode_SourceOver);
	const auto drawText = [&](const ChatPanel &panel, float64 shift, float64 alpha) {
		p.save();
		if (!panel.status.rect.isEmpty()) {
			auto clip = area;
			clip.setBottom(panel.status.rect.top() - 1);
			p.setClipRect(clip, Qt::IntersectClip);
		}
		const auto dy = anim::interpolate(0, panel.lineHeight, shift);
		DrawPart(p, panel.text, panel.text.position + QPoint(0, dy), alpha);
		p.restore();
	};
	if (to.text.unchanged) {
		DrawPart(
			p,
			to.text,
			MovePart(from.text.position, to.text.position, progress),
			1.);
	} else {
		drawText(from, -progress, 1. - progress);
		drawText(to, 1. - progress, progress);
	}
	const auto status = from.status.rect.united(to.status.rect);
	if (!from.title.empty()) {
		p.save();
		if (!status.isEmpty()) {
			auto clip = area;
			clip.setBottom(status.top() - 1);
			p.setClipRect(clip, Qt::IntersectClip);
		}
		PaintWords(
			p,
			from.title,
			to.title,
			std::max(from.lineHeight, to.lineHeight),
			0,
			elapsed);
		p.restore();
	}
	to.status.paintTransition(p, from.status, elapsed);
	const auto count = std::max(from.buttons.size(), to.buttons.size());
	const auto empty = ChatPanel::Part();
	for (auto i = 0; i != count; ++i) {
		const auto &a = (i < from.buttons.size()) ? from.buttons[i] : empty;
		const auto &b = (i < to.buttons.size()) ? to.buttons[i] : empty;
		const auto position = a.image.isNull() ? b.position
			: b.image.isNull() ? a.position
			: MovePart(a.position, b.position, progress);
		if (b.unchanged) {
			DrawPart(p, b, position, 1.);
		} else {
			DrawPart(p, a, position, 1. - progress);
			DrawPart(p, b, position, progress);
		}
	}
	p.restore();
}

[[nodiscard]] QPixmap WallpaperStrip(
		not_null<Ui::ChatTheme*> theme,
		QSize size,
		int from,
		int till) {
	if (till <= from) {
		return {};
	}
	const auto rect = QRect(0, from, size.width(), till - from);
	const auto ratio = style::DevicePixelRatio();
	auto image = QPixmap(rect.size() * ratio);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.translate(-rect.topLeft());
	Window::SectionWidget::PaintBackground(p, theme, size, rect, true);
	return image;
}

} // namespace

crl::time ChatPanel::Status::prepareTransition(Status &from) {
	if (from.words.empty() && words.empty()) {
		return 0;
	}
	return kSwitchDuration + kStatusDelay
		+ MatchWords(from.words, words, from.rect.united(rect).height());
}

auto ChatPanel::Status::transitionFrame(
		const Status &from,
		float64 elapsed) const -> Status {
	auto result = Status();
	result.rect = from.rect.united(rect);
	VisitWords(
		from.words,
		words,
		result.rect.height(),
		kStatusDelay,
		elapsed,
		[&](const Part &word, QPoint position, float64 opacity) {
			const auto box = QRect(position, WordRect(word).size());
			if (opacity > 0. && result.rect.intersects(box)) {
				result.words.push_back({
					.image = word.image,
					.position = position,
					.content = word.content,
					.opacity = opacity,
					.indicator = word.indicator,
				});
			}
		});
	return result;
}

void ChatPanel::Status::paintTransition(
		QPainter &p,
		const Status &from,
		float64 elapsed) const {
	const auto area = from.rect.united(rect);
	if (!area.isEmpty()) {
		p.save();
		p.setClipRect(area, Qt::IntersectClip);
		PaintWords(p, from.words, words, area.height(), kStatusDelay, elapsed);
		p.restore();
	}
}

ChatPanel ChatPanel::Grab(
		not_null<QWidget*> section,
		QRect area,
		Ui::InputField *field,
		std::initializer_list<QWidget*> buttons,
		bool captureBackground) {
	auto result = ChatPanel();
	if (area.isEmpty()) {
		return result;
	}
	// QWidget::render skips hidden children but still subtracts the region
	// of visible opaque children. Restore both flags without hiding the field
	// through QWidget::hide(), which would move keyboard focus.
	const auto ratio = style::DevicePixelRatio();
	const auto setHidden = [](QWidget *widget, bool hidden, bool visible) {
		widget->setAttribute(Qt::WA_WState_Hidden, hidden);
		widget->setAttribute(Qt::WA_WState_Visible, visible);
		widget->resize(widget->size()); // Recalculate the opaque child region.
	};
	auto hidden = std::vector<std::pair<QPointer<QWidget>, bool>>();
	const auto restore = gsl::finally([&] {
		for (const auto &[widget, visible] : hidden) {
			if (widget) {
				setHidden(widget, false, visible);
			}
		}
	});
	const auto grab = [&](QWidget *widget) -> Part {
		if (!widget || !section->isAncestorOf(widget)
			|| !widget->isVisibleTo(section)) {
			return {};
		}
		const auto point = widget->mapTo(section, QPoint());
		if (!area.intersects(QRect(point, widget->size()))) {
			return {};
		}
		auto image = QImage(
			widget->size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		image.setDevicePixelRatio(ratio);
		image.fill(Qt::transparent);
		{
			auto p = QPainter(&image);
			Ui::RenderWidget(p, widget);
		}
		if (captureBackground) {
			hidden.emplace_back(widget, widget->isVisible());
			setHidden(widget, true, false);
		}
		return { std::move(image), point };
	};
	if (field) {
		result.text = grab(field);
		const auto &draft = field->getTextWithTags().text;
		result.text.content = draft.isEmpty() ? field->accessibilityName() : draft;
		result.lineHeight = field->st().style.font->height;
	}
	result.buttons.reserve(buttons.size());
	for (const auto button : buttons) {
		result.buttons.push_back(grab(button));
	}
	if (!captureBackground) {
		return result;
	}
	result.background = QPixmap(area.size() * ratio);
	result.background.setDevicePixelRatio(ratio);
	result.background.fill(Qt::transparent);
	{
		auto p = QPainter(&result.background);
		Ui::RenderWidget(p, section, QPoint(), area);
	}
	return result;
}

ChatSnapshot ChatSnapshot::Grab(
		ChatCapture mode,
		not_null<QWidget*> section,
		not_null<QWidget*> scroll,
		not_null<TopBarWidget*> bar,
		Fn<ChatPanel(QRect)> compose) {
	const auto snapshot = BlurSnapshot(section);
	Ui::SendPendingMoveResizeEvents(section);
	const auto size = section->size();
	auto result = ChatSnapshot();
	result.geometry = section->geometry();
	result.top = std::clamp(scroll->y(), 0, size.height());
	result.bottom = std::clamp(
		scroll->y() + scroll->height(),
		result.top,
		size.height());
	if (mode == ChatCapture::Closing) {
		result.image = Ui::GrabWidget(section);
		return result;
	}
	if (mode == ChatCapture::Outgoing && result.bottom > result.top) {
		result.image = Ui::GrabWidget(section, {
			0, result.top, size.width(), result.bottom - result.top });
	}
	result.header = bar->grabPanel(
		section,
		{ 0, 0, size.width(), result.top },
		mode == ChatCapture::Incoming);
	result.footer = compose({
		0, result.bottom, size.width(), size.height() - result.bottom });
	return result;
}

void ChatTransition::open(Fn<void()> position) {
	stop();
	_started = crl::now();
	_slide.start(position, 0., 1., kSwitchDuration, anim::easeOutQuint);
	position();
}

void ChatTransition::showOverlay(
		not_null<Ui::RpWidget*> parent,
		QRect geometry,
		crl::time duration,
		Fn<void(Painter&, float64)> paint) {
	_outgoing = std::make_unique<Ui::RpWidget>(parent);
	_outgoing->setAttribute(Qt::WA_TransparentForMouseEvents);
	_outgoing->setGeometry(geometry);
	_outgoing->paintRequest() | rpl::on_next([this, paint = std::move(paint)] {
		auto p = Painter(_outgoing.get());
		paint(p, _overlayTime.value(1.));
	}, _outgoing->lifetime());
	_overlayTime.start([this](float64 time) {
		if (time >= 1.) {
			_outgoing = nullptr;
			_overlayTime.stop();
		} else {
			_outgoing->update();
		}
	}, 0., 1., duration, anim::linear);
	parent->sizeValue() | rpl::skip(1) | rpl::on_next([this] {
		_outgoing->hide();
	}, _outgoing->lifetime());
	_outgoing->show();
}

void ChatTransition::replace(
		not_null<Ui::RpWidget*> section,
		ChatSnapshot previous,
		ChatSnapshot current,
		not_null<Ui::ChatTheme*> theme,
		Ui::InputField *field,
		Fn<BlurBackdrop(QRect)> backdrop) {
	stop();
	_started = crl::now();
	MatchPanel(previous.header, current.header);
	MatchPanel(previous.footer, current.footer);
	auto &oldHeader = previous.header;
	auto &newHeader = current.header;
	const auto titleDelay = MatchWords(
		oldHeader.title,
		newHeader.title,
		std::max(oldHeader.lineHeight, newHeader.lineHeight));
	const auto duration = std::max(
		kSwitchDuration + titleDelay,
		newHeader.status.prepareTransition(oldHeader.status));
	const auto size = section->size();
	// Cover the final controls where the new panel is still growing.
	const auto above = current.header.paintBackdrop
		? QPixmap()
		: WallpaperStrip(theme, size, previous.top, current.top);
	const auto below = current.footer.paintBackdrop
		? QPixmap()
		: WallpaperStrip(theme, size, current.bottom, previous.bottom);
	showOverlay(section, section->rect(), duration, [
		duration,
		size,
		above,
		below,
		backdrop = std::move(backdrop),
		from = std::move(previous),
		to = std::move(current)
	](Painter &p, float64 time) {
		const auto elapsed = time * duration;
		const auto progress = anim::easeOutQuint(1.,
			std::min(1., elapsed / kSwitchDuration));
		const auto fade = std::min(1., elapsed / kDisappearDuration);
		const auto top = anim::interpolate(from.top, to.top, progress);
		const auto bottom = anim::interpolate(from.bottom, to.bottom, progress);
		// Replace the live controls even if the wallpaper itself is translucent.
		p.setCompositionMode(QPainter::CompositionMode_Source);
		if (to.header.paintBackdrop) {
			to.header.paintBackdrop(p);
			if (top < to.top) {
				// Mask only the unrevealed part of the pin. Sample the full strip
				// so the blur radius and source stay fixed while its edge moves.
				const auto strip = QRect(0, from.top, size.width(), to.top - from.top);
				p.save();
				p.setClipRect(0, top, size.width(), to.top - top, Qt::IntersectClip);
				p.QPainter::fillRect(strip, Qt::transparent);
				p.setCompositionMode(QPainter::CompositionMode_SourceOver);
				PaintBlurBackdrop(p, strip, backdrop(strip), st::historyPinnedBg->c);
				p.restore();
			}
		} else {
			p.drawPixmap(0, from.top, above);
		}
		if (to.footer.paintBackdrop) {
			p.save();
			const auto area = QRect(0, to.bottom, size.width(), size.height() - to.bottom);
			p.setClipRect(area, Qt::IntersectClip);
			p.fillRect(area, Qt::transparent);
			p.setCompositionMode(QPainter::CompositionMode_SourceOver);
			to.footer.paintBackdrop(p);
			p.restore();
		} else {
			p.drawPixmap(0, to.bottom, below);
		}
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		if (fade < 1.) {
			p.save();
			p.setClipRect(0, top, size.width(), bottom - top, Qt::IntersectClip);
			p.setOpacity(1. - anim::easeOutQuint(1., fade));
			p.drawPixmap(0, from.top, from.image);
			p.restore();
		}
		PaintPanel(p, { 0, 0, size.width(), top },
			false, from.header, to.header, progress, elapsed);
		PaintPanel(p, { 0, bottom, size.width(), size.height() - bottom },
			true, from.footer, to.footer, progress, elapsed);
	});
	if (field) {
		// Show live input immediately when typing or restoring a newer draft.
		field->changes() | rpl::on_next([this] {
			_outgoing->hide();
		}, _outgoing->lifetime());
	}
}

void ChatTransition::close(
		not_null<Ui::RpWidget*> parent,
		ChatSnapshot previous) {
	stop();
	const auto geometry = previous.geometry;
	showOverlay(parent, geometry, kDisappearDuration, [
		from = std::move(previous)
	](Painter &p, float64 time) {
		const auto progress = anim::easeOutQuint(1., time);
		const auto width = from.geometry.width();
		const auto height = from.geometry.height();
		const auto tail = height - from.bottom;
		p.setOpacity(1. - progress);
		const auto draw = [&](int y, int h, int shift) {
			if (h > 0) {
				p.setClipRect(0, y + shift, width, h);
				p.drawPixmap(0, shift, from.image);
			}
		};
		draw(0, from.top, anim::interpolate(0, -from.top, progress));
		draw(from.top, from.bottom - from.top, 0);
		draw(from.bottom, tail, anim::interpolate(0, tail, progress));
	});
}

void ChatTransition::finishPanels(Fn<void()> position) {
	const auto sliding = _slide.animating();
	_overlayTime.stop();
	_outgoing = nullptr;
	if (sliding) {
		_slide.stop();
		position();
	}
}

void ChatTransition::stop() {
	_slide.stop();
	_overlayTime.stop();
	_outgoing = nullptr;
	_started = 0;
}

void MessageReveal::setup(not_null<QWidget*> section, Fn<void(bool)> invalidate) {
	_section = section;
	_invalidate = std::move(invalidate);
}

void MessageReveal::request() {
	_elapsed.stop();
	_starts.clear();
	_opening = true;
	_invalidate(true);
}

bool MessageReveal::acceptsLoads() const {
	return _section && Core::XenonChatSettings::AnimateChatPanels.value()
		&& !anim::Disabled();
}

void MessageReveal::loaded(FullMsgId id) {
	_loaded.emplace(id);
	_checkLoaded = true;
}

void MessageReveal::forget(FullMsgId id) {
	_loaded.remove(id);
}

void MessageReveal::viewportChanged() {
	_checkLoaded = !_loaded.empty();
}

QRect MessageReveal::area(
		not_null<QWidget*> list,
		int visibleTop,
		int visibleBottom) const {
	if (!BlurEffectsEnabled(_section)) {
		return QRect(0, visibleTop, list->width(), visibleBottom - visibleTop);
	}
	// Include the strips sampled by the panels. The cache's look-ahead
	// margin must wait until it actually scrolls into view.
	const auto padding = st::topBarBlurRadius;
	return _section->rect().translated(-list->mapTo(_section, QPoint()))
		.adjusted(0, -padding, 0, padding);
}

void MessageReveal::add(not_null<const Element*> view) {
	const auto id = view->data()->fullId();
	if ((_loaded.remove(id) || _opening)
		&& !_starts.contains(id)
		&& !view->isHidden() && !IsHiddenByBlock(view)) {
		_batch.push_back(id);
	}
}

void MessageReveal::start(not_null<Ui::RpWidget*> list, bool loadedEmpty) {
	_checkLoaded = false;
	if (!acceptsLoads()) {
		_opening = false;
		_elapsed.stop();
		_starts.clear();
		_loaded.clear();
		_batch.clear();
		_invalidate(true);
		return;
	}
	_opening = _opening && _batch.empty() && !loadedEmpty;
	if (_batch.empty()) {
		return;
	}
	// A second page can arrive while the first is still fading in. Preserve
	// the running timeline and stagger only the newly visible rows.
	const auto continuing = !_starts.empty();
	const auto now = _elapsed.value(0.);
	auto next = now;
	for (const auto id : _batch) {
		_starts.emplace(id, next);
		next += kMessageDelay;
	}
	_batch.clear();
	auto until = now;
	for (const auto &[id, start] : _starts) {
		until = std::max(until, start + kMessageDuration);
	}
	_elapsed.start([this, list, until](float64 elapsed) {
		if (elapsed >= until) {
			_starts.clear();
			_elapsed.stop();
		} else {
			// Continuous scrolling may keep extending the same animation.
			for (auto i = begin(_starts); i != end(_starts);) {
				if (i->second + kMessageDuration <= elapsed) {
					i = _starts.erase(i);
				} else {
					++i;
				}
			}
		}
		list->update();
		_invalidate(_starts.empty());
	}, now, until, crl::time(std::ceil(until - now)), anim::linear);
	_invalidate(!continuing);
}

float64 MessageReveal::opacity(not_null<const Element*> view) const {
	// Panel snapshots can be taken before the list gets its first paint.
	if (_opening
		|| (!_loaded.empty() && _loaded.contains(view->data()->fullId()))) {
		return 0.;
	} else if (_starts.empty()) {
		return 1.;
	}
	const auto i = _starts.find(view->data()->fullId());
	if (i == _starts.end()) {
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
