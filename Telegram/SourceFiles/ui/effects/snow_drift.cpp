/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/snow_drift.h"

#include <QtCore/QRandomGenerator>
#include <QtGui/QMouseEvent>
#include <QtGui/QPaintEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QApplication>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace Ui {
namespace {

constexpr auto kStep = 3.;
constexpr auto kDepth = 48.;
constexpr auto kMaxDepth = 112.;
constexpr auto kMaxRadius = 42.;
constexpr auto kMinRadius = 5.;
constexpr auto kGrowth = .092;
constexpr auto kBreakDistance = 16.;
constexpr auto kMarkLifetime = 20.;
constexpr auto kSlideDuration = 1.8;
constexpr auto kSlideRadius = 20.;
constexpr auto kMaxMarks = 16;
constexpr auto kGravity = 920.;
constexpr auto kMaxStacks = 24;
constexpr auto kOverhang = 9.;
constexpr auto kTrackRadius = 17.;

[[nodiscard]] double Random() {
	return QRandomGenerator::global()->generateDouble();
}

[[nodiscard]] double Square(double value) {
	return value * value;
}

[[nodiscard]] QPointF Limited(QPointF velocity) {
	const auto speed = std::hypot(velocity.x(), velocity.y());
	return (speed > 1100.) ? velocity * (1100. / speed) : velocity;
}

[[nodiscard]] QPointF EdgeNormal(Qt::Edge edge) {
	if (edge == Qt::LeftEdge || edge == Qt::RightEdge) {
		return QPointF((edge == Qt::LeftEdge) ? -1. : 1., 0.);
	}
	return QPointF(0., (edge == Qt::TopEdge) ? -1. : 1.);
}

[[nodiscard]] QPointF Contact(QRectF rect, QPointF normal, double fraction) {
	const auto half = rect.size() / 2.;
	const auto length = normal.x() ? half.height() : half.width();
	const auto tangent = QPointF(std::abs(normal.y()), std::abs(normal.x()));
	return rect.center()
		+ QPointF(normal.x() * half.width(), normal.y() * half.height())
		+ tangent * ((2. * fraction - 1.) * length);
}

[[nodiscard]] QRectF ImpactRect(
		QPointF at,
		QPointF normal,
		double depth,
		double span) {
	const auto size = normal.x() ? QSizeF(depth, span) : QSizeF(span, depth);
	auto rect = QRectF(QPointF(), size);
	rect.moveCenter(at + normal * (depth * .5));
	return rect;
}

[[nodiscard]] QPainterPath PackedSnow(QPointF normal, double force, double slide) {
	const auto depth = .84 - .32 * force;
	const auto span = .31 + .085 * force;
	const auto tilt = .32 * slide + .26 * (Random() - .5);
	const auto shoulder = .91 + .08 * (Random() - .5);
	auto path = QPainterPath(QPointF(0., -1.));
	path.cubicTo(.48, -1., shoulder - .08, tilt - .64, shoulder, tilt - .29);
	path.cubicTo(shoulder + .06, tilt - .03, 1., tilt + .18, .9, tilt + .4);
	path.cubicTo(.76, tilt + .71, .47, 1., 0., 1.);
	path.closeSubpath();
	return QTransform(
		normal.x() * depth,
		normal.y() * depth,
		-normal.y() * span,
		normal.x() * span,
		0.,
		0.).map(path);
}

void PaintSnowSurface(
		QPainter &p,
		const QPainterPath &path,
		QPointF crest,
		const QBrush &grain) {
	auto shade = QLinearGradient(crest, QPointF());
	shade.setColorAt(0., QColor(245, 245, 246));
	shade.setColorAt(1., QColor(235, 235, 236));
	p.fillPath(path, shade);
	p.fillPath(path, grain);
}

void PaintScarf(QPainter &p, QPointF neck, double radius, double rotation) {
	p.save();
	p.translate(neck);
	p.rotate(rotation);
	p.scale(radius / 16., radius / 16.);
	p.setPen(QPen(QColor(193, 64, 30), 8., Qt::SolidLine, Qt::RoundCap));
	p.drawLine(QPointF(6., 1.), QPointF(10., 14.));
	p.setPen(QPen(QColor(225, 85, 39), 8.5, Qt::SolidLine, Qt::RoundCap));
	p.setBrush(Qt::NoBrush);
	auto scarf = QPainterPath(QPointF(-11., 0.));
	scarf.quadTo(0., 3., 11., 0.);
	p.drawPath(scarf);
	p.setPen(QPen(QColor(255, 171, 100), 1.4));
	p.drawLine(QPointF(6., 14.), QPointF(13., 12.));
	p.restore();
}

} // namespace

class SnowDrift::Layer final : public QWidget {
public:
	Layer(QWidget *parent, SnowDrift &drift)
	: QWidget(parent)
	, _drift(drift) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

	void refresh(QRegion area) {
		update(area | _previous);
		_previous = std::move(area);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		if (!_previous.intersects(e->region())) {
			return;
		}
		auto p = QPainter(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.translate(0., height());
		p.scale(_drift._scale, _drift._scale);
		_drift.paintSnow(p);
	}

private:
	SnowDrift &_drift;
	QRegion _previous;

};

class SnowDrift::Overhang final : public QWidget {
public:
	Overhang(QWidget *parent, SnowDrift &drift)
	: QWidget(parent)
	, _drift(drift) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.scale(_drift._scale, _drift._scale);
		_drift.paintOverhang(p);
	}

private:
	SnowDrift &_drift;
};

QPointF SnowDrift::Mark::origin() const {
	const auto normal = EdgeNormal(edge);
	return visible.center() - normal
		* .5 * (normal.x() ? visible.width() : visible.height());
}

QRectF SnowDrift::Mark::bounds() const {
	return QTransform::fromScale(visible.width(), visible.height())
		.mapRect(snow.boundingRect()).translated(origin());
}

