#include "history/view/history_view_top_bar_blur.h"
#include "history/view/controls/history_view_compose_controls.h"
#include "history/view/history_view_blur_kernel.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_top_bar_widget.h"

#include "base/options.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "ui/widgets/elastic_scroll.h"
#include "window/main_window.h"
#include "window/section_widget.h"
#include "ui/chat/chat_theme.h"
#include "crl/crl_async.h"
#include "crl/crl_on_main.h"
#include "ui/image/image_prepare.h"
#include "ui/effects/layer_backdrop.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/ui_utility.h"

#include "ui/gl/gl_surface.h"
#include "ui/rhi/rhi_image.h"
#include "ui/rhi/rhi_renderer.h"
#include "ui/rhi/rhi_shader.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_info.h"

#ifdef Q_OS_WIN
#include "platform/win/main_window_win.h"
#endif

#include <QtCore/QScopedValueRollback>
#include <QtCore/QVariant>

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
#include <rhi/qrhi.h>
#include <QRhiWidget>
#endif

namespace HistoryView {
namespace {

auto BlurSnapshotDepth = 0;
auto ChatWallpaperHiddenDepth = 0;

[[nodiscard]] float64 BlurRadius(int imageHeight, int height) {
	const auto padding = st::topBarBlurRadius;
	const auto factor = imageHeight / float64(height + 2 * padding);
	const auto intensity = std::clamp(
		base::options::value<int>(kOptionBlurIntensity), 1, 200);
	return padding * factor * intensity / 100.;
}

[[nodiscard]] QRect RequiredBlurArea(QRect area, float64 scale, int radius) {
	const auto margin = radius
		? std::max(0, int(std::ceil((radius + 1) / scale)) - st::topBarBlurRadius)
		: 0;
	return area.adjusted(0, -margin, 0, margin);
}

base::options::toggle OptionChatWallpaperBlur({
	.id = kOptionChatWallpaperBlur,
	.name = "Chat wallpaper in blurred panels",
	.scope = [] {
#if !defined Q_OS_WIN && !defined Q_OS_MAC
		return true;
#else
		return false;
#endif
	},
});

base::options::toggle OptionRealtimeBlur({
	.id = kOptionRealtimeBlur,
	.name = "Real-time blur",
});

class BlurCover final : public Ui::RpWidget {
public:
	using Ui::RpWidget::RpWidget;

};

#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)

struct BlurUniforms {
	float step[2] = {};
	float flip = 0.f;
	float count = 0.f;
	std::array<std::array<float, 4>, 32> taps = {};
};

struct GlassUniforms {
	float tint[4] = {};
	float crop[2] = {};
	float flip = 0.f;
	float opacity = 1.f;
	float fade = 1.f;
	float preserveAlpha = 0.f;
	float padding[2] = {};
};

static_assert(sizeof(BlurUniforms) == 528);
static_assert(sizeof(GlassUniforms) == 48);

class BlurRenderer final : public Ui::GL::Renderer, public Ui::Rhi::Renderer {
public:
	BlurRenderer(
		Fn<TopBarBlurFrame()> frame,
		Fn<void()> failed,
		Fn<void()> ready,
		Fn<void()> reset)
	: _frame(std::move(frame))
	, _failed(std::move(failed))
	, _rendered(std::move(ready))
	, _reset(std::move(reset)) {
	}

	void render(QRhi *rhi, QRhiRenderTarget *rt, QRhiCommandBuffer *cb) override;
	void releaseResources() override;

private:
	struct Pass {
		std::unique_ptr<QRhiTexture> texture;
		std::unique_ptr<QRhiTextureRenderTarget> target;
		std::unique_ptr<QRhiRenderPassDescriptor> descriptor;
		std::unique_ptr<QRhiBuffer> uniforms;
		std::unique_ptr<QRhiShaderResourceBindings> bindings;
		std::unique_ptr<QRhiGraphicsPipeline> pipeline;

		void clear() {
			pipeline.reset();
			bindings.reset();
			uniforms.reset();
			target.reset();
			descriptor.reset();
			texture.reset();
		}
	};

	bool prepare(QRhi *rhi, QRhiRenderTarget *rt, QSize size);
	bool preparePass(Pass &pass, bool glass, QRhiRenderTarget *rt);
	void draw(QRhiCommandBuffer *cb, Pass &pass, QRhiRenderTarget *rt);

