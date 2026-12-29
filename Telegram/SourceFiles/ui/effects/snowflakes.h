/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

#include <optional>

namespace Ui {

class RpWidget;
class SnowDrift;

void SetupSnowflakes(
	not_null<RpWidget*> widget,
	rpl::producer<bool> enabled,
	Fn<bool()> canAccumulate = nullptr,
	Fn<void(SnowDrift&)> targets = nullptr,
	Fn<crl::time()> openingStarted = nullptr);

class Snowflakes final {
public:
	Snowflakes(
		not_null<RpWidget*> canvas,
		SnowDrift *drift,
		Fn<bool()> canAccumulate);

	void paint(QPainter &p, const QRectF &rect, crl::time openingStarted);
	void setBrush(QBrush brush);
	void setClaude(bool enabled);
	void setDensity(int density);

private:
	struct Particle {
		crl::time birthTime = 0;
		crl::time lifetime = 0;
		crl::time revealDelay = 0;
		float64 scale = 0.;
		QPointF origin;
		QPointF travel;
		bool lands = false;
		float64 phase = 0.;
		QPointF gust = {};
		QPointF velocity = {};
	};

	[[nodiscard]] Particle createParticle(crl::time now, bool initial) const;

	const not_null<RpWidget*> _canvas;
	SnowDrift *const _drift = nullptr;
	Ui::Animations::Basic _animation;
	QImage _sprite;
	QColor _color;
	bool _claude = false;
	int _density = 0;
	std::optional<QPointF> _lastCursor;
	std::vector<Particle> _particles;
	crl::time _lastFrame = 0;
	crl::time _lastPaint = 0;
	crl::time _openingStarted = 0;
	QRegion _regionToUpdate;
};

} // namespace Ui
