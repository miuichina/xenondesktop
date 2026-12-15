/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/thanos_effect.h"

#include "base/event_filter.h"
#include "base/qt_signal_producer.h"
#include "ui/effects/thanos_effect_renderer.h"
#include "ui/gl/gl_detection.h"
#include "ui/gl/gl_surface.h"
#include "ui/power_saving.h"
#include "ui/rp_widget.h"
#include "ui/ui_utility.h"

#ifdef Q_OS_WIN
#include "platform/win/main_window_win.h"
#include <QtCore/QRandomGenerator>
#include <QtGui/QPainter>
#endif // Q_OS_WIN

#include <QtGui/QWindow>

namespace Ui {

#ifdef Q_OS_WIN
namespace {

// Adding a QRhiWidget to a visible raster window can recreate its native
// surface and drop DWM's backdrop. Keep translucent windows on the same
// backing store for the entire dissolve.
class RasterDissolve final : public RpWidget {
public:
	using RpWidget::RpWidget;

	void add(QImage image, QRect rect) {
		const auto scale = image.devicePixelRatio();
		const auto step = std::max(1, int(std::ceil(std::sqrt(
			double(image.width()) * image.height() / kTileBudget))));
		auto &item = _items.emplace_back();
		item.start = crl::now();
		item.image = std::move(image).convertToFormat(QImage::Format_ARGB32_Premultiplied);
		const auto random = QRandomGenerator::global();
		for (auto y = 0; y < item.image.height(); y += step) {
			for (auto x = 0; x < item.image.width(); x += step) {
				const auto source = QRect(x, y, step, step).intersected(item.image.rect());
				if (transparent(item.image, source)) {
					continue;
				}
				const auto target = QRectF(
					rect.x() + x / scale,
					rect.y() + y / scale,
					source.width() / scale,
					source.height() / scale);
				const auto delay = 0.4 * x / item.image.width()
					+ 0.2 * random->generateDouble();
				const auto drift = QPointF(
					random->generateDouble() - 0.25,
					-0.25 - 0.75 * random->generateDouble()) * _travel;
				item.tiles.push_back({ source, target, drift, delay });
			}
		}
		_damage |= rect.adjusted(-_travel, -_travel, _travel, 0);
	}

	bool advance() {
		const auto now = crl::now();
		std::erase_if(_items, [&](const Item &item) {
			return now - item.start >= kDuration;
		});
		update(_damage);
		if (_items.empty()) {
			_damage = {};
			return false;
		}
		return true;
	}

	bool active() const {
		return !_items.empty();
	}

	void clear() {
		_items.clear();
		_damage = {};
	}

private:
	static constexpr auto kDuration = crl::time(900);
	static constexpr auto kTileBudget = 12000;
	struct Tile {
		QRect source;
		QRectF target;
		QPointF drift;
		double delay;
	};
	struct Item {
		QImage image;
		std::vector<Tile> tiles;
		crl::time start = 0;
	};

	static bool transparent(const QImage &image, QRect source) {
		for (auto y = source.top(); y <= source.bottom(); ++y) {
			const auto row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
			for (auto x = source.left(); x <= source.right(); ++x) {
				if (qAlpha(row[x])) {
					return false;
				}
			}
		}
		return true;
	}

	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		const auto now = crl::now();
		for (const auto &item : _items) {
			const auto progress = double(now - item.start) / kDuration;
			for (const auto &tile : item.tiles) {
				const auto t = std::max(0., (progress - tile.delay) / 0.4);
				if (t >= 1.) {
					continue;
				}
				p.setOpacity(1. - t * t);
				p.drawImage(tile.target.translated(tile.drift * t), item.image, tile.source);
			}
		}
	}

	const int _travel = fontMetrics().height() * 3;
	std::vector<Item> _items;
	QRegion _damage;
};

} // namespace
#endif // Q_OS_WIN

bool ThanosEffectFailedOnce = false;

bool ThanosEffect::Supported() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (ThanosEffectFailedOnce
		|| PowerSaving::On(PowerSaving::kChatEffects)
		|| PowerSaving::On(PowerSaving::kAnimations)) {
		return false;
	}
	if (!GL::WidgetsRhiEnabled()) {
		return false;
	}
	return GL::CheckRhiCapabilities().compute;
#else
	return false;
#endif
}

bool ThanosEffect::WindowVisible(QWidget *window) {
	if (!window || window->isHidden() || window->isMinimized()) {
		return false;
	}
	const auto handle = window->windowHandle();
	return handle && handle->isExposed();
}

void ThanosEffect::WarmUp() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (PowerSaving::On(PowerSaving::kChatEffects)
		|| PowerSaving::On(PowerSaving::kAnimations)) {
		return;
	}
	if (!GL::WidgetsRhiEnabled()) {
		return;
	}
	[[maybe_unused]] const auto capabilities = GL::CheckRhiCapabilities();
#endif
}