QPointF SnowDrift::Stack::center(int level) const {
	auto result = position;
	for (auto i = 1; i <= level; ++i) {
		result.ry() -= .85 * (radii[i - 1] + radii[i]);
	}
	return result + settling[level];
}

double SnowDrift::Stack::radius() const {
	return radii[0];
}

SnowDrift::SnowDrift(
		QWidget *parent,
		double scale,
		Fn<void(SnowDrift&)> targets)
: QWidget(parent)
, _scale(scale)
, _collectTargets(std::move(targets)) {
	setCursor(Qt::OpenHandCursor);
	auto texture = QImage(64, 64, QImage::Format_ARGB32_Premultiplied);
	for (auto y = 0; y < texture.height(); ++y) {
		for (auto x = 0; x < texture.width(); ++x) {
			const auto shade = (Random() < .5) ? 255 : 50;
			texture.setPixelColor(
				x,
				y,
				QColor(shade, shade, shade, int(14 * Random())));
		}
	}
	_grain = QBrush(texture);
	hide();
}

SnowDrift::~SnowDrift() {
	delete _layer.data();
	delete _overhang.data();
}

void SnowDrift::clear() {
	if (!_depths.empty()) {
		hide();
		if (_layer) {
			_layer->hide();
		}
		if (_overhang) {
			_overhang->hide();
		}
		_held = _rolling = nullptr;
		stopRolling();
		_tracking = false;
		_stacks.clear();
		_marks.clear();
		_targets.clear();
		_collapses.clear();
		_puffs.clear();
		_depths.clear();
		_rates.clear();
		_width = 0.;
		setCursor(Qt::OpenHandCursor);
		parentWidget()->update();
	}
}

QPointF SnowDrift::localPoint(QPointF point) const {
	return (point - QPointF(0., parentWidget()->height())) / _scale;
}

double SnowDrift::depth(double x) const {
	if (x < 0. || x > _width || _depths.empty()) {
		return 0.;
	}
	const auto i = int(x / kStep);
	return std::lerp(_depths[i], _depths[i + 1], x / kStep - i);
}

double SnowDrift::surface(int index) const {
	const auto last = int(_depths.size()) - 1;
	auto total = 0.;
	for (auto i = -5; i <= 5; ++i) {
		total += (6 - std::abs(i)) * _depths[std::clamp(index + i, 0, last)];
	}
	return total / 36.;
}

double SnowDrift::floor(double x, double radius) const {
	return -std::max(radius, depth(x) + radius * .4);
}

void SnowDrift::deposit(double x, double amount) {
	const auto index = int(std::round(x / kStep));
	for (auto i = std::max(index - 4, 0)
			; i <= std::min(int(_depths.size()) - 1, index + 4)
			; ++i) {
		const auto weight = 1. - Square((i - index) / 5.);
		auto &height = _depths[i];
		if (height < kDepth + 6.) {
			height = std::min(kDepth + 6., height + weight * weight * amount);
		}
	}
}

void SnowDrift::scatter(QPointF position, int count) {
	for (auto i = 0; i < count && _puffs.size() < 96; ++i) {
		_puffs.push_back({
			position,
			QPointF(230. * (Random() - .5), -45. - 155. * Random()),
			.24 + .22 * Random(),
			.65 + Random() * (count >= 10 ? 2.8 : .9),
		});
	}
}

void SnowDrift::shatter(Stack &stack) {
	if (stack.size > 1) {
		collapse(stack);
	} else {
		scatter(stack.position, 14 + int(stack.radius() * .65));
		stack.size = 0;
	}
}

void SnowDrift::collapse(Stack &stack, double extra) {
	auto total = extra;
	for (auto i = 0; i != stack.size; ++i) {
		total += stack.radii[i];
	}
	_collapses.push_back({
		stack,
		extra,
		.8 * total,
		std::max(2.5 * stack.radius(), .78 * total),
	});
	for (const auto side : { -1., 1. }) {
		const auto start = stack.position + QPointF(side * stack.radius(), 0.);
		for (auto i = 0; i != 13 && _puffs.size() < 96; ++i) {
			_puffs.push_back({
				start,
				QPointF(side * (130. + 220. * Random()), -50. - 145. * Random()),
				.22 + .24 * Random(),
				.65 + 1.7 * Random(),
			});
		}
	}
	stack.size = 0;
}

void SnowDrift::settle(Collapse &fall, double dt) {
	const auto progress = [](double age) {
		const auto t = std::min(age / .14, 1.);
		const auto overshoot = std::clamp((age - .14) / .08, 0., 1.);
		return 1.14 * t * t * (3. - 2. * t)
			- .14 * overshoot * overshoot * (3. - 2. * overshoot);
	};
	const auto step = (progress(fall.age + dt) - progress(fall.age)) * fall.height;
	fall.age += dt;
	if (!step) {
		return;
	}
	const auto x = fall.stack.position.x();
	const auto from = std::max(0, int((x - fall.width) / kStep));
	const auto till = std::min(int(_depths.size()), int((x + fall.width) / kStep) + 1);
	for (auto i = from; i < till; ++i) {
		const auto d = (i * kStep - x) / fall.width;
		const auto weight = Square(std::max(0., 1. - d * d));
		_depths[i] = std::clamp(_depths[i] + weight * step, 0., kMaxDepth);
	}
}

bool SnowDrift::hasThrows() const {
	return std::any_of(_stacks.begin(), _stacks.end(), [](const Stack &s) {
		return s.thrown;
	});
}

bool SnowDrift::landed(QPointF position) {
	const auto point = localPoint(position);
	if (_depths.empty() || point.y() < -depth(point.x())) {
		return false;
	}
	deposit(point.x(), .85);
	return true;
}