	Fn<TopBarBlurFrame()> _frame;
	Fn<void()> _failed;
	Fn<void()> _rendered;
	Fn<void()> _reset;
	QRhi *_rhi = nullptr;
	QRhiRenderPassDescriptor *_screenDescriptor = nullptr;
	int _sampleCount = 0;
	QSize _size;
	Ui::Rhi::Image _backdrop;
	Ui::Rhi::Image _foreground;
	Ui::Rhi::Image _original;
	std::unique_ptr<QRhiBuffer> _vertices;
	std::unique_ptr<QRhiSampler> _sampler;
	Pass _horizontal;
	Pass _vertical;
	Pass _glass;
	qint64 _backdropKey = 0;
	float _radius = -1.f;
	float _kernelRadius = -1.f;
	BlurKernel _kernel;
	bool _ready = false;

};

bool BlurRenderer::preparePass(Pass &pass, bool glass, QRhiRenderTarget *rt) {
	if (!glass) {
		pass.texture.reset(_rhi->newTexture(
			QRhiTexture::RGBA8, _size, 1, QRhiTexture::RenderTarget));
		if (!pass.texture->create()) {
			return false;
		}
		pass.target.reset(_rhi->newTextureRenderTarget(
			QRhiTextureRenderTargetDescription(
				QRhiColorAttachment(pass.texture.get()))));
		pass.descriptor.reset(pass.target->newCompatibleRenderPassDescriptor());
		pass.target->setRenderPassDescriptor(pass.descriptor.get());
		if (!pass.target->create()) {
			return false;
		}
		rt = pass.target.get();
	}
	pass.uniforms.reset(_rhi->newBuffer(
		QRhiBuffer::Dynamic,
		QRhiBuffer::UniformBuffer,
		glass ? sizeof(GlassUniforms) : sizeof(BlurUniforms)));
	if (!pass.uniforms->create()) {
		return false;
	}
	pass.bindings.reset(_rhi->newShaderResourceBindings());
	const auto uniform = QRhiShaderResourceBinding::uniformBuffer(
		0, QRhiShaderResourceBinding::FragmentStage, pass.uniforms.get());
	const auto texture = QRhiShaderResourceBinding::sampledTexture(
		1,
		QRhiShaderResourceBinding::FragmentStage,
		glass ? _vertical.texture.get()
			: (&pass == &_horizontal)
			? _backdrop.texture()
			: _horizontal.texture.get(),
		_sampler.get());
	if (glass) {
		pass.bindings->setBindings({
			uniform,
			texture,
			QRhiShaderResourceBinding::sampledTexture(
				2,
				QRhiShaderResourceBinding::FragmentStage,
				_foreground.texture(),
				_sampler.get()),
			QRhiShaderResourceBinding::sampledTexture(
				3,
				QRhiShaderResourceBinding::FragmentStage,
				_original.image().isNull()
					? _backdrop.texture()
					: _original.texture(),
				_sampler.get()),
		});
	} else {
		pass.bindings->setBindings({ uniform, texture });
	}
	if (!pass.bindings->create()) {
		return false;
	}
	QRhiVertexInputLayout layout;
	layout.setBindings({ { 4 * sizeof(float) } });
	layout.setAttributes({
		{ 0, 0, QRhiVertexInputAttribute::Float2, 0 },
		{ 0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float) },
	});
	pass.pipeline.reset(_rhi->newGraphicsPipeline());
	pass.pipeline->setShaderStages({
		{ QRhiShaderStage::Vertex, Ui::Rhi::ShaderFromFile(
			u":/shaders/passthrough.vert.qsb"_q) },
		{ QRhiShaderStage::Fragment, Ui::Rhi::ShaderFromFile(glass
			? u":/shaders/top_bar_glass.frag.qsb"_q
			: u":/shaders/top_bar_blur.frag.qsb"_q) },
	});
	pass.pipeline->setVertexInputLayout(layout);
	pass.pipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
	pass.pipeline->setSampleCount(rt->sampleCount());
	pass.pipeline->setShaderResourceBindings(pass.bindings.get());
	pass.pipeline->setRenderPassDescriptor(rt->renderPassDescriptor());
	return pass.pipeline->create();
}

bool BlurRenderer::prepare(QRhi *rhi, QRhiRenderTarget *rt, QSize size) {
	if (_ready && _rhi == rhi && _size == size
		&& _screenDescriptor == rt->renderPassDescriptor()
		&& _sampleCount == rt->sampleCount()) {
		return true;
	}
	_glass.clear();
	_vertical.clear();
	_horizontal.clear();
	_ready = false;
	_rhi = rhi;
	_size = size;
	_screenDescriptor = rt->renderPassDescriptor();
	_sampleCount = rt->sampleCount();
	_vertices.reset(rhi->newBuffer(
		QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 16 * sizeof(float)));
	_sampler.reset(rhi->newSampler(
		QRhiSampler::Linear,
		QRhiSampler::Linear,
		QRhiSampler::None,
		QRhiSampler::ClampToEdge,
		QRhiSampler::ClampToEdge));
	_ready = _vertices->create()
		&& _sampler->create()
		&& preparePass(_horizontal, false, rt)
		&& preparePass(_vertical, false, rt)
		&& preparePass(_glass, true, rt);
	_backdropKey = 0;
	return _ready;
}

void BlurRenderer::draw(
		QRhiCommandBuffer *cb,
		Pass &pass,
		QRhiRenderTarget *rt) {
	cb->setGraphicsPipeline(pass.pipeline.get());
	const auto size = rt->pixelSize();
	cb->setViewport(QRhiViewport(0, 0, size.width(), size.height()));
	cb->setShaderResources(pass.bindings.get());
	const auto binding = QRhiCommandBuffer::VertexInput(_vertices.get(), 0);
	cb->setVertexInput(0, 1, &binding);
	cb->draw(4);
}

void BlurRenderer::render(
		QRhi *rhi,
		QRhiRenderTarget *rt,
		QRhiCommandBuffer *cb) {
	const auto frame = _frame();
	if (frame.backdrop.isNull() || frame.foreground.isNull()) {
		_reset();
		cb->beginPass(rt, Qt::transparent, { 1.f, 0 });
		cb->endPass();
		return;
	}
	if (_rhi && _rhi != rhi) {
		releaseResources();
	}
	const auto foregroundSize = _foreground.image().size();
	const auto originalSize = _original.image().size();
	const auto shareBackdrop = frame.original.cacheKey() == frame.backdrop.cacheKey();
	_backdrop.setImage(frame.backdrop);
	_foreground.setImage(frame.foreground);
	_original.setImage(shareBackdrop ? QImage() : frame.original);
	if (foregroundSize != frame.foreground.size()
		|| originalSize != _original.image().size()) {
		_ready = false;
	}
	const auto updates = rhi->nextResourceUpdateBatch();
	_backdrop.upload(rhi, updates);
	_foreground.upload(rhi, updates);
	_original.upload(rhi, updates);
	if (!prepare(rhi, rt, frame.backdrop.size())) {
		updates->release();
		cb->beginPass(rt, Qt::transparent, { 1.f, 0 });
		cb->endPass();
		LOG(("Blur: GPU resource creation failed; switching to CPU fallback."));
		_failed();
		return;
	}
	const auto flip = rhi->isYUpInNDC() ? 1.f : -1.f;
	const auto vertices = std::array<float, 16>{
		-1.f, flip, 0.f, 0.f,
		1.f, flip, 1.f, 0.f,
		-1.f, -flip, 0.f, 1.f,
		1.f, -flip, 1.f, 1.f,
	};
	updates->updateDynamicBuffer(_vertices.get(), 0, sizeof(vertices), vertices.data());
	const auto textureFlip = rhi->isYUpInFramebuffer() ? 1.f : 0.f;
	if (_kernelRadius != frame.radius) {
		_kernel = MakeBlurKernel(frame.radius);
		_kernelRadius = frame.radius;
	}
	const auto horizontal = BlurUniforms{
		{ 1.f / _size.width(), 0.f }, 0.f, float(_kernel.count), _kernel.taps };
	const auto vertical = BlurUniforms{
		{ 0.f, 1.f / _size.height() }, textureFlip, float(_kernel.count), _kernel.taps };
	updates->updateDynamicBuffer(
		_horizontal.uniforms.get(), 0, sizeof(horizontal), &horizontal);
	updates->updateDynamicBuffer(
		_vertical.uniforms.get(), 0, sizeof(vertical), &vertical);
	const auto glass = GlassUniforms{
		{ float(frame.tint.redF()), float(frame.tint.greenF()),
			float(frame.tint.blueF()), float(frame.tint.alphaF()) },
		{ frame.cropTop, frame.cropHeight },
		textureFlip,
		frame.backdropOpacity,
		frame.fade,
		frame.original.isNull() ? 0.f : 1.f,
	};
	updates->updateDynamicBuffer(_glass.uniforms.get(), 0, sizeof(glass), &glass);
	const auto stale = (_backdropKey != frame.backdrop.cacheKey())
		|| (_radius != frame.radius);
	if (stale) {
		cb->beginPass(_horizontal.target.get(), Qt::transparent, { 1.f, 0 }, updates);
		draw(cb, _horizontal, _horizontal.target.get());
		cb->endPass();
		cb->beginPass(_vertical.target.get(), Qt::transparent, { 1.f, 0 });
		draw(cb, _vertical, _vertical.target.get());
		cb->endPass();
		_backdropKey = frame.backdrop.cacheKey();
		_radius = frame.radius;
	} else {
		cb->resourceUpdate(updates);
	}
	cb->beginPass(rt, Qt::transparent, { 1.f, 0 });
	draw(cb, _glass, rt);
	cb->endPass();
	if (_rendered) {
		_rendered();
	}
}

void BlurRenderer::releaseResources() {
	_glass.clear();
	_vertical.clear();
	_horizontal.clear();
	_vertices.reset();
	_sampler.reset();
	_backdrop.destroy();
	_foreground.destroy();
	_original.destroy();
	_rhi = nullptr;
	_screenDescriptor = nullptr;
	_backdropKey = 0;
	_radius = -1.f;
	_ready = false;
	if (_reset) {
		_reset();
	}
}

#endif

} // namespace

