#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/spoiler_mess.h"
#include "base/weak_ptr.h"

#include <QtGui/QImage>

#include <memory>
#include <vector>

class Painter;

namespace Ui {
class ChatTheme;
} // namespace Ui

namespace HistoryView {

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
	BlurBackdrop(QImage image, bool blurred = false)
	: image(std::move(image))
	, blurred(blurred) {
	}

	QImage image;
	bool blurred = false;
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
	[[nodiscard]] bool intersects(QRect area) const;
	[[nodiscard]] BlurBackdrop render(
		not_null<QWidget*> widget,
		QRect area,
		QPoint origin,
		float strength,
		not_null<Ui::ChatTheme*> theme,
		Fn<void(Painter&, QRect)> content);
	void paint(
		Painter &p,
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render,
		int radius = 0,
		float64 ratio = 1.);

private:
	[[nodiscard]] QImage blurredSlice(
		QRect area,
		float64 scale,
		int radius,
		float64 ratio) const;
	QImage _image;
	std::shared_ptr<QImage> _blurred;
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
	QImage backdrop,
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
	QImage _image;
	QImage _original;
	bool _preblurred = false;
	QImage _raster;
	uint64 _generation = 0;
	bool _refreshing = false;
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

} // namespace HistoryView