void SnowDrift::advance(double dt, int count) {
	const auto width = parentWidget()->width() / _scale;
	if (width <= 0.) {
		clear();
		return;
	}
	if (width != _width) {
		const auto size = int(width / kStep) + 2;
		auto resized = std::vector<double>(size);
		_rates.resize(size);
		const auto phase = Random() * 6.;
		for (auto i = 0; i != size; ++i) {
			const auto x = i * kStep;
			resized[i] = depth(std::min(x / width, 1.) * _width);
			_rates[i] = 1. + .2 * std::sin(x / 39. + phase)
				+ .14 * std::cos(x / 16.) + .12 * (Random() - .5);
		}
		for (auto &stack : _stacks) {
			stack.position.rx() *= width / _width;
		}
		for (auto &fall : _collapses) {
			fall.stack.position.rx() *= width / _width;
		}
		_depths = std::move(resized);
		_width = width;
		_tracking = false;
	}
	const auto snowfall = .39 * std::sqrt(count / 50.);
	for (auto i = 0, size = int(_depths.size()); i != size; ++i) {
		auto &h = _depths[i];
		const auto left = _depths[std::max(i - 1, 0)];
		const auto right = _depths[std::min(i + 1, size - 1)];
		h += dt * (snowfall * (_rates[i] - Square(h / kDepth))
			+ 1.6 * (left + right - 2. * h));
	}

	_idle += dt;
	if (!_held) {
		const auto cursor = parentWidget()->mapFromGlobal(QCursor::pos());
		const auto point = localPoint(cursor);
		const auto moving = (point != _cursor);
		const auto overEdge = _overhang && _overhang->isVisible()
			&& point.y() >= 0. && point.y() < kOverhang
			&& point.x() >= 0. && point.x() < _width
			&& _overhang->parentWidget()->underMouse();
		const auto tracking = (parentWidget()->underMouse() || overEdge)
			&& !QApplication::mouseButtons()
			&& parentWidget()->isActiveWindow();
		if (moving && tracking && _tracking) {
			sweep(_cursor, point);
		}
		if (!tracking || _idle > .15) {
			stopRolling();
		}
		_cursor = point;
		_tracking = tracking;
	} else if (!(QApplication::mouseButtons() & Qt::LeftButton)) {
		_held->velocity = QPointF();
		_held = nullptr;
		_tracking = false;
		setCursor(Qt::OpenHandCursor);
	}
	_targets.clear();
	const auto impacts = !_marks.empty() || hasThrows();
	if (_collectTargets && (impacts || (!_above && !_stacks.empty()))) {
		_collectTargets(*this);
	}
	if (impacts) {
		const auto h = parentWidget()->height() / _scale;
		_targets.push_back({ &_leftWall, QRectF(-1., -h, 1., h) });
		_targets.push_back({ &_rightWall, QRectF(_width, -h, 1., h) });
		_targets.push_back({ &_ceiling, QRectF(0., -h - 1., _width, 1.) });
	}
	const auto steps = std::max(1, int(std::ceil(dt * 100.)));
	for (auto i = 0; i != steps; ++i) {
		simulate(dt / steps);
	}
	updateMarks();
	syncLayer();
}

void SnowDrift::stopRolling() {
	if (_rolling && _rolling->growingTo < kMinRadius) {
		deposit(_rolling->position.x(), _rolling->growingTo * .25);
		_rolling->size = 0;
	}
	_rolling = nullptr;
	_collected = 0.;
	_overroll = 0.;
	_direction = 0;
}

void SnowDrift::resumeRolling(QPointF from, QPointF to) {
	const auto dx = to.x() - from.x();
	if (!_direction || dx * _direction <= 0.) {
		return;
	}
	auto nearest = 2.;
	for (auto &stack : _stacks) {
		const auto r = stack.radius();
		const auto p = stack.position;
		if (stack.size != 1 || stack.thrown || r < kMinRadius
			|| std::abs(p.y() - floor(p.x(), r)) > 3.
			|| (p.x() - from.x()) * _direction < r * .35) {
			continue;
		}
		const auto contact = p.x() - _direction * (r + 3.);
		const auto t = std::max(0., (contact - from.x()) / dx);
		if (t > 1. || t >= nearest
			|| std::abs(std::lerp(from.y(), to.y(), t) - p.y()) > r * .85 + 2.) {
			continue;
		}
		nearest = t;
		_rolling = &stack;
	}
	if (_rolling) {
		_rolling->velocity = QPointF();
		_rolling->growingTo = std::max(_rolling->growingTo, _rolling->radius());
		_collected = Square(_rolling->growingTo) / kGrowth;
	}
}

double SnowDrift::scoop(QPointF from, QPointF to, double radius) {
	const auto dx = to.x() - from.x();
	if (std::abs(dx) < .1 || std::max(from.y(), to.y()) + radius < -kMaxDepth) {
		return 0.;
	}
	const auto left = std::min(from.x(), to.x()) - radius;
	const auto right = std::max(from.x(), to.x()) + radius;
	const auto first = std::max(0, int(std::ceil(left / kStep)));
	const auto last = std::min(int(_depths.size()) - 1, int(right / kStep));
	auto cut = 0.;
	for (auto i = first; i <= last; ++i) {
		const auto x = i * kStep;
		const auto t = std::clamp((x - from.x()) / dx, 0., 1.);
		const auto center = from + (to - from) * t;
		const auto gap = Square(radius) - Square(x - center.x());
		if (gap < 0.) {
			continue;
		}
		const auto half = std::sqrt(gap);
		if (center.y() > half) {
			continue;
		}
		const auto limit = std::max(.7, -center.y() - half);
		const auto amount = std::max(0., _depths[i] - limit);
		_depths[i] -= amount;
		cut += amount * kStep;
	}
	return cut;
}

