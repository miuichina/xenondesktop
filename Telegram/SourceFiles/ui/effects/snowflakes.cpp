/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/snowflakes.h"

#include "core/xenon_chat_settings.h"
#include "ui/effects/snow_drift.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rp_widget.h"

#include "styles/style_widgets.h"

#include <QtCore/QRandomGenerator>
#include <QtCore/QtMath>

namespace Ui {
namespace {

[[nodiscard]] QImage PrepareSnowflake(QBrush brush) {
	constexpr auto kPenWidth = 1.;
	constexpr auto kTailCount = 6;
	constexpr auto kAngle = (-M_PI / 2.);
	constexpr auto kTailSize = 6.;
	constexpr auto kSubtailPositionRatio = 2 / 3.;
	constexpr auto kSubtailSize = kTailSize / 3;
	constexpr auto kSubtailAngle1 = -M_PI / 6.;
	constexpr auto kSubtailAngle2 = -M_PI - kSubtailAngle1;
	constexpr auto kSpriteSize = (kTailSize + kPenWidth / 2.) * 2;

	const auto x = float64(style::ConvertScaleExact(kSpriteSize / 2.));
	const auto y = float64(style::ConvertScaleExact(kSpriteSize / 2.));
	const auto tailSize = style::ConvertScaleExact(kTailSize);
	const auto subtailSize = style::ConvertScaleExact(kSubtailSize);
	const auto endTail = QPointF(
		std::cos(kAngle) * tailSize,
		std::sin(kAngle) * tailSize);
	const auto startSubtail = endTail * kSubtailPositionRatio;
	const auto endSubtail1 = startSubtail + QPointF(
		subtailSize * std::cos(kSubtailAngle1),
		subtailSize * std::sin(kSubtailAngle1));
	const auto endSubtail2 = startSubtail + QPointF(
		subtailSize * std::cos(kSubtailAngle2),
		subtailSize * std::sin(kSubtailAngle2));

	const auto pen = QPen(
		std::move(brush),
		style::ConvertScaleExact(kPenWidth),
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);

	const auto s = style::ConvertScaleExact(kSpriteSize)
		* style::DevicePixelRatio();
	auto result = QImage(QSize(s, s), QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(style::DevicePixelRatio());
	result.fill(Qt::transparent);
	{
		auto p = QPainter(&result);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		p.translate(x, y);
		const auto step = 360. / kTailCount;
		for (auto i = 0; i < kTailCount; i++) {
			p.rotate(step);
			p.drawLine(QPointF(), endTail);
			p.drawLine(startSubtail, endSubtail1);
			p.drawLine(startSubtail, endSubtail2);
		}
	}
	return result;
}

} // namespace

void SetupSnowflakes(
		not_null<RpWidget*> widget,
		rpl::producer<bool> enabled,
		Fn<bool()> hasComposer) {
	const auto active = widget->lifetime().make_state<rpl::lifetime>();
	rpl::combine(
		std::move(enabled),
		widget->shownValue(),
		anim::Disables(),
		PowerSaving::OnValue(PowerSaving::kChatBackground)
	) | rpl::map([](bool enabled, bool shown, bool disabled, bool saving) {
		return enabled && shown && !disabled && !saving;
	}) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool show) {
		active->destroy();
		widget->update();
		if (!show) {
			return;
		}
		const auto drift = hasComposer
			? active->make_state<SnowDrift>(widget, style::ConvertScaleExact(1.))
			: nullptr;
		const auto snow = active->make_state<Snowflakes>(
			widget,
			drift,
			hasComposer);
		Core::XenonChatSettings::SnowflakeCountValue(
		) | rpl::on_next([=](int count) {
			snow->setCount(count);
			widget->update();
		}, *active);
		rpl::single() | rpl::then(
			style::PaletteChanged()
		) | rpl::on_next([=] {
			snow->setBrush((st::windowBg->c.lightnessF() < 0.5)
				? QColor(230, 230, 230)
				: QColor(138, 179, 212, 180));
		}, *active);
		widget->paintRequest() | rpl::on_next([=] {
			auto p = QPainter(widget);
			if (drift) {
				snow->paintBank(p);
			}
			snow->paint(p, widget->rect());
		}, *active);
	}, widget->lifetime());
}

