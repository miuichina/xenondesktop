/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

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
	SnowDrift(QWidget *parent, double scale);
	~SnowDrift() override;

	void advance(double dt, int count);
	[[nodiscard]] bool interacting() const;
	QRect paintBank(QPainter &p);
	QRect paintPuffs(QPainter &p);
	[[nodiscard]] bool landed(QPointF position);
	void clear();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	class Overhang;

	struct Stack {
		QPointF position;
		QPointF velocity;
		std::array<double, 3> radii = {};
		std::array<QPointF, 3> settling = {};
		double growingTo = 0.;
		int size = 1;

		[[nodiscard]] QPointF center(int level) const;
		[[nodiscard]] double radius() const;
	};
	struct Puff {
		QPointF position;
		QPointF velocity;
		double life = 0.;
		double radius = 0.;
	};
	struct Collapse {
		Stack stack;
		double extra = 0.;
		double height = 0.;
		double width = 0.;
		double age = 0.;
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
	void stopRolling();
	void simulate(double dt);
	void collide(Stack &a, Stack &b);
	void syncLayer();
	void syncOverhang();
	[[nodiscard]] QPainterPath bankPath(bool overhang) const;
	void paintOverhang(QPainter &p) const;
	void paintStack(QPainter &p, const Stack &stack) const;
	void paintCollapse(QPainter &p, const Collapse &fall) const;

	const double _scale;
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
	double _rollX = 0.;
	double _collected = 0.;
	double _idle = 0.;
	int _direction = 0;
	QPointF _offset;
	QElapsedTimer _motion;

};

} // namespace Ui
