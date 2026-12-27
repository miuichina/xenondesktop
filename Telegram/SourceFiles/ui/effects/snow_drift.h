/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtGui/QBrush>
#include <QtGui/QPainterPath>
#include <QtWidgets/QWidget>

#include <array>
#include <list>
#include <vector>

namespace Ui {

class SnowDrift final : public QWidget {
public:
	SnowDrift(QWidget *parent, double scale, Fn<void(SnowDrift&)> targets);
	~SnowDrift() override;

	void advance(double dt, int count);
	void setAboveMessages(bool above);
	void addTarget(base::has_weak_ptr *view, QRectF rect);
	[[nodiscard]] bool landed(QPointF position);
	void clear();

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	class Layer;
	class Overhang;

	struct Stack {
		QPointF position;
		QPointF velocity;
		std::array<double, 3> radii = {};
		std::array<QPointF, 3> settling = {};
		double growingTo = 0.;
		int size = 1;
		bool thrown = false;

		[[nodiscard]] QPointF center(int level) const;
		[[nodiscard]] double radius() const;
	};
	struct Puff {
		QPointF position;
		QPointF velocity;
		double life = 0.;
		double radius = 0.;
		bool fragment = false;
	};
	struct Collapse {
		Stack stack;
		double extra = 0.;
		double height = 0.;
		double width = 0.;
		double age = 0.;
	};
	struct Target {
		base::weak_ptr<base::has_weak_ptr> view;
		QRectF rect;
	};
	struct Mark {
		base::weak_ptr<base::has_weak_ptr> view;
		Qt::Edge edge;
		double fraction = 0.;
		double radius = 0.;
		double age = 0.;
		double duration = 0.;
		double fallSpeed = 0.;
		bool landing = false;
		QPainterPath snow;
		QRectF visible;
		QRectF core;

		[[nodiscard]] QPointF origin() const;
		[[nodiscard]] QRectF bounds() const;
	};

	[[nodiscard]] QPointF localPoint(QPointF point) const;
	[[nodiscard]] double depth(double x) const;
	[[nodiscard]] double surface(int index) const;
	[[nodiscard]] double floor(double x, double radius) const;
	void deposit(double x, double amount);
	void scatter(QPointF position, int count);
	void shatter(Stack &stack);
	void collapse(Stack &stack, double extra = 0.);
	void settle(Collapse &fall, double dt);
	void sweep(QPointF from, QPointF to);
	[[nodiscard]] double scoop(QPointF from, QPointF to, double radius);
	void dragBall(QPointF to);
	void resumeRolling(QPointF from, QPointF to);
	void stopRolling();
	void simulate(double dt);
	[[nodiscard]] bool hasThrows() const;
	[[nodiscard]] bool stick(const Stack &stack, QPointF from);
	void updateMarks();
	void dropSnow(Mark &mark, double dt);
	void collide(Stack &a, Stack &b);
	void syncLayer();
	void syncOverhang();
	[[nodiscard]] QPainterPath bankPath(bool overhang) const;
	void paintSnow(QPainter &p) const;
	void paintBank(QPainter &p) const;
	void paintPuffs(QPainter &p) const;
	void paintMarks(QPainter &p) const;
	void paintOverhang(QPainter &p) const;
	void paintStack(QPainter &p, const Stack &stack) const;
	void paintCollapse(QPainter &p, const Collapse &fall) const;

	const double _scale;
	const Fn<void(SnowDrift&)> _collectTargets;
	base::has_weak_ptr _leftWall;
	base::has_weak_ptr _rightWall;
	base::has_weak_ptr _ceiling;
	std::vector<Target> _targets;
	std::vector<Mark> _marks;
	bool _above = false;
	QPointer<Layer> _layer;
	QPointer<Overhang> _overhang;
	double _width = 0.;
	std::vector<double> _depths;
	std::vector<double> _rates;
	std::list<Stack> _stacks;
	std::vector<Puff> _puffs;
	std::vector<Collapse> _collapses;
	QBrush _grain;
	QPointF _cursor;
	bool _tracking = false;
	Stack *_held = nullptr;
	int _pickedLevel = 0;
	Stack *_rolling = nullptr;
	QPointF _rollPoint;
	double _collected = 0.;
	double _overroll = 0.;
	double _idle = 0.;
	int _direction = 0;
	QPointF _offset;
	QElapsedTimer _motion;

};

} // namespace Ui