ThanosEffect::ThanosEffect(not_null<QWidget*> parent)
: _parent(parent)
, _animation([=] {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (_renderer && _renderer->failed()) {
		ThanosEffectFailedOnce = true;
		hideSurface();
		return;
	}
#endif
#ifdef Q_OS_WIN
	if (const auto raster = dynamic_cast<RasterDissolve*>(surfaceWidget())) {
		if (!raster->advance()) {
			hideSurface();
			_allDone.fire({});
		}
		return;
	}
#endif // Q_OS_WIN
	if (const auto w = surfaceWidget()) {
		w->update();
	}
}) {
}

ThanosEffect::~ThanosEffect() = default;

QWidget *ThanosEffect::surfaceWidget() const {
	return _surface ? _surface->rpWidget() : nullptr;
}

void ThanosEffect::ensureSurface() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	if (_surface) {
		return;
	}

#ifdef Q_OS_WIN
	if (::Platform::MicaBackdropActive(_parent)
		|| _parent->window()->testAttribute(Qt::WA_TranslucentBackground)) {
		auto raster = std::make_unique<RasterDissolve>(_parent);
		raster->setAttribute(Qt::WA_TransparentForMouseEvents);
		raster->hide();
		_surface = std::move(raster);
	} else
#endif // Q_OS_WIN
	{
		createGpuSurface();
	}

	if (const auto handle = _parent->windowHandle()) {
		base::install_event_filter(handle, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Expose && !handle->isExposed()) {
				finishNow();
			}
			return base::EventFilterResult::Continue;
		}, _lifetime);
	}
#endif
}

void ThanosEffect::createGpuSurface() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	auto renderer = std::make_unique<ThanosEffectRenderer>(
		_devicePixelRatio.value());
	_renderer = renderer.get();

	_renderer->allDone() | rpl::on_next([weak = base::make_weak(this)] {
		if (const auto strong = weak.get()) {
			strong->_animation.stop();
		}
		crl::on_main(weak, [weak] {
			if (const auto strong = weak.get()) {
				strong->hideSurface();
				strong->_allDone.fire({});
			}
		});
	}, _lifetime);

	_surface = GL::CreateSurface(
		_parent,
		GL::ChosenRenderer{
			.renderer = std::move(renderer),
			.backend = GL::Backend::QRhi,
		});
	_devicePixelRatio = _surface->dprValue();

	if (const auto w = surfaceWidget()) {
		w->setAttribute(Qt::WA_TransparentForMouseEvents);
		w->setAttribute(Qt::WA_AlwaysStackOnTop);
		w->setGeometry(_parent->rect());
		w->hide();
	}
#endif
}

void ThanosEffect::showSurface() {
	if (const auto w = surfaceWidget()) {
		w->setGeometry(_parent->rect());
		// Defer show until the current call stack returns to the event
		// loop, so that all items from a batch deletion are added
		// before the first render. Without this, w->show() triggers
		// an immediate platform compositing pass with only the first
		// item visible.
		_shown = true;
		Ui::PostponeCall(w, [=] {
			if (!_shown) {
				return;
			}
			w->show();
			w->raise();
		});
		_animation.start();
	}
}

void ThanosEffect::hideSurface() {
	_shown = false;
	_animation.stop();
	if (const auto w = surfaceWidget()) {
		w->hide();
	}
}

void ThanosEffect::finishNow() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#ifdef Q_OS_WIN
	if (const auto raster = dynamic_cast<RasterDissolve*>(surfaceWidget())) {
		if (raster->active()) {
			raster->clear();
			hideSurface();
			_allDone.fire({});
		}
		return;
	}
#endif // Q_OS_WIN
	if (!_renderer || !_renderer->hasActiveItems()) {
		return;
	}
	_renderer->finishAll();
	hideSurface();
#endif
}

void ThanosEffect::addItem(QImage snapshot, QRect rect) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
	ensureSurface();
#ifdef Q_OS_WIN
	if (const auto raster = dynamic_cast<RasterDissolve*>(surfaceWidget())) {
		raster->add(std::move(snapshot), rect);
		if (!_shown) {
			showSurface();
		}
		return;
	}
#endif // Q_OS_WIN
	if (!_renderer) {
		return;
	}

	_renderer->addItem({
		.snapshot = std::move(snapshot),
		.rect = QRectF(rect),
	});

	if (!_shown) {
		showSurface();
	}
#endif
}

bool ThanosEffect::animating() const {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0) && !defined DESKTOP_APP_DISABLE_PRIVATE_QT_API
#ifdef Q_OS_WIN
	if (const auto raster = dynamic_cast<RasterDissolve*>(surfaceWidget())) {
		return raster->active();
	}
#endif // Q_OS_WIN
	return _renderer && _renderer->hasActiveItems();
#else
	return false;
#endif
}

rpl::producer<> ThanosEffect::allDone() const {
	return _allDone.events();
}

bool ThanosEffect::FailedOnce() {
	return ThanosEffectFailedOnce;
}

void ThanosEffect::setGeometry(QRect rect) {
	if (const auto w = surfaceWidget()) {
		if (w->isVisible()) {
			w->setGeometry(rect);
		}
	}
}

void ThanosEffect::raise() {
	if (const auto w = surfaceWidget()) {
		w->raise();
	}
}

} // namespace Ui
