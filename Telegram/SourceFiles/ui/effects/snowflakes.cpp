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

constexpr auto kSnowRevealDuration = crl::time(500);
constexpr auto kFlakeFadeDuration = crl::time(100);
constexpr auto kReferenceArea = 640. * 414.;
constexpr auto kMaxSeparateUpdates = 512;

[[nodiscard]] int ParticleCount(int density, QSizeF size, float64 scale) {
	if (size.isEmpty() || density <= 0) {
		return 0;
	}
	const auto area = size.width() * size.height() / (scale * scale);
	return std::max(1, int(std::round(density * area / kReferenceArea)));
}


struct Wind {
	QPointF from;
	QPointF step;
	int samples = 0;
	float64 radius = 0.;

	[[nodiscard]] QPointF impulse(QPointF center) const {
		auto strength = 0.;
		for (auto i = 0; i != samples; ++i) {
			const auto d = center - from - step * (i + .5);
			const auto weight = std::max(0., 1.
				- QPointF::dotProduct(d, d) / (radius * radius));
			strength += weight * weight;
		}
		return step * (1.7 * strength);
	}
};

[[nodiscard]] Wind CursorWind(
		not_null<RpWidget*> canvas,
		std::optional<QPointF> &previous,
		float64 scale) {
	if (!canvas->underMouse() || !canvas->isActiveWindow()) {
		previous.reset();
		return {};
	}
	const auto cursor = QPointF(canvas->mapFromGlobal(QCursor::pos()));
	const auto start = previous.value_or(cursor);
	previous = cursor;
	const auto motion = cursor - start;
	const auto length = std::hypot(motion.x(), motion.y()) / scale;
	if (!length || length > 260.) {
		return {};
	}
	const auto samples = int(std::ceil(length / 36.));
	return { start, motion / samples, samples, 105. * scale };
}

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
		Fn<bool()> canAccumulate,
		Fn<void(SnowDrift&)> targets,
		Fn<crl::time()> openingStarted) {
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
		const auto drift = canAccumulate
			? active->make_state<SnowDrift>(
				widget,
				style::ConvertScaleExact(1.),
				targets)
			: nullptr;
		const auto snow = active->make_state<Snowflakes>(
			widget,
			drift,
			canAccumulate);
		if (drift) {
			rpl::single() | rpl::then(
				Core::XenonChatSettings::SnowAboveMessages.changes()
			) | rpl::on_next([=] {
				drift->setAboveMessages(
					Core::XenonChatSettings::SnowAboveMessages.value());
			}, *active);
		}
		rpl::single() | rpl::then(
			Core::XenonChatSettings::ClaudeSnow.changes()
		) | rpl::on_next([=] {
			snow->setClaude(Core::XenonChatSettings::ClaudeSnow.value());
		}, *active);
		Core::XenonChatSettings::SnowflakeCountValue(
		) | rpl::on_next([=](int density) {
			snow->setDensity(density);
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
			snow->paint(p, widget->rect(), openingStarted ? openingStarted() : 0);
		}, *active);
	}, widget->lifetime());
}

Snowflakes::Snowflakes(
		not_null<RpWidget*> canvas,
		SnowDrift *drift,
		Fn<bool()> canAccumulate)
: _canvas(canvas)
, _drift(drift)
, _animation([=, this](crl::time now) {
	const auto dt = now - _lastFrame;
	if (_regionToUpdate.isEmpty() || dt <= 0) {
		return;
	}
	if (_drift) {
		if (Core::XenonChatSettings::SnowAccumulation.value() && canAccumulate()) {
			_drift->advance(
				std::min(dt, crl::time(100)) / 1000.,
				_density);
		} else {
			_drift->clear();
		}
	}
	_lastFrame = now;
	_canvas->update(base::take(_regionToUpdate));
}) {
	if (!anim::Disabled()) {
		_animation.start();
	}
}

void Snowflakes::setClaude(bool enabled) {
	if (_claude == enabled) {
		return;
	}
	_claude = enabled;
	_lastCursor.reset();
	_particles.clear();
	_canvas->update();
}

void Snowflakes::setDensity(int density) {
	_density = density;
}