BlurSnapshot::BlurSnapshot(
		not_null<QWidget*> source,
		BlurSnapshotMode mode)
: _hideChatWallpaper(mode == BlurSnapshotMode::Backdrop
	&& !IncludeChatWallpaperInBlur()) {
	++BlurSnapshotDepth;
	if (_hideChatWallpaper) {
		++ChatWallpaperHiddenDepth;
	}
	if (!kUseBlurSurfaces) {
		return;
	}
	for (const auto child : source->findChildren<QWidget*>()) {
		const auto cover = dynamic_cast<BlurCover*>(child);
		if (cover && cover->parentWidget()->isVisibleTo(source)) {
			const auto surface = cover->parentWidget();
			_surfaces.push_back(surface);
			// QWidget::render skips hidden children. Suppress the surface for
			// this snapshot without posting hide/show events or backing-store damage.
			surface->setAttribute(Qt::WA_WState_Hidden);
		}
	}
}

BlurSnapshot::~BlurSnapshot() {
	--BlurSnapshotDepth;
	if (_hideChatWallpaper) {
		--ChatWallpaperHiddenDepth;
	}
	for (const auto &surface : _surfaces) {
		if (surface) {
			surface->setAttribute(Qt::WA_WState_Hidden, false);
		}
	}
}

bool IsBlurSnapshotActive() {
	return BlurSnapshotDepth != 0;
}

bool IsChatWallpaperHiddenInSnapshot() {
	return ChatWallpaperHiddenDepth != 0;
}

bool IncludeChatWallpaperInBlur() {
	return !OptionChatWallpaperBlur.relevant() || OptionChatWallpaperBlur.value();
}

bool BlurEffectsEnabled([[maybe_unused]] QWidget *widget) {
	return base::options::value<bool>(kOptionBlurEffects);
}

bool BarBackdropEnabled(QWidget *widget) {
#ifdef Q_OS_WIN
	return BlurEffectsEnabled(widget) || Window::UseWallpaperBackdrop();
#else
	return BlurEffectsEnabled(widget);
#endif // Q_OS_WIN
}

QPixmap GrabBlurSnapshot(not_null<QWidget*> source, QRect rect) {
	const auto snapshot = BlurSnapshot(source);
	return Ui::GrabWidget(source, rect);
}

bool UpdateBlurFrame(TopBarBlurFrame &cached, TopBarBlurFrame frame) {
	const auto changed = cached.backdrop.cacheKey() != frame.backdrop.cacheKey()
		|| cached.foreground.cacheKey() != frame.foreground.cacheKey()
		|| cached.original.cacheKey() != frame.original.cacheKey()
		|| cached.tint != frame.tint
		|| cached.radius != frame.radius
		|| cached.fade != frame.fade
		|| cached.backdropOpacity != frame.backdropOpacity
		|| cached.cropTop != frame.cropTop
		|| cached.cropHeight != frame.cropHeight;
	cached = std::move(frame);
	return changed;
}

void BlurBackdropCache::invalidate() {
	++_revision;
	_image = QImage();
	_blurred.reset();
	_dirty = {};
}

void BlurBackdropCache::markDirty(QRect area) {
	// Animated messages in the look-ahead margin need a fresh capture only
	// when they enter the blur kernel of a visible panel.
	if (intersects(area)) {
		_dirty |= area;
	}
}

bool BlurBackdropCache::intersects(QRect area) const {
	return (!_image.isNull() && _area.intersects(area))
		|| (_blurred && _blurred->area.intersects(area));
}