void SnowDrift::dragBall(QPointF to) {
	const auto from = _held->position;
	_held->position = to;
	if (_held->size != 1) {
		return;
	}
	const auto radius = _held->radius();
	const auto cut = scoop(from, to, radius);
	if (cut <= 0.) {
		return;
	}
	const auto distance = std::abs(to.x() - from.x());
	if (radius >= kMaxRadius) {
		_overroll += distance;
		if (_overroll >= kBreakDistance) {
			collapse(*_held);
			_held = nullptr;
			_tracking = false;
			setCursor(Qt::OpenHandCursor);
		}
		return;
	}
	const auto area = Square(std::max(radius, _held->growingTo));
	_held->growingTo = std::min(kMaxRadius, std::sqrt(
		area + kGrowth * std::min(cut, distance * 24.)));
}

void SnowDrift::sweep(QPointF from, QPointF to) {
	const auto dx = to.x() - from.x();
	if (std::min(from.y(), to.y()) > kOverhang
		|| std::max(from.y(), to.y()) < -kMaxDepth - kMaxRadius
		|| std::abs(dx) > 250.) {
		stopRolling();
		return;
	}
	const auto direction = (dx > 0.) ? 1 : (dx < 0.) ? -1 : _direction;
	if (direction != _direction && (!_direction || std::abs(dx) > 1.)) {
		stopRolling();
		_direction = direction;
	}
	if (!_rolling) {
		resumeRolling(from, to);
	}
	_rollPoint = to;
	const auto pushing = _rolling
		&& std::abs(to.y() - _rolling->position.y()) <= _rolling->radius() + 4.;
	if (pushing) {
		const auto lift = std::max(0., _rolling->radius() - kTrackRadius);
		from.ry() += lift;
		to.ry() += lift;
	}
	const auto reach = kTrackRadius + kMaxDepth;
	const auto first = int((std::min(from.x(), to.x()) - reach) / kStep);
	const auto last = int((std::max(from.x(), to.x()) + reach) / kStep);
	auto cut = 0.;
	for (auto i = std::max(0, first)
			; i <= std::min(last, int(_depths.size()) - 1)
			; ++i) {
		const auto x = i * kStep;
		const auto t = dx ? std::clamp((x - from.x()) / dx, 0., 1.) : 1.;
		const auto point = from + (to - from) * t;
		const auto gap = std::max(0., std::abs(point.x() - x) - kTrackRadius);
		const auto rise = 1.32 * (std::hypot(gap, 14.) - 14.);
		const auto limit = std::max(.7, -point.y() - kTrackRadius) + rise;
		const auto amount = std::max(0., _depths[i] - limit);
		_depths[i] -= amount;
		cut += amount * kStep;
	}
	if (!pushing && (to.y() < -depth(to.x()) - 26. || to.y() > kOverhang)) {
		stopRolling();
		return;
	}
	if (dx * _direction > .1) {
		if (_rolling && _rolling->radius() >= kMaxRadius) {
			_overroll += std::abs(dx);
			if (_overroll >= kBreakDistance) {
				collapse(*_rolling);
				stopRolling();
				return;
			}
		}
		_collected += std::min(cut, std::abs(dx) * 24.);
		_idle = 0.;
	}
	if (!_rolling && _collected > 80. && _stacks.size() < kMaxStacks) {
		_rolling = &_stacks.emplace_back();
		_rolling->radii[0] = .5;
		_rolling->position = QPointF(to.x(), -depth(to.x()));
	}
	if (_rolling) {
		_rolling->growingTo = std::min(kMaxRadius, std::sqrt(_collected * kGrowth));
	}
}

void SnowDrift::simulate(double dt) {
	for (auto &mark : _marks) {
		mark.age += dt;
		if (mark.fallSpeed > 0.) {
			dropSnow(mark, dt);
		}
	}
	for (auto &fall : _collapses) {
		settle(fall, dt);
	}
	std::erase_if(_collapses, [](const Collapse &fall) {
		return fall.age >= .3;
	});
	for (auto &puff : _puffs) {
		puff.position += puff.velocity * dt;
		puff.velocity.ry() += kGravity * dt;
		puff.life -= dt;
	}
	std::erase_if(_puffs, [](const Puff &puff) {
		return puff.life <= 0. || puff.position.y() > 0.;
	});

	for (auto &stack : _stacks) {
		if (!stack.size) {
			continue;
		}
		if (stack.growingTo > stack.radius()) {
			auto &r = stack.radii[0];
			r += std::min(115. * dt,
				(stack.growingTo - r) * (1. - std::exp(-27. * dt)));
			if (r + .02 >= stack.growingTo) {
				r = stack.growingTo;
			}
		}
		for (auto i = 1; i < stack.size; ++i) {
			stack.settling[i] *= std::exp(-16. * dt);
		}
		if (&stack == _rolling) {
			const auto x = _rollPoint.x() + _direction * (stack.radius() + 3.);
			const auto y = std::min(
				floor(_rollPoint.x(), stack.radius()),
				_rollPoint.y() + stack.radius() * .6);
			const auto target = QPointF(x, y);
			const auto from = stack.position;
			stack.position += (target - from) * (1. - std::exp(-65. * dt));
			const auto cut = scoop(from, stack.position, stack.radius());
			if (cut > 0.) {
				const auto distance = std::abs(stack.position.x() - from.x());
				_collected += std::min(cut, distance * 24.);
				stack.growingTo = std::min(kMaxRadius, std::sqrt(_collected * kGrowth));
			}
			if (stack.position.x() < 0. || stack.position.x() > _width) {
				stopRolling();
			}
			continue;
		}
		if (&stack == _held) {
			continue;
		}
		auto &v = stack.velocity;
		auto &p = stack.position;
		const auto previous = p;
		v.ry() += kGravity * dt;
		p += v * dt;
		if (stack.thrown && stick(stack, previous)) {
			stack.size = 0;
			continue;
		}
		const auto base = floor(p.x(), stack.radius());
		if (p.x() < 0. || p.x() > _width || p.y() < base) {
			continue;
		}
		p.setY(base);
		if (v.y() > 480. || (stack.thrown && v.y() > 170.)) {
			collapse(stack);
			continue;
		}
		stack.thrown = false;
		v.setY((v.y() > 120.) ? -.24 * v.y() : 0.);
		v.rx() *= std::exp(-6. * dt);
		if (std::abs(v.x()) < 2.) {
			v.setX(0.);
		}
	}
	for (auto i = _stacks.begin(); i != _stacks.end(); ++i) {
		if (&*i == _held || !i->size) {
			continue;
		}
		for (auto j = std::next(i); j != _stacks.end() && i->size; ++j) {
			if (&*j == _held || !j->size) {
				continue;
			}
			if (i->position.y() > j->position.y()) {
				collide(*i, *j);
			} else {
				collide(*j, *i);
			}
		}
	}
	_stacks.remove_if([&](const Stack &stack) {
		return &stack != _held && &stack != _rolling
			&& (!stack.size || stack.position.y() > 3. * kMaxRadius);
	});
}