Snowflakes::Particle Snowflakes::createParticle(
		crl::time now,
		bool initial) const {
	const auto random = QRandomGenerator::global();
	if (_claude) {
		const auto size = random->generateDouble();
		const auto speed = 13. + 18. * size * size + 4. * random->generateDouble();
		return {
			.birthTime = now,
			.scale = .38 + .62 * size,
			.origin = QPointF(
				random->generateDouble(),
				initial ? random->generateDouble() : 0.),
			.travel = QPointF(6. * (random->generateDouble() - .5), speed),
			.lands = true,
			.phase = random->generateDouble() * 2. * M_PI,
		};
	}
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

void Snowflakes::paint(
		QPainter &p,
		const QRectF &rect,
		crl::time openingStarted) {
	const auto opacity = p.opacity();
	auto hq = PainterHighQualityEnabler(p);
	const auto now = crl::now();
	const auto size = _sprite.deviceIndependentSize();
	const auto scale = style::ConvertScaleExact(1.);
	const auto dt = _lastPaint
		? std::min(now - _lastPaint, crl::time(100)) / 1000.
		: 0.;
	_lastPaint = now;
	const auto count = ParticleCount(_density, rect.size(), scale);
	const auto previous = int(_particles.size());
	if (previous != count) {
		_particles.resize(count);
		for (auto i = previous; i < count; ++i) {
			_particles[i] = createParticle(now, true);
		}
	}
	if (!count) {
		return;
	}
	const auto opening = openingStarted
		&& (now - openingStarted < kSnowRevealDuration);
	if (opening && (_openingStarted != openingStarted || previous < count)) {
		const auto first = (_openingStarted == openingStarted) ? previous : 0;
		_openingStarted = openingStarted;
		const auto random = QRandomGenerator::global();
		for (auto i = first; i != count; ++i) {
			_particles[i].revealDelay = random->bounded(
				int(kSnowRevealDuration - kFlakeFadeDuration) + 1);
		}
	}
	// Avoid building a region of thousands of individual rectangles every frame.
	const auto fullUpdate = count > kMaxSeparateUpdates;
	if (fullUpdate) {
		_regionToUpdate = rect.toAlignedRect();
	}
	const auto wind = _claude ? CursorWind(_canvas, _lastCursor, scale) : Wind();
	const auto elapsed = dt / .34;
	const auto decay = std::exp(-elapsed);
	for (auto &particle : _particles) {
		auto target = QRectF();
		auto angle = 0.;
		auto alpha = 1.;
		if (_claude) {
			if (wind.samples) {
				const auto center = rect.topLeft() + QPointF(
					particle.origin.x() * rect.width(),
					particle.origin.y() * rect.height());
				particle.gust += wind.impulse(center);
			}
			particle.velocity = (particle.velocity + particle.gust * elapsed) * decay;
			particle.gust *= decay;
			angle = particle.phase + (now - particle.birthTime) / 1250.;
			const auto drift = particle.travel.x()
				+ 5.6 * std::cos(angle) + 3.04 * std::cos(1.9 * angle);
			particle.origin.rx() += (particle.velocity.x()
				+ drift * scale) * dt / rect.width();
			particle.origin.rx() -= std::floor(particle.origin.x());
			particle.origin.ry() += (particle.travel.y() * scale
				+ particle.velocity.y()) * dt / rect.height();
			particle.origin.ry() = std::max(0., particle.origin.y());
			if (particle.origin.y() >= 1.) {
				particle = createParticle(now, false);
			}
			const auto y = particle.origin.y() * rect.height();
			target.setSize(QSizeF(4., 4.) * scale);
			target.moveCenter(rect.topLeft() + QPointF(
				particle.origin.x() * rect.width(),
				y));
			alpha = (.14 + .56 * particle.scale)
				* std::min(1., y / std::min(70. * scale, rect.height() * .25));
		} else {
			if (now >= particle.birthTime + particle.lifetime) {
				particle = createParticle(now, false);
			}
			const auto progress = (now - particle.birthTime)
				/ float64(particle.lifetime);
			const auto pos = particle.origin + progress * particle.travel;
			target.setSize(size * particle.scale);
			target.moveCenter(rect.topLeft() + QPointF(
				rect.width() * pos.x(),
				rect.height() * pos.y()));
			const auto fade = particle.lands ? 1. : (1. - progress) * 5.;
			alpha = std::min({ 1., progress * 10., fade });
		}
		if (!fullUpdate) {
			const auto margin = 2 + int(std::ceil(
				particle.velocity.manhattanLength() * .04));
			_regionToUpdate |= target.toAlignedRect().adjusted(
				-margin, -margin, margin, margin);
		}
		if (opening) {
			const auto age = now - openingStarted - particle.revealDelay;
			if (age <= 0) {
				continue;
			}
			alpha *= std::min(1., age / float64(kFlakeFadeDuration));
		}
		if (particle.lands && _drift && _drift->landed(target.center())) {
			particle = createParticle(now, false);
			continue;
		}
		p.setOpacity(opacity * alpha);
		if (_claude) {
			const auto r = scale * particle.scale;
			const auto tip = QPointF(std::cos(angle), std::sin(angle)) * (.68 * r);
			p.setPen(QPen(_color, 1.8 * r, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(target.center() - tip, target.center() + tip);
		} else {
			p.drawImage(target, _sprite);
		}
	}
	p.setOpacity(opacity);
}

void Snowflakes::setBrush(QBrush brush) {
	_color = brush.color();
	_sprite = PrepareSnowflake(std::move(brush));
}

} // namespace Ui
