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

void SetupSnowflakes(
	not_null<RpWidget*> widget,
	rpl::producer<bool> enabled);

class Snowflakes final {
public:
	Snowflakes(Fn<void(const QRegion &region)> updateCallback);

	void paint(QPainter &p, const QRectF &rect);
	void setBrush(QBrush brush);
	void setCount(int count);

private:
	struct Particle {
		crl::time birthTime = 0;
		crl::time lifetime = 0;
		float64 scale = 0.;
		QPointF origin;
		QPointF travel;
	};

	[[nodiscard]] static Particle CreateParticle(crl::time now, bool initial);

	Ui::Animations::Basic _animation;
	QImage _sprite;
	std::vector<Particle> _particles;
	crl::time _nextFrame = 0;
	QRegion _regionToUpdate;
};

} // namespace Ui
