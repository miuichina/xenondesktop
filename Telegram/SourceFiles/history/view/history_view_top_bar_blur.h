#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/spoiler_mess.h"
#include "base/weak_ptr.h"

#include <QtGui/QImage>
#include <QtGui/QRegion>

#include <array>
#include <memory>
#include <vector>

class Painter;

namespace Ui {
class ChatTheme;
class ElasticScroll;
} // namespace Ui

namespace HistoryView {

class ComposeControls;
class ListWidget;
class TopBarWidget;

// QRhiWidget leaves transparent holes in the backing store. On Windows and
// Linux they may outlive the composited textures after a full-window grab.
#if defined Q_OS_WIN || defined Q_OS_LINUX
inline constexpr auto kUseBlurSurfaces = false;
#else
inline constexpr auto kUseBlurSurfaces = true;
#endif

inline constexpr auto kOptionRealtimeBlur = "xenon-realtime-blur";
inline constexpr auto kOptionChatWallpaperBlur = "xenon-chat-wallpaper-blur";

[[nodiscard]] bool IncludeChatWallpaperInBlur();
[[nodiscard]] bool IsBlurSnapshotActive();
[[nodiscard]] bool IsChatWallpaperHiddenInSnapshot();
[[nodiscard]] bool BlurEffectsEnabled(QWidget *widget);
[[nodiscard]] bool BarBackdropEnabled(QWidget *widget);

enum class BlurSnapshotMode {
	Animation,
	Backdrop,
};

class BlurSnapshot final {
public:
	explicit BlurSnapshot(
		not_null<QWidget*> source,
		BlurSnapshotMode mode = BlurSnapshotMode::Animation);
	~BlurSnapshot();
	BlurSnapshot(const BlurSnapshot&) = delete;
	BlurSnapshot &operator=(const BlurSnapshot&) = delete;

private:
	bool _hideChatWallpaper = false;
	Ui::SpoilerAnimationSnapshot _spoilers;
	std::vector<QPointer<QWidget>> _surfaces;

};

[[nodiscard]] QPixmap GrabBlurSnapshot(
	not_null<QWidget*> source,
	QRect rect = {});

struct TopBarBlurFrame {
	QImage backdrop;
	QImage foreground;
	QImage original;
	QColor tint;
	float radius = 0.f;
	float fade = 1.f;
	float backdropOpacity = 1.f;
	float cropTop = 0.f;
	float cropHeight = 1.f;
};

struct BlurBackdrop {
	BlurBackdrop() = default;
	BlurBackdrop(QImage image) : image(std::move(image)) {
	}

	QImage image;
	// A non-empty source selects an already blurred strip of the scrolling
	// message layer. The wallpaper stays anchored to the viewport.
	QRect source;
	QImage wallpaper;
	QColor fill;
};

struct BlurRasterCache {
	QImage image;
	qint64 sourceKey = 0;
	int radius = 0;
};

[[nodiscard]] bool UpdateBlurFrame(
	TopBarBlurFrame &cached,
	TopBarBlurFrame frame);

class BlurBackdropCache final {
public:
	void invalidate();
	void markDirty(QRect area);
	[[nodiscard]] bool intersects(QRect area) const;
	[[nodiscard]] BlurBackdrop render(
		not_null<QWidget*> widget,
		QRect area,
		QPoint origin,
		float strength,
		not_null<Ui::ChatTheme*> theme,
		Fn<void(Painter&, QRect)> content,
		bool animating = false);
	void paint(
		Painter &p,
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render,
		int radius = 0,
		float64 ratio = 1.);

private:
	struct Wallpaper {
		QImage blurred;
		QRect clip;
		QSize size;
		qint64 key = 0;
		int radius = 0;
	};
	[[nodiscard]] QImage blurredWallpaper(
		not_null<Ui::ChatTheme*> theme,
		QSize viewport,
		QRect clip,
		QSize size,
		float64 ratio,
		int radius);
	struct Band {
		QImage image;
		QRect area;
	};
	Band prepare(
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render,
		int radius,
		float64 ratio,
		bool ahead);