void SnowDrift::collide(Stack &a, Stack &b) {
	const auto top = a.size - 1;
	const auto delta = b.position - a.center(top);
	const auto contact = a.radii[top] + b.radius();
	const auto speed = b.velocity - a.velocity;
	const auto impact = std::hypot(speed.x(), speed.y());
	const auto loose = (&a != _rolling && &b != _rolling);
	if (loose && delta.y() < -.3 * contact
		&& std::abs(delta.x()) < contact * .42
		&& delta.y() > -contact - 1.
		&& speed.y() >= 0. && impact < 330.) {
		if (a.size + b.size <= int(a.radii.size())
			&& (a.size == 1 || b.radius() <= 1.3 * a.radii[top])) {
			for (auto i = 0; i != b.size; ++i) {
				const auto level = a.size++;
				a.radii[level] = b.radii[i];
				a.settling[level] = QPointF();
				a.settling[level] = b.center(i) - a.center(level);
			}
			scatter(b.position, 4);
		} else {
			collapse(a, b.radius());
		}
		b.size = 0;
		return;
	}
	for (auto i = top; i >= 0; --i) {
		const auto d = b.position - a.center(i);
		const auto distance = std::hypot(d.x(), d.y());
		const auto overlap = a.radii[i] + b.radius() - distance;
		if (overlap <= 0.) {
			continue;
		}
		if (loose && impact > 350.) {
			if (a.size > 1 && b.size == 1) {
				collapse(a, b.radius());
				b.size = 0;
			} else {
				shatter(a);
				shatter(b);
			}
			return;
		}
		const auto normal = (distance > .01) ? d / distance : QPointF(1., 0.);
		const auto impulse = std::max(0., -QPointF::dotProduct(speed, normal));
		const auto share = (&a == _rolling) ? 0. : (&b == _rolling) ? 1. : .5;
		if (loose && impulse > 160.) {
			scatter(a.center(i) + normal * a.radii[i], 6);
		}
		a.position -= normal * (overlap * share);
		b.position += normal * (overlap * (1. - share));
		a.velocity -= normal * (1.35 * impulse * share);
		b.velocity += normal * (1.35 * impulse * (1. - share));
		return;
	}
}

void SnowDrift::addTarget(base::has_weak_ptr *view, QRectF rect) {
	if (!rect.isEmpty() && rect.intersects(parentWidget()->rect())) {
		_targets.push_back({
			view,
			QRectF(localPoint(rect.topLeft()), rect.size() / _scale),
		});
	}
}

bool SnowDrift::stick(const Stack &stack, QPointF from) {
	auto hit = (const Target*)nullptr;
	auto edge = Qt::LeftEdge;
	auto fraction = 0.;
	auto earliest = 2.;
	const auto to = stack.position;
	const auto r = stack.radius();
	for (const auto &target : _targets) {
		const auto &rect = target.rect;
		const auto test = [&](Qt::Edge side, double before, double after) {
			if (before < 0. || after >= before || after > r) {
				return;
			}
			const auto t = std::max(0., (before - r) / (before - after));
			if (t >= earliest) {
				return;
			}
			const auto point = from + (to - from) * t;
			const auto vertical = (side == Qt::LeftEdge || side == Qt::RightEdge);
			const auto offset = vertical
				? (point.y() - rect.top()) / rect.height()
				: (point.x() - rect.left()) / rect.width();
			if (offset >= 0. && offset <= 1.) {
				hit = &target;
				edge = side;
				fraction = offset;
				earliest = t;
			}
		};
		test(Qt::LeftEdge, rect.left() - from.x(), rect.left() - to.x());
		test(Qt::RightEdge, from.x() - rect.right(), to.x() - rect.right());
		test(Qt::TopEdge, rect.top() - from.y(), rect.top() - to.y());
		test(Qt::BottomEdge, from.y() - rect.bottom(), to.y() - rect.bottom());
	}
	if (!hit) {
		return false;
	}
	if (_marks.size() == kMaxMarks) {
		_marks.erase(_marks.begin());
	}
	const auto normal = EdgeNormal(edge);
	const auto tangent = QPointF(-normal.y(), normal.x());
	const auto at = Contact(hit->rect, normal, fraction);
	const auto force = std::clamp(
		-QPointF::dotProduct(stack.velocity, normal) / 950.,
		0.,
		1.);
	const auto slide = std::clamp(
		QPointF::dotProduct(stack.velocity, tangent) / 1100.,
		-1.,
		1.);
	const auto count = int((.8 + 1.94 * force) * r);
	for (auto i = 0; i < count && _puffs.size() < 96; ++i) {
		const auto sign = (Random() < .5) ? 1. : -1.;
		const auto size = Square(Square(Random()));
		const auto out = 22. + (104. + 184. * force) * Random();
		const auto along = sign * (54. + 286. * force * Random()) + slide * 180.;
		_puffs.push_back({
			at + normal * (r * .21) + tangent * (r * sign * .78 * Random()),
			(normal * out + tangent * along) * (1. - .54 * size),
			.095 + .12 * Random() + .145 * size,
			.55 + std::min(2., r * .07) * size,
			true,
		});
	}
	_marks.push_back({
		.view = hit->view,
		.edge = edge,
		.fraction = fraction,
		.radius = r,
		.duration = .105 - .05 * force,
		.snow = PackedSnow(normal, force, slide),
		.visible = {},
		.core = {},
	});
	return true;
}

