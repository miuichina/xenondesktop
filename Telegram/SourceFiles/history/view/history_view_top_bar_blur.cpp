#include "history/view/history_view_top_bar_blur.h"
#include "history/view/history_view_blur_kernel.h"
#include "history/view/history_view_top_bar_widget.h"

#include "base/options.h"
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

#ifdef Q_OS_WIN
#include "platform/win/main_window_win.h"
#endif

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
}

bool BlurBackdropCache::intersects(QRect area) const {
	return !_image.isNull() && _area.intersects(area);
}

BlurBackdrop BlurBackdropCache::render(
		not_null<QWidget*> widget,
		QRect area,
		QPoint origin,
		float strength,
		not_null<Ui::ChatTheme*> theme,
		Fn<void(Painter&, QRect)> content) {
	const auto padding = st::topBarBlurRadius;
	const auto clip = area.adjusted(0, -padding, 0, padding);
	const auto ratio = widget->devicePixelRatioF();
	const auto scale = ratio / BlurTextureDownscale();
	const auto size = QSize(
		std::max(int(std::ceil(clip.width() * scale)), 1),
		std::max(int(std::ceil(clip.height() * scale)), 1));
	const auto local = clip.translated(-origin);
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
	auto radius = 0;
	if (!fixed && fill && strength == 1.f) {
		radius = std::max(1, int(base::SafeRound(
			BlurRadius(size.height(), area.height()))));
		auto slice = blurredSlice(local, scale, radius, ratio);
		if (!slice.isNull()) {
			if (fill->alpha()) {
				QPainter p(&slice);
				p.setCompositionMode(QPainter::CompositionMode_DestinationOver);
				p.fillRect(slice.rect(), *fill);
			}
			return { std::move(slice), true };
		}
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
	if (wallpaper) {
		Window::SectionWidget::PaintBackground(p, theme, widget->size(), clip, true);
	} else {
		p.fillRect(clip, st::windowBg);
	}
	p.translate(origin);
	p.setClipRect(local);
	if (fixed) {
		content(p, local);
	} else {
		paint(p, local, scale, std::move(content), radius, ratio);
	}
	p.end();
	return image;
}

QImage BlurBackdropCache::blurredSlice(
		QRect area,
		float64 scale,
		int radius,
		float64 ratio) const {
	if (!_blurred || _blurred->isNull() || _scale != scale || _ratio != ratio
		|| _radius != radius || _area.width() != area.width()
		|| !_area.contains(RequiredBlurArea(area, scale, radius))) {
		return {};
	}
	return _blurred->copy(QRect(
		(area.topLeft() - _area.topLeft()) * ratio,
		area.size() * ratio));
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
	auto image = _image;
	auto bounds = _area;
	const auto required = RequiredBlurArea(area, scale, radius);
	if (image.isNull() || _scale != scale
		|| bounds.width() != area.width() || !bounds.contains(required)) {
		const auto revision = _revision;
		bounds = required.adjusted(0, -area.height(), 0, area.height());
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
		_blurred = std::make_shared<QImage>();
		const auto weak = std::weak_ptr(_blurred);
		crl::async([weak, image, radius, size]() mutable {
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
			crl::on_main([weak, result = std::move(result)]() mutable {
				if (const auto slot = weak.lock()) {
					*slot = std::move(result);
				}
			});
		});
	}
	p.save();
	p.setClipRect(area, Qt::IntersectClip);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(QRectF(bounds.topLeft(), QSizeF(image.size()) / scale), image);
	p.restore();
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
		QImage backdrop,
		QColor tint,
		float tintOpacity,
		float strength,
		BlurRasterCache *cache) {
	if (backdrop.isNull() || area.isEmpty()) {
		return;
	}
	const auto padding = st::topBarBlurRadius;
	const auto factor = backdrop.height() / float64(area.height() + 2 * padding);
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
	const auto source = QRectF(
		0, padding * factor, backdrop.width(), area.height() * factor);
	if (!sharp.isNull()) {
		p.drawImage(area, sharp, source);
		const auto opacity = p.opacity();
		p.setOpacity(opacity * radiusPixels);
		p.drawImage(area, backdrop, source);
		p.setOpacity(opacity);
	} else {
		p.drawImage(area, backdrop, source);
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
	_image = QImage();
	_original = QImage();
	_raster = QImage();
	_target->update();
}

void BlurBackground::refresh() {
#ifdef Q_OS_WIN
	if (_strength && !_image.isNull() && !_refreshing) {
		auto image = PrepareBlurImage(_backdrop().image, _target->size());
		if (image != _image) {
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
					that->_image = std::move(image);
					that->_raster = std::move(raster);
				}
				that->_target->update();
			}
		});
	});
}
#endif // Q_OS_WIN

void BlurBackground::paint() {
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
	if (enabled && _image.isNull()) {
		auto backdrop = _backdrop();
		_image = std::move(backdrop.image);
		_preblurred = backdrop.blurred;
#ifdef Q_OS_WIN
		// Keep the full-window overlay in the backing store. A second RHI
		// layer would cover the texture widgets underneath during the fade.
		if (_strength) {
			_image = PrepareBlurImage(_image, _target->size());
		}
#else // Q_OS_WIN
		if (_strength && !_image.isNull()) {
			_original = PrepareBlurImage(_image, _target->size(), true);
			const auto downscale = BlurTextureDownscale();
			_image = _original.scaled(
				QSize(
					std::max(int(std::ceil(_original.width() / downscale)), 1),
					std::max(int(std::ceil(_original.height() / downscale)), 1)),
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
		}
#endif // Q_OS_WIN
	}
	const auto shown = enabled && !_image.isNull();
	const auto rasterOnly = !kUseBlurSurfaces
		|| _preblurred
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
			blurLayer(_image);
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
		if (shown && (_surfaceImageKey != _image.cacheKey()
			|| _surfaceTint != tint || _surfaceOpacity != opacity
			|| _surfaceFade != fade || _surfaceRadiusStrength != radiusStrength)) {
			_surfaceImageKey = _image.cacheKey();
			_surfaceTint = tint;
			_surfaceOpacity = opacity;
			_surfaceFade = fade;
			_surfaceRadiusStrength = radiusStrength;
			_surface->rpWidget()->update();
		}
	} else if (shown && _preblurred) {
		Painter p(_target);
		PaintBlurBackdrop(p, _target->rect(), _image, _tint(), _tintOpacity, 0.f);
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
				_image,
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
			_image,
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

} // namespace HistoryView