Snowflakes::Snowflakes(
		not_null<RpWidget*> canvas,
		SnowDrift *drift,
		Fn<bool()> hasComposer)
: _canvas(canvas)
, _drift(drift)
, _animation([=, this](crl::time now) {
	const auto dt = now - _lastFrame;
	const auto accumulating = _drift
		&& Core::XenonChatSettings::SnowAccumulation.value();
	const auto smooth = accumulating && _drift->interacting();
	if (!_regionToUpdate.isEmpty() && dt >= (smooth ? 15 : 33)) {
		if (_drift) {
			if (accumulating && hasComposer()) {
				_drift->advance(std::min(dt, crl::time(100)) / 1000.,
					int(_particles.size()));
			} else {
				_drift->clear();
			}
		}
		_lastFrame = now;
		_canvas->update(base::take(_regionToUpdate));
	}
}) {
	if (!anim::Disabled()) {
		_animation.start();
	}
}

void Snowflakes::setCount(int count) {
	const auto previous = int(_particles.size());
	_particles.resize(count);
	const auto now = crl::now();
	for (auto i = previous; i < count; ++i) {
		_particles[i] = createParticle(now, true);
	}
}

Snowflakes::Particle Snowflakes::createParticle(
		crl::time now,
		bool initial) const {
	const auto random = QRandomGenerator::global();
	const auto lifetime = random->bounded(8000, 13000);
	const auto dx = (random->generateDouble() - 0.5) * 0.12;
	const auto dy = 0.15 + random->generateDouble() * 0.25;
	const auto lands = _drift && (random->bounded(4) == 0);
	return {
		.birthTime = now - (initial ? random->bounded(lifetime) : 0),
		.lifetime = lifetime,
		.scale = 0.35 + random->generateDouble() * 0.425,
		.origin = QPointF(
			random->generateDouble() * (1. - std::abs(dx)) - std::min(dx, 0.),
			(lands ? 1. : random->generateDouble()) * (1. - dy)),
		.travel = QPointF(dx, dy),
		.lands = lands,
	};
}

void Snowflakes::paint(QPainter &p, const QRectF &rect) {
	const auto opacity = p.opacity();
	auto hq = PainterHighQualityEnabler(p);
	const auto now = crl::now();
	const auto size = _sprite.deviceIndependentSize();
	if (rect.isEmpty()) {
		return;
	}
	for (auto &particle : _particles) {
		if (now >= particle.birthTime + particle.lifetime) {
			particle = createParticle(now, false);
		}
		const auto progress = (now - particle.birthTime)
			/ float64(particle.lifetime);
		const auto fade = particle.lands ? 1. : (1. - progress) * 5.;
		const auto alpha = std::min({ 1., progress * 10., fade });
		const auto pos = particle.origin + progress * particle.travel;
		auto target = QRectF(QPointF(), size * particle.scale);
		target.moveCenter(rect.topLeft() + QPointF(
			rect.width() * pos.x(),
			rect.height() * pos.y()));
		_regionToUpdate |= target.toAlignedRect().adjusted(-2, -2, 2, 2);
		if (particle.lands && _drift && _drift->landed(target.center())) {
			particle = createParticle(now, false);
			continue;
		}
		p.setOpacity(opacity * alpha);
		p.drawImage(target, _sprite);
	}
	p.setOpacity(opacity);
	if (_drift) {
		_regionToUpdate |= _drift->paintPuffs(p);
	}
}

void Snowflakes::paintBank(QPainter &p) {
	_regionToUpdate |= _drift->paintBank(p);
}

void Snowflakes::setBrush(QBrush brush) {
	_sprite = PrepareSnowflake(std::move(brush));
}

} // namespace Ui