void SnowDrift::dropSnow(Mark &mark, double dt) {
	mark.visible.translate(0., (mark.fallSpeed + .5 * kGravity * dt) * dt);
	mark.fallSpeed += kGravity * dt;
	const auto bounds = mark.bounds();
	const auto x = std::clamp(bounds.center().x(), 0., _width);
	if (mark.landing || bounds.bottom() < -depth(x)) {
		return;
	}
	mark.landing = true;
	const auto radius = std::sqrt(bounds.width() * bounds.height()) * .6;
	_collapses.push_back({
		.stack = { .position = QPointF(x, 0.), .velocity = {}, .size = 0 },
		.height = radius * .8,
		.width = std::max(3. * kStep, radius * 2.5),
	});
}

void SnowDrift::updateMarks() {
	for (auto &mark : _marks) {
		if (mark.fallSpeed > 0.) {
			continue;
		}
		mark.visible = mark.core = {};
		const auto i = std::find_if(
			_targets.begin(),
			_targets.end(),
			[&](const Target &t) { return t.view.get() == mark.view.get(); });
		if (i == _targets.end()) {
			continue;
		}
		const auto normal = EdgeNormal(mark.edge);
		const auto length = normal.x() ? i->rect.height() : i->rect.width();
		const auto margin = std::min({ 6., length * .18, mark.radius * .36 });
		const auto offset = std::clamp(
			mark.fraction * length,
			margin,
			length - margin);
		constexpr auto kReach = 1.24;
		const auto reach = kReach * mark.radius;
		const auto from = std::max(margin, offset - reach);
		const auto till = std::min(length - margin, offset + reach);
		const auto span = (till - from) / (2. * kReach);
		const auto depth = std::sqrt(span * mark.radius);
		const auto at = Contact(i->rect, normal, mark.fraction);
		const auto center = Contact(i->rect, normal, (from + till) / (2. * length));
		const auto slide = std::clamp(
			1. - (kMarkLifetime - mark.age) / kSlideDuration,
			0.,
			1.);
		const auto distance = (mark.radius < kSlideRadius || normal.y() < 0.)
			? 0.
			: normal.x() ? std::min(mark.radius * .56, 16.) : 3.;
		const auto slip = distance * Square(slide);
		const auto t = std::min(1., mark.age / mark.duration);
		const auto crush = 1. - Square(1. - t);
		if (t < 1.) {
			mark.core = ImpactRect(
				at + (center - at) * t,
				normal,
				mark.radius * 2. * (1. - crush),
				mark.radius * 2. * (1. - t) * (1. + .48 * t));
		}
		mark.visible = ImpactRect(
			center + QPointF(0., slip),
			normal,
			1.1 * depth * crush,
			3. * span * (.46 + .54 * crush));
		if (mark.age >= kMarkLifetime) {
			mark.fallSpeed = std::max(1., 2. * distance / kSlideDuration);
		}
	}
	std::erase_if(_marks, [](const Mark &mark) {
		return (mark.landing && mark.visible.top() >= 0.)
			|| (!mark.fallSpeed && (!mark.view || mark.age >= kMarkLifetime));
	});
}

void SnowDrift::syncOverhang() {
	const auto scroll = parentWidget();
	const auto section = scroll->parentWidget();
	if (!section) {
		return;
	}
	if (!_overhang) {
		_overhang = new Overhang(section, *this);
	}
	_overhang->setGeometry(
		scroll->x(),
		scroll->y() + scroll->height(),
		scroll->width(),
		int(std::ceil(kOverhang * _scale)));
	_overhang->raise();
	_overhang->show();
	_overhang->update();
}

void SnowDrift::setAboveMessages(bool above) {
	_above = above;
}

void SnowDrift::syncLayer() {
	if (_depths.empty()) {
		return;
	}
	syncOverhang();
	if (!_layer) {
		_layer = new Layer(parentWidget(), *this);
	}
	if (_above) {
		_layer->raise();
	} else {
		_layer->lower();
	}
	_layer->setGeometry(parentWidget()->rect());
	_layer->show();
	setGeometry(parentWidget()->rect());
	auto region = QRegion();
	for (const auto &stack : _stacks) {
		for (auto i = 0; i != stack.size; ++i) {
			const auto center = stack.center(i) * _scale + QPointF(0., height());
			const auto r = stack.radii[i] * _scale + 2.;
			region |= QRegion(QRectF(
				center.x() - r,
				center.y() - r,
				2. * r,
				2. * r).toAlignedRect(), QRegion::Ellipse);
			if (i != stack.size - 2) {
				continue;
			}
			for (const auto side : { -1., 1. }) {
				const auto elbow = center + QPointF(
					side * (stack.radii[i] + 5.),
					-.45 * stack.radii[i]) * _scale;
				region |= QRectF(
					elbow - QPointF(9., 7.) * _scale,
					QSizeF(18., 11.) * _scale).toAlignedRect();
			}
		}
	}
	auto dirty = region;
	auto above = *std::max_element(_depths.begin(), _depths.end()) + 2.;
	for (const auto &fall : _collapses) {
		const auto &stack = fall.stack;
		if (stack.size) {
			above = std::max(above, -stack.center(stack.size - 1).y()
				+ stack.radii[stack.size - 1] + 2. * fall.extra + 4.);
		}
	}
	dirty |= rect().adjusted(0, height() - int(std::ceil(above * _scale)), 0, 0);
	auto transform = QTransform::fromTranslate(0., height());
	transform.scale(_scale, _scale);
	auto particles = QRectF();
	for (const auto &puff : _puffs) {
		const auto r = puff.radius * 1.5 + 2.;
		particles |= QRectF(puff.position - QPointF(r, r), QSizeF(2. * r, 2. * r));
	}
	if (!particles.isEmpty()) {
		dirty |= transform.mapRect(particles).toAlignedRect();
	}
	for (const auto &mark : _marks) {
		if (!mark.visible.isEmpty() || !mark.core.isEmpty()) {
			dirty |= transform.mapRect(mark.visible | mark.core)
				.toAlignedRect().adjusted(-1, -1, 1, 1);
		}
	}
	_layer->refresh(std::move(dirty));
	if (!_above && !_held) {
		for (const auto &target : _targets) {
			region -= transform.mapRect(target.rect).toAlignedRect();
		}
	}
	if (region.isEmpty()) {
		hide();
		return;
	}
	if (region != mask()) {
		setMask(region);
	}
	if (isHidden()) {
		raise();
		show();
	}
}

