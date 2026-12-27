/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"

namespace Ui {

class RpWidget;
class SnowDrift;

void SetupSnowflakes(
	not_null<RpWidget*> widget,
	rpl::producer<bool> enabled,
	Fn<bool()> hasComposer = nullptr);

class Snowflakes final {
public:
	Snowflakes(
		not_null<RpWidget*> canvas,
		SnowDrift *drift,
		Fn<bool()> hasComposer);

	void paint(QPainter &p, const QRectF &rect);
	void paintBank(QPainter &p);
	void setBrush(QBrush brush);
	void setCount(int count);

private:
	struct Particle {
		crl::time birthTime = 0;
		crl::time lifetime = 0;
		float64 scale = 0.;
		QPointF origin;
		QPointF travel;
		bool lands = false;
	};

	[[nodiscard]] Particle createParticle(crl::time now, bool initial) const;

	const not_null<RpWidget*> _canvas;
	SnowDrift *const _drift = nullptr;
	Ui::Animations::Basic _animation;
	QImage _sprite;
	std::vector<Particle> _particles;
	crl::time _lastFrame = 0;
	QRegion _regionToUpdate;
};

} // namespace Ui