BlurBackdrop BlurBackdropCache::render(
		not_null<QWidget*> widget,
		QRect area,
		QPoint origin,
		float strength,
		not_null<Ui::ChatTheme*> theme,
		Fn<void(Painter&, QRect)> content,
		bool animating) {
	const auto padding = st::topBarBlurRadius;
	const auto clip = area.adjusted(0, -padding, 0, padding);
	const auto ratio = widget->devicePixelRatioF();
	const auto scale = ratio / BlurTextureDownscale();
	const auto size = QSize(
		std::max(int(std::ceil(clip.width() * scale)), 1),
		std::max(int(std::ceil(clip.height() * scale)), 1));
	const auto local = clip.translated(-origin);
	const auto wallpaperOnly = (local.right() < 0);
	const auto wallpaper = IncludeChatWallpaperInBlur();
	const auto fixed = Ui::BackgroundUsesDeviceCoordinates
		&& Ui::BackgroundUsesDeviceCoordinates(widget);
	const auto fill = !wallpaper
		? std::make_optional(st::windowBg->c)
#ifdef Q_OS_WIN
		: Platform::MicaBackdropActive(widget)
		? std::make_optional(QColor(Qt::transparent))
#endif // Q_OS_WIN
		: theme->background().colorForFill;
	const auto pixels = BlurRadius(size.height(), area.height());
	auto radius = (!wallpaperOnly && !kUseBlurSurfaces && !fixed
		&& strength == 1.f && pixels >= 1.)
		? int(base::SafeRound(pixels))
		: 0;
	auto result = BlurBackdrop();
	if (radius && !fill) {
		result.wallpaper = blurredWallpaper(
			theme, widget->size(), clip, size, ratio, radius);
		if (result.wallpaper.isNull()) {
			radius = 0;
		}
	}
	const auto required = RequiredBlurArea(local, scale, radius);
	if (_dirty.intersects(required)) {
		invalidate();
	}
	const auto ready = !animating && radius && _blurred && !_blurred->image.isNull()
		&& _scale == scale && _ratio == ratio && _radius == radius
		&& _blurred->area.width() == local.width()
		&& _blurred->area.contains(required);
	if (ready) {
		// Share the worker's immutable image. Copying even one padded strip
		// per bar and scroll tick is expensive on a wide, high-DPI window.
		result.image = _blurred->image;
		result.source = QRect(
			(area.topLeft() - origin - _blurred->area.topLeft()) * ratio,
			area.size() * ratio);
		result.fill = fill.value_or(QColor());

		// Start the next band before reaching the edge. Until the worker
		// finishes, the previous band still covers the current scroll offset.
		const auto lead = local.height() / 2;
		if (_blurred->area == _area
			&& !_area.contains(required.adjusted(0, -lead, 0, lead))) {
			prepare(local, scale, std::move(content), radius, ratio, true);
		}
		return result;
	}
	auto image = QImage(size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	Painter p(&image);
	p.scale(
		image.width() / float64(clip.width()),
		image.height() / float64(clip.height()));
	p.translate(-clip.topLeft());
#ifdef Q_OS_WIN
	const auto scope = Platform::WallpaperPaintScope(
		widget, true, p.worldTransform());
#endif
	if (!wallpaper) {
		p.fillRect(clip, st::windowBg);
	} else if (result.wallpaper.isNull()) {
		Window::SectionWidget::PaintBackground(p, theme, widget->size(), clip, true);
	}
	if (wallpaperOnly) {
		p.end();
		return std::move(image);
	}
	p.translate(origin);
	p.setClipRect(local);
	// A reveal changes on every tick. Draw just the sampled strip and
	// resume caching larger scroll bands once the last row has settled.
	if (fixed || animating) {
		content(p, local);
	} else {
		paint(p, local, scale, std::move(content), radius, ratio);
	}
	p.end();
	result.image = std::move(image);
	return result;
}

QImage BlurBackdropCache::blurredWallpaper(
		not_null<Ui::ChatTheme*> theme,
		QSize viewport,
		QRect clip,
		QSize size,
		float64 ratio,
		int radius) {
	// During a theme change or resize the current pixmap may be only one
	// part of the background. Use the regular combined filter until stable.
	const auto &state = theme->backgroundState(viewport);
	if (state.shown < 1. || state.now.area != viewport
		|| state.now.pixmap.isNull() || theme->background().giftId
		|| IsChatWallpaperHiddenInSnapshot()) {
		return {};
	}
	const auto key = state.now.pixmap.cacheKey();
	const auto output = clip.size() * ratio;
	// Header, pinned and translation bars can sample three different strips.
	for (auto i = begin(_wallpapers); i != end(_wallpapers); ++i) {
		if (i->key == key && i->clip == clip && i->radius == radius
			&& i->size == size && i->blurred.size() == output) {
			std::rotate(begin(_wallpapers), i, i + 1);
			return _wallpapers.front().blurred;
		}
	}
	auto image = QImage(size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		p.scale(
			size.width() / float64(clip.width()),
			size.height() / float64(clip.height()));
		p.translate(-clip.topLeft());
		Window::SectionWidget::PaintBackground(p, theme, viewport, clip, true);
	}
	std::rotate(begin(_wallpapers), end(_wallpapers) - 1, end(_wallpapers));
	auto &entry = _wallpapers.front();
	entry.key = key;
	entry.clip = clip;
	entry.size = size;
	entry.radius = radius;
	entry.blurred = Ui::BlurBackdropImage(std::move(image), radius).scaled(
		output, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	return entry.blurred;
}

void BlurBackdropCache::paint(
		Painter &p,
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render,
		int radius,
		float64 ratio) {
	if (area.isEmpty()) {
		return;
	}
	const auto band = prepare(area, scale, std::move(render), radius, ratio, false);
	p.save();
	p.setClipRect(area, Qt::IntersectClip);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(
		QRectF(band.area.topLeft(), QSizeF(band.image.size()) / scale),
		band.image);
	p.restore();
}

BlurBackdropCache::Band BlurBackdropCache::prepare(
		QRect area,
		float64 scale,
		Fn<void(Painter&, QRect)> render,
		int radius,
		float64 ratio,
		bool ahead) {
	const auto previous = ahead ? _blurred : nullptr;
	auto image = _image;
	auto bounds = _area;
	const auto required = RequiredBlurArea(area, scale, radius);
	if (ahead || image.isNull() || _scale != scale
		|| bounds.width() != area.width() || !bounds.contains(required)) {
		const auto revision = _revision;
		const auto extra = area.height() + (radius ? area.height() / 2 : 0);
		bounds = required.adjusted(0, -extra, 0, extra);
		if (radius) {
			// Keep the sampling grid stable as the rolling band advances.
			// 24 rows cover 1/2/3 downscaling at quarter DPI steps.
			constexpr auto rows = 24;
			bounds.setTop(int(std::floor(bounds.top() / float64(rows))) * rows);
			bounds.setHeight(((bounds.height() + rows - 1) / rows) * rows);
		}
		const auto textureSize = QSize(
			std::max(int(std::ceil(bounds.width() * scale)), 1),
			std::max(int(std::ceil(bounds.height() * scale)), 1));
		image = QImage(textureSize, QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		{
			Painter cached(&image);
			cached.scale(scale, scale);
			cached.translate(-bounds.topLeft());
			cached.setClipRect(bounds);
			render(cached, bounds);
		}
		if (_revision == revision) {
			_blurred.reset();
			_dirty = previous ? _dirty.intersected(previous->area) : QRegion();
			_scale = scale;
			_area = bounds;
			_image = image;
		}
	}
	if (radius && !_image.isNull() && (!_blurred || _radius != radius
			|| _ratio != ratio)) {
		_radius = radius;
		_ratio = ratio;
		const auto size = bounds.size() * ratio;
		_blurred = std::make_shared<Band>();
		if (previous) {
			*_blurred = *previous;
		}
		const auto weak = std::weak_ptr(_blurred);
		crl::async([weak, image, radius, size, bounds]() mutable {
			if (weak.expired()) {
				return;
			}
			auto result = Ui::BlurBackdropImage(std::move(image), radius);
			if (weak.expired()) {
				return;
			}
			if (result.size() != size) {
				result = result.scaled(
					size,
					Qt::IgnoreAspectRatio,
					Qt::SmoothTransformation);
			}
			crl::on_main([weak, bounds, result = std::move(result)]() mutable {
				if (const auto slot = weak.lock()) {
					*slot = { std::move(result), bounds };
				}
			});
		});
	}
	return { std::move(image), bounds };
}

const QImage &EmptyBlurForeground() {
	static const auto result = [] {
		auto image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		return image;
	}();
	return result;
}

void UpdateBlurForeground(
		QImage &cached,
		QSize size,
		float64 ratio,
		Fn<void(Painter&)> render) {
	auto image = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	{
		Painter p(&image);
		render(p);
	}
	if (image != cached || cached.devicePixelRatioF() != ratio) {
		cached = std::move(image);
	}
}

float64 BlurTextureDownscale() {
	const auto intensity = (std::clamp(
		base::options::value<int>(kOptionBlurIntensity), 1, 200) - 1) / 199.;
	return (intensity < 0.15) ? 1. : (intensity < 0.6) ? 2. : 3.;
}

QImage PrepareBlurImage(const QImage &source, QSize size, bool fullResolution) {
	if (source.isNull() || size.isEmpty()) {
		return QImage();
	}
	const auto padding = st::topBarBlurRadius;
	const auto scale = source.devicePixelRatioF() / (fullResolution ? 1. : BlurTextureDownscale());
	const auto bandHeight = size.height() + 2 * padding;
	auto result = QImage(
		QSize(
			std::max(int(std::ceil(size.width() * scale)), 1),
			std::max(int(std::ceil(bandHeight * scale)), 1)),
		QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	Painter p(&result);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.scale(result.width() / float64(size.width()), result.height() / float64(bandHeight));
	p.drawImage(QRect(0, padding, size.width(), size.height()), source);
	p.drawImage(QRect(0, 0, size.width(), padding), source,
		QRect(0, 0, source.width(), 1));
	p.drawImage(QRect(0, padding + size.height(), size.width(), padding), source,
		QRect(0, source.height() - 1, source.width(), 1));
	return result;
}

TopBarBlurFrame MakeBlurFrame(
		QImage backdrop,
		QImage foreground,
		QColor tint,
		int height,
		float tintOpacity,
		float strength) {
	const auto padding = st::topBarBlurRadius;
	const auto bandHeight = height + 2 * padding;
	const auto radius = float(BlurRadius(backdrop.height(), height) * strength);
	tint.setAlphaF(tintOpacity >= 0.f ? tintOpacity : st::topBarBlurTintOpacity);
#ifdef Q_OS_WIN
	if (Window::UseWallpaperBackdrop() && tintOpacity < 0.f) {
		tint.setAlphaF(0.);
	}
#endif
	auto opacity = 1.f;
	return {
		.backdrop = std::move(backdrop),
		.foreground = std::move(foreground),
		.original = {},
		.tint = tint,
		.radius = radius,
		.backdropOpacity = opacity,
		.cropTop = padding / float(bandHeight),
		.cropHeight = height / float(bandHeight),
	};
}

void PaintBlurBackdrop(
		Painter &p,
		QRect area,
		BlurBackdrop frame,
		QColor tint,
		float tintOpacity,
		float strength,
		BlurRasterCache *cache) {
	auto backdrop = std::move(frame.image);
	if (backdrop.isNull() || area.isEmpty()) {
		return;
	}
	const auto padding = st::topBarBlurRadius;
	const auto sourceRect = [&](const QImage &image) {
		const auto factor = image.height() / float64(area.height() + 2 * padding);
		return QRectF(0, padding * factor, image.width(), area.height() * factor);
	};
	if (!frame.source.isEmpty()) {
		strength = 0.f;
	}
	const auto radiusPixels = BlurRadius(backdrop.height(), area.height())
		* strength;
	const auto radius = std::max(1, int(base::SafeRound(radiusPixels)));
	const auto sharp = (radiusPixels > 0. && radiusPixels < 1.)
		? backdrop
		: QImage();
	if (strength > 0.f) {
		if (!cache) {
			backdrop = Ui::BlurBackdropImage(std::move(backdrop), radius);
		} else {
			const auto key = backdrop.cacheKey();
			if (cache->sourceKey != key || cache->radius != radius) {
				cache->sourceKey = key;
				cache->radius = radius;
				cache->image = Ui::BlurBackdropImage(std::move(backdrop), radius);
			}
			backdrop = cache->image;
		}
	}
	p.save();
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	if (!frame.wallpaper.isNull()) {
		p.drawImage(area, frame.wallpaper, sourceRect(frame.wallpaper));
	} else if (frame.fill.isValid() && frame.fill.alpha()) {
		p.QPainter::fillRect(area, frame.fill);
	}
	if (!frame.source.isEmpty()) {
		p.drawImage(area, backdrop, frame.source);
	} else if (!sharp.isNull()) {
		const auto source = sourceRect(backdrop);
		p.drawImage(area, sharp, source);
		const auto opacity = p.opacity();
		p.setOpacity(opacity * radiusPixels);
		p.drawImage(area, backdrop, source);
		p.setOpacity(opacity);
	} else {
		p.drawImage(area, backdrop, sourceRect(backdrop));
	}
	tint.setAlphaF(tintOpacity >= 0.f ? tintOpacity : st::topBarBlurTintOpacity);
#ifdef Q_OS_WIN
	if (Window::UseWallpaperBackdrop() && tintOpacity < 0.f) {
		tint.setAlphaF(0.);
	}
#endif
	p.fillRect(area, tint);
	p.restore();
}

std::unique_ptr<Ui::RpWidgetWrap> CreateTopBarBlur(
		QWidget *parent,
		Fn<TopBarBlurFrame()> frame,
		Fn<void()> failed) {
	if (!kUseBlurSurfaces) {
		return nullptr;
	}
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
	if (Ui::GL::WidgetsRhiSupported()) {
		struct StartupState {
			QPointer<Ui::RpWidget> cover;
			TopBarBlurFrame frame;
			QImage raster;
			bool rendered = false;
		};
		const auto state = std::make_shared<StartupState>();
		auto surface = Ui::GL::CreateSurfaceRhi(
			parent,
			std::make_unique<BlurRenderer>(frame, failed, [=] {
				state->rendered = true;
			}, [=] {
				state->rendered = false;
				if (const auto cover = state->cover.data()) {
					crl::on_main(cover, [=] {
						if (!state->rendered) {
							cover->show();
							cover->update();
						}
					});
				}
			}));
		const auto widget = surface->rpWidget();
		widget->setAttribute(Qt::WA_OpaquePaintEvent, false);
		const auto cover = Ui::CreateChild<BlurCover>(widget);
		state->cover = cover;
		cover->setAttribute(Qt::WA_TransparentForMouseEvents);
		cover->setFocusPolicy(Qt::NoFocus);
		surface->sizeValue() | rpl::on_next([=] {
			state->rendered = false;
			cover->setGeometry(widget->rect());
			cover->show();
		}, cover->lifetime());
		surface->events() | rpl::on_next([=](not_null<QEvent*> event) {
			if (event->type() == QEvent::Show
				|| event->type() == QEvent::ScreenChangeInternal) {
				state->rendered = false;
				cover->show();
				cover->update();
			}
		}, cover->lifetime());
		cover->paintRequest() | rpl::on_next([=] {
			const auto changed = UpdateBlurFrame(state->frame, frame());
			const auto &current = state->frame;
			const auto ratio = cover->devicePixelRatioF();
			const auto size = cover->size() * ratio;
			if (changed || state->raster.size() != size
				|| state->raster.devicePixelRatioF() != ratio) {
				state->raster = QImage(size, QImage::Format_ARGB32_Premultiplied);
				state->raster.setDevicePixelRatio(ratio);
				state->raster.fill(Qt::transparent);
				Painter p(&state->raster);
				p.setRenderHint(QPainter::SmoothPixmapTransform);
				const auto draw = [&](const QImage &image) {
					p.drawImage(cover->rect(), image, QRectF(
						0.,
						current.cropTop * image.height(),
						image.width(),
						current.cropHeight * image.height()));
				};
				p.setOpacity(current.backdropOpacity);
				if (!current.original.isNull()) {
					draw(current.original);
				}
				auto blurred = current.backdrop;
				if (current.radius > 0.f && !blurred.isNull()) {
					blurred = Ui::BlurBackdropImage(
						std::move(blurred),
						std::max(1, int(base::SafeRound(current.radius))));
				}
				p.setOpacity(current.backdropOpacity * current.fade);
				draw(blurred);
				p.fillRect(cover->rect(), current.tint);
				p.setOpacity(1.);
				p.drawImage(cover->rect(), current.foreground);
			}
			Painter p(cover);
			p.drawImage(QPoint(), state->raster);
		}, cover->lifetime());
		cover->show();
		QObject::connect(
			static_cast<QRhiWidget*>(widget),
			&QRhiWidget::renderFailed,
			cover,
			[=] { failed(); });
		QObject::connect(
			static_cast<QRhiWidget*>(widget),
			&QRhiWidget::frameSubmitted,
			cover,
			[=] {
				if (state->rendered && !cover->isHidden()) {
					crl::on_main(cover, [=] {
						if (state->rendered) {
							cover->hide();
							state->raster = QImage();
							state->frame = TopBarBlurFrame();
						}
					});
				}
			});
		return surface;
	}
#endif
	[[maybe_unused]] static const auto logged = [] {
		LOG(("Blur: CPU fallback, Qt RHI unavailable or disabled."));
		return true;
	}();
	return nullptr;
}

BlurBackground::BlurBackground(
		not_null<Ui::RpWidget*> target,
		Fn<BlurBackdrop()> backdrop,
		Fn<QColor()> tint,
		float tintOpacity,
		Fn<float()> strength)
: _target(target)
, _backdrop(std::move(backdrop))
, _tint(std::move(tint))
, _tintOpacity(tintOpacity)
, _strength(std::move(strength)) {
#ifdef Q_OS_WIN
	Platform::WallpaperBackdropChanges() | rpl::on_next([=] {
		invalidate();
	}, _lifetime);
#endif
	_target->paintRequest() | rpl::on_next([=] { paint(); }, _lifetime);
	_target->sizeValue() | rpl::on_next([=] { invalidate(); }, _lifetime);
	rpl::merge(
		base::options::lookup<bool>(kOptionBlurEffects).changes(),
		base::options::lookup<int>(kOptionBlurIntensity).changes()
	) | rpl::on_next([=] { invalidate(); }, _lifetime);
}

BlurBackground::~BlurBackground() = default;

void BlurBackground::setRadiusStrength(Fn<float()> strength) {
	_radiusStrength = std::move(strength);
	invalidate();
}

void BlurBackground::invalidate() {
	++_generation;
	_frame = {};
	_original = QImage();
	_raster = QImage();
	_target->update();
}

void BlurBackground::refresh() {
#ifdef Q_OS_WIN
	if (_strength && !_frame.image.isNull() && !_refreshing) {
		auto image = PrepareBlurImage(_backdrop().image, _target->size());
		if (image != _frame.image) {
			blurLayer(std::move(image));
		}
		return;
	}
#endif // Q_OS_WIN
	invalidate();
}

#ifdef Q_OS_WIN
void BlurBackground::blurLayer(QImage image) {
	const auto radius = std::max(1, int(base::SafeRound(
		BlurRadius(image.height(), _target->height()))));
	const auto generation = _generation;
	const auto weak = base::make_weak(this);
	const auto size = _target->size();
	const auto ratio = _target->devicePixelRatioF();
	const auto padding = st::topBarBlurRadius;
	_refreshing = true;
	crl::async([=, image = std::move(image)]() mutable {
		const auto blurred = Ui::BlurBackdropImage(image, radius);
		const auto factor = blurred.height()
			/ float64(size.height() + 2 * padding);
		auto raster = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
		{
			QPainter p(&raster);
			p.setRenderHint(QPainter::SmoothPixmapTransform);
			p.setCompositionMode(QPainter::CompositionMode_Source);
			p.drawImage(raster.rect(), blurred, QRectF(
				0, padding * factor, blurred.width(), size.height() * factor));
		}
		raster.setDevicePixelRatio(ratio);
		crl::on_main([
			weak,
			generation,
			image = std::move(image),
			raster = std::move(raster)
		]() mutable {
			if (const auto that = weak.get()) {
				that->_refreshing = false;
				if (that->_generation == generation) {
					that->_frame.image = std::move(image);
					that->_raster = std::move(raster);
				}
				that->_target->update();
			}
		});
	});
}
#endif // Q_OS_WIN

void BlurBackground::captureForeground(Fn<void()> capture) {
	const auto guard = QScopedValueRollback(_capturingForeground, true);
	capture();
}

void BlurBackground::paintPanelBackdrop(Painter &p, QRect area) {
	const auto strength = _radiusStrength ? _radiusStrength() : 1.f;
#ifdef Q_OS_WIN
	if (strength <= 0.f && Platform::MicaBackdropActive(_target)) {
		return;
	}
#endif
	if (!_raster.isNull() && _rasterStrength == strength
		&& _raster.deviceIndependentSize().toSize() == area.size()) {
		p.drawImage(area.topLeft(), _raster);
		return;
	}
	if (_frame.image.isNull()) {
		_frame = _backdrop();
	}
	PaintBlurBackdrop(p, area, _frame, _tint(), _tintOpacity, strength);
}

void BlurBackground::paint() {
	if (_capturingForeground) {
		// Isolate the composer children from the section wallpaper below.
		auto p = QPainter(_target);
		p.setCompositionMode(QPainter::CompositionMode_Source);
		p.fillRect(_target->rect(), Qt::transparent);
		return;
	}
#ifdef Q_OS_WIN
	const auto mica = Platform::MicaBackdropActive(_target);
	if (_radiusStrength && mica
		&& !IsBlurSnapshotActive()) {
		Painter p(_target);
		p.setCompositionMode(QPainter::CompositionMode_Source);
		p.QPainter::fillRect(_target->rect(), Qt::transparent);
		if (_radiusStrength() <= 0.f) {
			if (_surface) {
				_surface->rpWidget()->hide();
			}
			return;
		}
	}
	if (Window::UseWallpaperBackdrop() && !_strength
		&& !BlurEffectsEnabled(_target)) {
		// Wallpaper-only mode uses the preblurred desktop texture. When chat
		// blur is enabled, keep rendering messages behind pinned and other bars.
		if (_surface) {
			_surface->rpWidget()->hide();
		}
		Painter p(_target);
		Platform::PaintWallpaperBackground(p, _target->rect(), _tint());
		return;
	}
#endif
	const auto enabled = BlurEffectsEnabled(_target);
	if (enabled && _frame.image.isNull()) {
		_frame = _backdrop();
#ifdef Q_OS_WIN
		// Keep the full-window overlay in the backing store. A second RHI
		// layer would cover the texture widgets underneath during the fade.
		if (_strength) {
			_frame.image = PrepareBlurImage(_frame.image, _target->size());
		}
#else // Q_OS_WIN
		if (_strength && !_frame.image.isNull()) {
			_original = PrepareBlurImage(_frame.image, _target->size(), true);
			const auto downscale = BlurTextureDownscale();
			_frame.image = _original.scaled(
				QSize(
					std::max(int(std::ceil(_original.width() / downscale)), 1),
					std::max(int(std::ceil(_original.height() / downscale)), 1)),
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
		}
#endif // Q_OS_WIN
	}
	const auto shown = enabled && !_frame.image.isNull();
	const auto rasterOnly = !kUseBlurSurfaces
		|| !_frame.source.isEmpty()
		|| !_target->mask().isEmpty();
	if (rasterOnly && _surface) {
		_surface.reset();
	}
	// An excluded wallpaper must not be replaced by the flat capture
	// at the first frame. Fade the raster directly over the live window.
	const auto fadeOverWindow = _strength && !IncludeChatWallpaperInBlur();
#if defined Q_OS_WIN || defined Q_OS_MAC
	if (_strength) {
		_target->setAttribute(Qt::WA_OpaquePaintEvent, shown);
	}
#endif
#ifdef Q_OS_WIN
	if (shown && _strength) {
		if (_raster.isNull() && !_refreshing) {
			blurLayer(_frame.image);
		}
		const auto fade = _raster.isNull()
			? 0.f
			: std::clamp(_strength(), 0.f, 1.f);
		auto p = Painter(_target);
		p.setCompositionMode(QPainter::CompositionMode_Source);
		if (fade < 1.f) {
			const auto original = _backdrop().image;
			const auto ratio = _target->devicePixelRatioF();
			if (original.size() == _target->size() * ratio
				&& original.devicePixelRatioF() == ratio) {
				p.drawImage(QPoint(), original);
			} else {
				p.setRenderHint(QPainter::SmoothPixmapTransform);
				p.drawImage(_target->rect(), original, QRectF(original.rect()));
			}
		}
		if (fade > 0.f) {
			p.setOpacity(fade);
			p.drawImage(QPoint(), _raster);
			p.setOpacity(1.);
		}
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		auto tint = _tint();
		tint.setAlphaF(_tintOpacity >= 0.f ? _tintOpacity : 0.f);
		if (tint.alpha()) {
			p.fillRect(_target->rect(), tint);
		}
		return;
	}
#endif // Q_OS_WIN
	if (shown && !_surface && !_failed && !_surfacePending
		&& !rasterOnly && !IsBlurSnapshotActive()) {
		_surfacePending = true;
		crl::on_main(this, [=] {
			_surfacePending = false;
			if (BlurEffectsEnabled(_target)
				&& _target->mask().isEmpty()) {
				createSurface();
				_target->update();
			}
		});
	}
	if (_surface && !IsBlurSnapshotActive()) {
		_surface->rpWidget()->setGeometry(_target->rect());
		_surface->rpWidget()->setVisible(shown);
		const auto tint = _tint();
		auto opacity = 1.;
		const auto fade = _strength ? _strength() : 1.f;
		const auto radiusStrength = _radiusStrength ? _radiusStrength() : 1.f;
		if (shown && (_surfaceImageKey != _frame.image.cacheKey()
			|| _surfaceTint != tint || _surfaceOpacity != opacity
			|| _surfaceFade != fade || _surfaceRadiusStrength != radiusStrength)) {
			_surfaceImageKey = _frame.image.cacheKey();
			_surfaceTint = tint;
			_surfaceOpacity = opacity;
			_surfaceFade = fade;
			_surfaceRadiusStrength = radiusStrength;
			_surface->rpWidget()->update();
		}
	} else if (shown && !_frame.source.isEmpty()) {
		Painter p(_target);
		PaintBlurBackdrop(p, _target->rect(), _frame, _tint(), _tintOpacity);
	} else if (shown) {
		const auto tint = _tint();
		const auto ratio = _target->devicePixelRatioF();
		auto opacity = 1.;
		const auto fade = _strength ? _strength() : 1.f;
		const auto strength = _radiusStrength ? _radiusStrength() : 1.f;
		const auto tintOpacity = _tintOpacity;
		if (_raster.isNull() || _raster.size() != _target->size() * ratio
			|| _rasterTint != tint
			|| _rasterOpacity != opacity || _rasterStrength != strength
			|| _raster.devicePixelRatioF() != ratio) {
			_rasterStrength = strength;
			_rasterTint = tint;
			_rasterOpacity = opacity;
			_raster = QImage(
				_target->size() * ratio,
				QImage::Format_ARGB32_Premultiplied);
			_raster.setDevicePixelRatio(ratio);
			_raster.fill(Qt::transparent);
			Painter p(&_raster);
			PaintBlurBackdrop(
				p,
				_target->rect(),
				_frame,
				tint,
				tintOpacity,
				strength);
			if (_strength && !_original.isNull()) {
				p.setCompositionMode(QPainter::CompositionMode_DestinationIn);
				const auto padding = st::topBarBlurRadius;
				const auto factor = _original.height()
					/ float64(_target->height() + 2 * padding);
				p.drawImage(_target->rect(), _original, QRectF(0,
					padding * factor, _original.width(), _target->height() * factor));
			}
		}
		Painter p(_target);
		if (_strength && !fadeOverWindow && fade < 1.f) {
			PaintBlurBackdrop(
				p,
				_target->rect(),
				_original,
				Qt::transparent,
				0.f,
				0.f);
		}
		p.setOpacity(fade);
		p.drawImage(QPoint(), _raster);
	}
}

void BlurBackground::createSurface() {
	_surface = CreateTopBarBlur(_target, [=] {
		const auto strength = _radiusStrength ? _radiusStrength() : 1.f;
		auto frame = MakeBlurFrame(
			_frame.image,
			EmptyBlurForeground(),
			_tint(),
			_target->height(),
			_tintOpacity,
			strength);
		frame.original = _original;
		frame.fade = _strength ? _strength() : 1.f;
		return frame;
	}, [=] {
		crl::on_main(this, [=] {
			_failed = true;
			_surface.reset();
			_target->update();
		});
	});
	_failed = !_surface;
	_raster = QImage();
	if (_surface) {
		const auto widget = _surface->rpWidget();
		widget->setAttribute(Qt::WA_TransparentForMouseEvents);
		widget->setFocusPolicy(Qt::NoFocus);
		widget->setAttribute(Qt::WA_OpaquePaintEvent, false);
		widget->lower();
	}
}

void ListBarBlur::setup(
		not_null<Ui::RpWidget*> section,
		not_null<Ui::ElasticScroll*> scroll,
		not_null<ListWidget*> list,
		not_null<TopBarWidget*> top,
		ComposeControls *compose,
		Fn<void(bool)> invalidatePanels) {
	Expects(!_section);
	_section = section;
	_scroll = scroll;
	_list = list;
	_invalidatePanels = [=](bool contentChanged) {
		if (contentChanged) {
			top->update();
		} else {
			top->invalidateBlurBackdrop();
		}
		if (compose) {
			compose->invalidateBlurBackdrop();
		}
		if (invalidatePanels) {
			invalidatePanels(contentChanged);
		}
	};
	top->setBlurBackdrop([this, top] {
		if (_header.image.isNull()) {
			_header = render(top->geometry());
		}
		return _header;
	});
	if (compose) {
		compose->setBlurBackdrop([this](QRect area) {
			return render(area, bottomStrength());
		}, [this] { return bottomStrength(); });
	}
	scroll->scrolls() | rpl::on_next([this] {
		invalidate(false);
	}, _lifetime);
	rpl::merge(
		list->heightValue() | rpl::to_empty,
		scroll->geometryValue() | rpl::to_empty,
		list->session().downloaderTaskFinished()
	) | rpl::on_next([this] {
		invalidate();
	}, _lifetime);
	rpl::merge(
#ifdef Q_OS_WIN
		Platform::WallpaperBackdropChanges(),
#endif
		base::options::lookup<bool>(kOptionBlurEffects).changes(),
		base::options::lookup<int>(kOptionBlurIntensity).changes(),
		base::options::lookup<bool>(kOptionChatWallpaperBlur).changes()
	) | rpl::on_next([this] {
		invalidate();
		if (!BlurEffectsEnabled(_section)) {
			_invalidatePanels(true);
		}
	}, _lifetime);
	list->session().data().viewRepaintRequest(
	) | rpl::filter([this](Data::RequestViewRepaint request) {
		return BlurEffectsEnabled(_section)
			&& (request.view->delegate().get() == _list);
	}) | rpl::on_next([this](Data::RequestViewRepaint request) {
		const auto itemTop = _list->itemTop(request.view);
		const auto dirty = request.rect.isNull()
			? QRect(0, itemTop, _list->width(), request.view->height())
			: request.rect.translated(0, itemTop);
		for (auto &cache : _cache) {
			cache.markDirty(dirty);
		}
		const auto padding = 2 * st::topBarBlurRadius;
		const auto bottom = _scroll->y() + _scroll->height();
		const auto local = dirty.translated(
			_scroll->x(),
			_scroll->y() - _scroll->scrollTop());
		if (local.intersects(QRect(
				0, 0, _section->width(), _scroll->y() + padding))
			|| local.intersects(QRect(
				0, bottom - padding, _section->width(),
				_section->height() - bottom + padding))) {
			invalidate(false);
		}
	}, _lifetime);
}

float ListBarBlur::bottomStrength() const {
	const auto distance = std::max(0, _scroll->scrollTopMax() - _scroll->scrollTop());
	const auto progress = std::clamp(
		distance / float64(std::max(st::topBarHeight, 1)), 0., 1.);
	return float(progress * progress * (3. - 2. * progress));
}

BlurBackdrop ListBarBlur::render(QRect area, float strength) {
	if (!_list || _scroll->isHidden() || area.isEmpty()) {
		return {};
	}
	const auto origin = QPoint(
		_scroll->x(),
		_scroll->y() - _scroll->scrollTop());
	const auto index = (area.width() != _section->width()) ? 2
		: (area.center().y() < _section->height() / 2) ? 0
		: 1;
	return _cache[index].render(
		_section,
		area,
		origin,
		strength,
		_list->delegate()->listChatTheme(),
		[&](Painter &p, QRect clip) {
#ifdef Q_OS_WIN
			const auto scope = Platform::WallpaperPaintScope(
				_list, true, p.worldTransform());
#endif
			_list->paintBackdrop(p, clip);
		}, _list->messageReveal().animating());
}

void ListBarBlur::paintBottom(Painter &p, QRect area, style::color color) {
	p.fillRect(area, color);
	if (_section && BlurEffectsEnabled(_section)) {
		const auto strength = bottomStrength();
		if (strength > 0.f) {
			PaintBlurBackdrop(
				p,
				area,
				render(area, strength),
				color->c,
				-1.f,
				strength);
		}
	}
}

void ListBarBlur::invalidate(bool contentChanged) {
	if (contentChanged) {
		for (auto &cache : _cache) {
			cache.invalidate();
		}
	}
	_header = {};
	if (_section && BlurEffectsEnabled(_section)) {
		_invalidatePanels(contentChanged);
	}
}

TopBars::TopBars(
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::RpWidget*> section,
	Fn<BlurBackdrop(QRect)> backdrop)
: RpWidget(parent)
, _background(this) {
	_background.hide();
	if (!backdrop) {
		return;
	}
	_background.setAttribute(Qt::WA_TransparentForMouseEvents);
	_background.setFocusPolicy(Qt::NoFocus);
	_background.paintRequest() | rpl::on_next([this](QRect clip) {
		Painter(&_background).fillRect(clip, st::historyPinnedBg);
	}, lifetime());
	_blur = std::make_unique<BlurBackground>(
		&_background,
		[this, section, backdrop = std::move(backdrop)] {
			return backdrop(QRect(
				_background.mapTo(section, QPoint()),
				_background.size()));
		},
		[] { return st::historyPinnedBg->c; });
	geometryValue() | rpl::on_next([this](QRect geometry) {
		_background.resize(
			geometry.width(),
			std::max(0, geometry.height() - st::lineWidth));
		invalidateBlurBackdrop();
	}, lifetime());
	if (parent != section) {
		parent->positionValue() | rpl::on_next([this] {
			invalidateBlurBackdrop();
		}, lifetime());
	}
	rpl::merge(
		rpl::single(rpl::empty_value()),
		base::options::lookup<bool>(kOptionBlurEffects).changes(),
		style::PaletteChanged()
#ifdef Q_OS_WIN
		, Platform::WallpaperBackdropChanges()
#endif // Q_OS_WIN
	) | rpl::on_next([this] {
		const auto enabled = BarBackdropEnabled(this);
		_background.setVisible(enabled);
		_background.lower();
		invalidateBlurBackdrop();
		update();
	}, lifetime());
}

void TopBars::SetupBackground(
		not_null<Ui::RpWidget*> wrap,
		style::color color) {
	const auto bars = dynamic_cast<TopBars*>(wrap->parentWidget());
	wrap->paintRequest() | rpl::on_next([=](QRect clip) {
		if (!bars || bars->_background.isHidden()) {
			Painter(wrap).fillRect(clip, color);
		}
	}, wrap->lifetime());
}

void TopBars::invalidateBlurBackdrop() {
	if (_blur && !_background.isHidden()) {
		_blur->invalidate();
	}
}

} // namespace HistoryView
