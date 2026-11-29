#include "base/basic_types.h"
#include "ui/painter.h"
#include "ui/round_rect.h"
#include "ui/style/style_core_palette.h"

#include <QtWidgets/QApplication>
#include <cstdio>

namespace {

QImage Texture;

QBrush Resolve(const QPainter &, const QBrush &brush, const style::color *source) {
	return (source && source->get() == st::windowBg.get())
		? QBrush(Texture)
		: brush;
}

bool Check(bool condition, const char *message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
	}
	return condition;
}

} // namespace

int main(int argc, char **argv) {
	QApplication app(argc, argv);
	style::main_palette::reset();
	Texture = QImage(8, 8, QImage::Format_ARGB32_Premultiplied);
	for (auto y = 0; y != Texture.height(); ++y) {
		for (auto x = 0; x != Texture.width(); ++x) {
			Texture.setPixelColor(x, y, QColor(20 + x * 20, 30 + y * 20, 90));
		}
	}
	const auto originalBrush = st::windowBg->b;
	const auto originalColor = st::windowBg->c;
	Ui::BackgroundBrushOverride = &Resolve;
	auto image = QImage(64, 48, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	{
		Painter p(&image);
		Ui::RoundRect(8, st::windowBg).paint(p, QRect(4, 4, 56, 40));
	}
	auto ok = Check(image.pixelColor(4, 4).alpha() == 0,
		"rounded popup corner stays transparent");
	for (const auto point : { QPoint(12, 6), QPoint(5, 20), QPoint(31, 20), QPoint(54, 40) }) {
		ok &= Check(image.pixelColor(point) == Texture.pixelColor(point.x() % 8, point.y() % 8),
			"popup center and rounded bands use the same wallpaper texture");
	}
	{
		Painter p(&image);
		p.fillRect(QRect(8, 8, 32, 16), st::windowBgOver);
	}
	ok &= Check(image.pixelColor(16, 16) == st::windowBgOver->c,
		"hover color remains the theme color");
	ok &= Check(st::windowBg->b == originalBrush && st::windowBg->c == originalColor,
		"painting does not mutate the shared palette");
	image.fill(QColor(40, 60, 80));
	{
		Painter p(&image);
		p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
		Ui::RoundRect(8, st::windowBg).paint(p, QRect(4, 4, 56, 40), RectPart::AllCorners);
	}
	ok &= Check(image.pixelColor(4, 4).alpha() == 0,
		"popup mask erases existing pixels outside the rounded corner with wallpaper enabled");
	ok &= Check(image.pixelColor(31, 20) == QColor(40, 60, 80),
		"corner-only popup mask preserves content in the center");
	Ui::BackgroundBrushOverride = nullptr;
	if (ok) {
		std::puts("Wallpaper paint checks passed");
	}
	return ok ? 0 : 1;
}