void SnowDrift::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return QWidget::mousePressEvent(e);
	}
	stopRolling();
	_cursor = localPoint(e->position());
	for (auto &stack : _stacks) {
		for (auto i = stack.size - 1; i >= 0; --i) {
			const auto delta = stack.center(i) - _cursor;
			if (std::hypot(delta.x(), delta.y()) > stack.radii[i] + 2.) {
				continue;
			}
			_held = &stack;
			_held->thrown = false;
			_pickedLevel = i;
			_offset = delta;
			_held->velocity = QPointF();
			_motion.start();
			setCursor(Qt::ClosedHandCursor);
			return;
		}
	}
	QWidget::mousePressEvent(e);
}

void SnowDrift::mouseMoveEvent(QMouseEvent *e) {
	if (!_held) {
		return;
	}
	const auto point = localPoint(e->position());
	if (_held->size > 1) {
		if ((point - _cursor).manhattanLength() < 3.) {
			return;
		}
		if (!_pickedLevel) {
			collapse(*_held);
			_held = nullptr;
			_tracking = false;
			setCursor(Qt::OpenHandCursor);
			syncLayer();
			return;
		}
		const auto base = _held;
		_held = &_stacks.emplace_back();
		_held->size = base->size - _pickedLevel;
		_held->position = base->center(_pickedLevel);
		std::copy_n(
			base->radii.begin() + _pickedLevel,
			_held->size,
			_held->radii.begin());
		base->size = _pickedLevel;
		_pickedLevel = 0;
	}
	const auto elapsed = std::clamp(_motion.restart(), 4LL, 100LL);
	const auto speed = Limited((point - _cursor) * (1000. / elapsed));
	_held->velocity = _held->velocity * .55 + speed * .45;
	dragBall(point + _offset);
	_cursor = point;
	syncLayer();
}

void SnowDrift::mouseReleaseEvent(QMouseEvent *e) {
	if (!_held || e->button() != Qt::LeftButton) {
		return;
	}
	if (_motion.elapsed() > 75) {
		_held->velocity = QPointF();
	}
	_held->thrown = (_held->size == 1)
		&& std::hypot(_held->velocity.x(), _held->velocity.y()) >= 170.;
	_held = nullptr;
	_idle = 0.;
	_tracking = false;
	setCursor(Qt::OpenHandCursor);
}

QPainterPath SnowDrift::bankPath(bool overhang) const {
	auto path = QPainterPath();
	auto previous = QPointF();
	path.moveTo(previous);
	for (auto i = 1, size = int(_depths.size()); i != size; ++i) {
		const auto x = std::min(i * kStep, _width);
		const auto edge = std::min(x, _width - x);
		const auto h = surface(i);
		const auto radius = overhang ? 5. : std::clamp(h * .8, 14., 44.);
		const auto round = std::sqrt(1. - Square(std::max(0., 1. - edge / radius)));
		const auto y = overhang
			? (6.1 + 1.4 * std::sin(x / 32.) + .9 * std::cos(x / 15.))
				* std::min(1., h / 28.)
			: -h;
		const auto point = QPointF(x, y * round);
		path.quadTo(previous, (previous + point) / 2.);
		previous = point;
		if (x == _width) {
			break;
		}
	}
	path.lineTo(_width, 0.);
	path.closeSubpath();
	return path;
}

void SnowDrift::paintBank(QPainter &p) const {
	PaintSnowSurface(p, bankPath(false), QPointF(0., -kDepth), _grain);
}

void SnowDrift::paintOverhang(QPainter &p) const {
	const auto path = bankPath(true);
	p.fillPath(path, QColor(235, 235, 236));
	p.fillPath(path, _grain);
}

void SnowDrift::paintPuffs(QPainter &p) const {
	p.setPen(Qt::NoPen);
	for (const auto &puff : _puffs) {
		const auto r = puff.radius * std::min(1., 6. * puff.life);
		if (puff.fragment && r > 1.) {
			const auto alpha = int(255. * std::min(1., 5. * puff.life));
			p.setBrush(QColor(206, 218, 228, alpha));
			p.drawEllipse(puff.position, r, r * .8);
			p.setBrush(QColor(248, 250, 253, alpha));
			p.drawEllipse(puff.position - QPointF(.28, .4) * r, .8 * r, .66 * r);
			p.drawEllipse(puff.position + QPointF(.6, 0.) * r, .5 * r, .5 * r);
		} else {
			const auto fade = puff.fragment ? 1050. : 520.;
			p.setBrush(QColor(249, 251, 253, std::min(255, int(fade * puff.life))));
			p.drawEllipse(puff.position, r, r);
		}
	}
}

