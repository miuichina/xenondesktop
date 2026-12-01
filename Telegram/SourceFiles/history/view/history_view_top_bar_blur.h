#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/spoiler_mess.h"
#include "base/weak_ptr.h"

#include <QtGui/QImage>

#include <vector>

class Painter;

namespace HistoryView {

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
	void paint(
		Painter &p,
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render);

private:
	QImage _image;
	QRect _area;
	float64 _scale = 0.;
	uint64 _revision = 0;

};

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
		Fn<QImage()> backdrop,
		Fn<QColor()> tint,
		float tintOpacity = -1.f,
		Fn<float()> strength = nullptr);
	~BlurBackground();
	void invalidate();
	void setRadiusStrength(Fn<float()> strength);

private:
	void paint();
	void createSurface();
	not_null<Ui::RpWidget*> _target;
	Fn<QImage()> _backdrop;
	Fn<QColor()> _tint;
	float _tintOpacity = -1.f;
	Fn<float()> _strength;
	Fn<float()> _radiusStrength;
	QImage _image;
	QImage _original;
	QImage _raster;
	std::vector<QImage> _blurLevels;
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