	std::array<Wallpaper, 3> _wallpapers;
	QImage _image;
	std::shared_ptr<Band> _blurred;
	QRegion _dirty;
	int _radius = 0;
	float64 _ratio = 0.;
	QRect _area;
	float64 _scale = 0.;
	uint64 _revision = 0;

};

[[nodiscard]] const QImage &EmptyBlurForeground();
void UpdateBlurForeground(
	QImage &cached,
	QSize size,
	float64 ratio,
	Fn<void(Painter&)> render);

[[nodiscard]] float64 BlurTextureDownscale();
[[nodiscard]] QImage PrepareBlurImage(
	const QImage &image,
	QSize size,
	bool fullResolution = false);
[[nodiscard]] TopBarBlurFrame MakeBlurFrame(
	QImage backdrop,
	QImage foreground,
	QColor tint,
	int height,
	float tintOpacity = -1.f,
	float strength = 1.f);
void PaintBlurBackdrop(
	Painter &p,
	QRect area,
	BlurBackdrop frame,
	QColor tint,
	float tintOpacity = -1.f,
	float strength = 1.f,
	BlurRasterCache *cache = nullptr);

[[nodiscard]] std::unique_ptr<Ui::RpWidgetWrap> CreateTopBarBlur(
	QWidget *parent,
	Fn<TopBarBlurFrame()> frame,
	Fn<void()> failed);

class BlurBackground final : public base::has_weak_ptr {
public:
	BlurBackground(
		not_null<Ui::RpWidget*> target,
		Fn<BlurBackdrop()> backdrop,
		Fn<QColor()> tint,
		float tintOpacity = -1.f,
		Fn<float()> strength = nullptr);
	~BlurBackground();
	void invalidate();
	void refresh();
	[[nodiscard]] bool refreshing() const { return _refreshing; }
	void setRadiusStrength(Fn<float()> strength);
	void captureForeground(Fn<void()> capture);
	void paintPanelBackdrop(Painter &p, QRect area);

private:
	void paint();
	void createSurface();
#ifdef Q_OS_WIN
	void blurLayer(QImage image);
#endif // Q_OS_WIN
	not_null<Ui::RpWidget*> _target;
	Fn<BlurBackdrop()> _backdrop;
	Fn<QColor()> _tint;
	float _tintOpacity = -1.f;
	Fn<float()> _strength;
	Fn<float()> _radiusStrength;
	BlurBackdrop _frame;
	QImage _original;
	QImage _raster;
	uint64 _generation = 0;
	bool _refreshing = false;
	bool _capturingForeground = false;
	qint64 _surfaceImageKey = 0;
	QColor _surfaceTint;
	float64 _surfaceOpacity = -1.;
	float _surfaceFade = -1.f;
	float _surfaceRadiusStrength = -1.f;
	float _rasterStrength = -1.f;
	QColor _rasterTint;
	float64 _rasterOpacity = -1.;
	std::unique_ptr<Ui::RpWidgetWrap> _surface;
	bool _failed = false;
	bool _surfacePending = false;
	rpl::lifetime _lifetime;

};

class ListBarBlur final {
public:
	void setup(
		not_null<Ui::RpWidget*> section,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<ListWidget*> list,
		not_null<TopBarWidget*> top,
		ComposeControls *compose,
		Fn<void(bool)> invalidatePanels = nullptr);
	[[nodiscard]] BlurBackdrop render(QRect area, float strength = 1.f);
	[[nodiscard]] float bottomStrength() const;
	void paintBottom(Painter &p, QRect area, style::color color);
	void invalidate(bool contentChanged = true);

private:
	Ui::RpWidget *_section = nullptr;
	Ui::ElasticScroll *_scroll = nullptr;
	ListWidget *_list = nullptr;
	Fn<void(bool)> _invalidatePanels;
	BlurBackdrop _header;
	std::array<BlurBackdropCache, 3> _cache;
	rpl::lifetime _lifetime;

};

class TopBars final : public Ui::RpWidget {
public:
	TopBars(
		not_null<Ui::RpWidget*> parent,
		not_null<Ui::RpWidget*> section,
		Fn<BlurBackdrop(QRect)> backdrop);

	static void SetupBackground(
		not_null<Ui::RpWidget*> wrap,
		style::color color);
	void invalidateBlurBackdrop();

private:
	Ui::RpWidget _background;
	std::unique_ptr<BlurBackground> _blur;

};

} // namespace HistoryView
