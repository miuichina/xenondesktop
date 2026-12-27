/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/snow_drift.h"

#include <QtCore/QRandomGenerator>
#include <QtGui/QMouseEvent>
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
constexpr auto kMaxRadius = 21.;
constexpr auto kMinRadius = 5.;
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
		p.translate(0., height() - std::ceil(kOverhang * _drift._scale));
		p.scale(_drift._scale, _drift._scale);
		_drift.paintOverhang(p);
		for (const auto &fall : _drift._collapses) {
			_drift.paintCollapse(p, fall);
		}
	}

private:
	SnowDrift &_drift;
};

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

SnowDrift::SnowDrift(QWidget *parent, double scale)
: QWidget(parent)
, _scale(scale) {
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
	delete _overhang.data();
}

void SnowDrift::clear() {
	if (!_depths.empty()) {
		hide();
		if (_overhang) {
			_overhang->hide();
		}
		_held = _rolling = nullptr;
		stopRolling();
		_tracking = false;
		_stacks.clear();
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

bool SnowDrift::interacting() const {
	return _held || _rolling || !_puffs.empty() || !_collapses.empty()
		|| (_tracking && _cursor.y() > -kDepth - 12.)
		|| (!_stacks.empty() && _idle < .4);
}

bool SnowDrift::landed(QPointF position) {
	const auto point = localPoint(position);
	if (_depths.empty() || point.y() < -depth(point.x())) {
		return false;
	}
	deposit(point.x(), .85);
	if (point.y() < -6.) {
		scatter(point, 3);
	}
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
	const auto steps = std::max(1, int(std::ceil(dt * 100.)));
	for (auto i = 0; i != steps; ++i) {
		simulate(dt / steps);
	}
	syncLayer();
}

void SnowDrift::stopRolling() {
	if (_rolling && _rolling->growingTo < kMinRadius) {
		deposit(_rolling->position.x(), _rolling->growingTo * .25);
		_rolling->size = 0;
	}
	_rolling = nullptr;
	_collected = 0.;
	_direction = 0;
}

void SnowDrift::sweep(QPointF from, QPointF to) {
	const auto dx = to.x() - from.x();
	if (std::min(from.y(), to.y()) > kOverhang
		|| std::max(from.y(), to.y()) < -kMaxDepth - 18.
		|| std::abs(dx) > 250.) {
		stopRolling();
		return;
	}
	const auto direction = (dx > 0.) ? 1 : (dx < 0.) ? -1 : _direction;
	if (direction != _direction && std::abs(dx) > 1.) {
		stopRolling();
		_direction = direction;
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
	if (to.y() < -depth(to.x()) - 26. || to.y() > kOverhang) {
		stopRolling();
		return;
	}
	if (_direction && std::abs(dx) > .1) {
		_collected += std::min(cut, std::abs(dx) * 24.);
		_idle = 0.;
	}
	if (!_rolling && _collected > 80. && _stacks.size() < kMaxStacks) {
		_rolling = &_stacks.emplace_back();
		_rolling->radii[0] = .5;
		_rolling->position = QPointF(to.x(), -depth(to.x()));
	}
	if (_rolling) {
		_rolling->growingTo = std::min(kMaxRadius, std::sqrt(_collected * .092));
		_rollX = to.x();
	}
}

void SnowDrift::simulate(double dt) {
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
			const auto x = _rollX + _direction * (stack.radius() + 3.);
			const auto target = QPointF(x, floor(_rollX, stack.radius()));
			stack.position += (target - stack.position) * (1. - std::exp(-65. * dt));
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
		v.ry() += kGravity * dt;
		p += v * dt;
		const auto base = floor(p.x(), stack.radius());
		if (p.x() < 0. || p.x() > _width || p.y() < base) {
			continue;
		}
		if (v.y() > 700.) {
			shatter(stack);
			continue;
		}
		p.setY(base);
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

void SnowDrift::syncOverhang() {
	const auto scroll = parentWidget();
	const auto section = scroll->parentWidget();
	if (!section || _depths.empty()) {
		return;
	}
	if (!_overhang) {
		_overhang = new Overhang(section, *this);
	}
	auto above = 0.;
	for (const auto &fall : _collapses) {
		const auto &stack = fall.stack;
		above = std::max(above, -stack.center(stack.size - 1).y()
			+ stack.radii[stack.size - 1] + 2. * fall.extra + 4.);
	}
	const auto top = int(std::ceil(above * _scale));
	_overhang->setGeometry(
		scroll->x(),
		scroll->y() + scroll->height() - top,
		scroll->width(),
		top + int(std::ceil(kOverhang * _scale)));
	if (_overhang->isHidden()) {
		_overhang->raise();
		_overhang->show();
	}
	_overhang->update();
}

void SnowDrift::syncLayer() {
	syncOverhang();
	if (_stacks.empty()) {
		hide();
		return;
	}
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
	update();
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
	_held->position = point + _offset;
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

QRect SnowDrift::paintBank(QPainter &p) {
	if (_depths.empty()) {
		return {};
	}
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(0., parentWidget()->height());
	p.scale(_scale, _scale);
	const auto path = bankPath(false);
	auto shade = QLinearGradient(0., -kDepth, 0., 0.);
	shade.setColorAt(0., QColor(245, 245, 246));
	shade.setColorAt(1., QColor(235, 235, 236));
	p.fillPath(path, shade);
	p.fillPath(path, _grain);
	p.restore();
	const auto height = int(std::ceil((4. - path.controlPointRect().top()) * _scale));
	return QRect(
		0,
		parentWidget()->height() - height,
		parentWidget()->width(),
		height);
}

void SnowDrift::paintOverhang(QPainter &p) const {
	const auto path = bankPath(true);
	p.fillPath(path, QColor(235, 235, 236));
	p.fillPath(path, _grain);
}

QRect SnowDrift::paintPuffs(QPainter &p) {
	if (_puffs.empty()) {
		return {};
	}
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(0., parentWidget()->height());
	p.scale(_scale, _scale);
	p.setPen(Qt::NoPen);
	auto bounds = QRectF();
	for (const auto &puff : _puffs) {
		const auto r = puff.radius * std::min(1., 6. * puff.life);
		p.setBrush(QColor(249, 251, 253, int(520. * puff.life)));
		p.drawEllipse(puff.position, r, r);
		bounds |= QRectF(puff.position - QPointF(r, r), QSizeF(2. * r, 2. * r));
	}
	const auto area = p.worldTransform().mapRect(bounds).toAlignedRect();
	p.restore();
	return area + QMargins(2, 2, 2, 2);
}

void SnowDrift::paintCollapse(QPainter &p, const Collapse &fall) const {
	const auto &stack = fall.stack;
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

void SnowDrift::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(0., height());
	p.scale(_scale, _scale);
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