void SnowDrift::paintMarks(QPainter &p) const {
	if (_marks.empty()) {
		return;
	}
	p.save();
	for (const auto &mark : _marks) {
		if (!mark.core.isEmpty()) {
			const auto r = mark.radius;
			auto gradient = QRadialGradient(
				mark.core.center() - QPointF(.23, .36) * r,
				1.35 * r);
			gradient.setColorAt(0., QColor(255, 255, 255));
			gradient.setColorAt(1., QColor(217, 224, 232));
			p.setPen(Qt::NoPen);
			p.setBrush(gradient);
			p.drawEllipse(mark.core);
			p.setBrush(_grain);
			p.drawEllipse(mark.core);
		}
		if (!mark.visible.isEmpty()) {
			const auto normal = EdgeNormal(mark.edge);
			const auto width = mark.visible.width();
			const auto height = mark.visible.height();
			const auto extent = normal * (normal.x() ? width : height);
			const auto path = QTransform::fromScale(width, height).map(mark.snow);
			p.save();
			p.translate(mark.origin());
			PaintSnowSurface(p, path, extent * .65, _grain);
			p.restore();
		}
	}
	p.restore();
}

void SnowDrift::paintCollapse(QPainter &p, const Collapse &fall) const {
	const auto &stack = fall.stack;
	if (!stack.size) {
		return;
	}
	const auto head = stack.center(stack.size - 1);
	const auto radius = stack.radii[stack.size - 1];
	const auto t = std::min(1., fall.age / .14);
	p.setPen(Qt::NoPen);
	if (t < 1.) {
		const auto squeeze = 1. - t * t;
		const auto base = stack.position.y();
		for (auto i = 0; i < stack.size + (fall.extra > 0.); ++i) {
			const auto r = (i == stack.size) ? fall.extra : stack.radii[i];
			auto at = (i == stack.size)
				? head - QPointF(0., radius + r)
				: stack.center(i);
			at.setY(base + (at.y() - base) * squeeze);
			p.setBrush(QColor(244, 245, 246));
			p.drawEllipse(at, r * (1. + t * .3), r * squeeze);
			p.setBrush(_grain);
			p.drawEllipse(at, r * (1. + t * .3), r * squeeze);
		}
	}
	if (stack.size == 1) {
		return;
	}
	const auto progress = std::min(fall.age / .23, 1.);
	const auto down = (stack.position.y() - head.y() + stack.radius())
		* progress * progress;
	p.save();
	p.setOpacity(p.opacity() * std::min(1., (1. - progress) * 3.));
	if (stack.size == 3) {
		PaintScarf(
			p,
			head + QPointF(-21. * progress, .8 * radius + down),
			std::min(radius, stack.radii[1]),
			-150. * progress);
	}
	p.translate(head + QPointF(26. * progress, down));
	p.rotate(progress * 370.);
	p.setBrush(QColor(235, 118, 45));
	p.drawPolygon(QPolygonF{ { -1.5, 0. }, { 1.5, 0. }, { 0., 6. } });
	p.restore();
}

void SnowDrift::paintSnow(QPainter &p) const {
	if (_depths.empty()) {
		return;
	}
	paintMarks(p);
	paintBank(p);
	paintPuffs(p);
	for (const auto &fall : _collapses) {
		paintCollapse(p, fall);
	}
	for (const auto &stack : _stacks) {
		if (&stack != _held) {
			paintStack(p, stack);
		}
	}
	if (_held) {
		paintStack(p, *_held);
	}
}

void SnowDrift::paintStack(QPainter &p, const Stack &stack) const {
	if (stack.size > 1) {
		const auto body = stack.center(stack.size - 2);
		const auto r = stack.radii[stack.size - 2];
		p.setPen(QPen(QColor(88, 59, 42), 1.5, Qt::SolidLine, Qt::RoundCap));
		for (const auto side : { -1., 1. }) {
			const auto elbow = body + QPointF(side * (r + 5.), -.45 * r);
			p.drawLine(body, elbow);
			p.drawLine(elbow, elbow + QPointF(side * 5., -4.));
			p.drawLine(elbow, elbow + QPointF(side, -5.));
		}
	}
	for (auto i = 0; i != stack.size; ++i) {
		const auto center = stack.center(i);
		const auto r = stack.radii[i];
		auto shadow = QRadialGradient(center - QPointF(.23, .36) * r, 1.35 * r);
		shadow.setColorAt(0., QColor(255, 255, 255));
		shadow.setColorAt(.68, QColor(245, 245, 246));
		shadow.setColorAt(1., QColor(229, 230, 233));
		p.setPen(Qt::NoPen);
		p.setBrush(shadow);
		p.drawEllipse(center, r, r);
		p.setPen(Qt::NoPen);
		p.setBrush(_grain);
		p.drawEllipse(center, r, r);
	}
	if (stack.size < 2) {
		return;
	}
	const auto head = stack.center(stack.size - 1);
	const auto r = stack.radii[stack.size - 1];
	if (stack.size == 3) {
		const auto neck = head + QPointF(0., .8 * r);
		PaintScarf(p, neck, std::min(r, stack.radii[1]), 0.);
	}
	const auto look = _cursor - head;
	const auto dx = std::clamp(look.x() / 90., -1., 1.);
	const auto dy = std::clamp(look.y() / 90., -1., 1.);
	const auto face = head + QPointF(dx * .23, dy * .13) * r;
	const auto unit = std::clamp(r / 12., .72, 1.25);
	p.setPen(Qt::NoPen);
	for (const auto side : { -1., 1. }) {
		p.setBrush(QColor(246, 165, 146, 135));
		p.drawEllipse(face + QPointF(side * .42, .1) * r, 2. * unit, 1.3 * unit);
		p.setBrush(QColor(46, 40, 36));
		p.drawEllipse(face + QPointF(side * .28, -.16) * r, 1.45 * unit, 1.6 * unit);
	}
	const auto nose = QPointF(5. * dx, 3.2 + dy * 1.8);
	const auto width = QPointF(-nose.y(), nose.x())
		* (1.45 * unit / std::hypot(nose.x(), nose.y()));
	p.setBrush(QColor(235, 118, 45));
	p.drawPolygon(QPolygonF{
		face + width,
		face - width,
		face + nose * unit,
	});
}

} // namespace Ui
