#include "Dx11library/Font.hpp"

#include "Dx11Internal.hpp"

#include <cmath>
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <float.h>
#include <wchar.h>

namespace library {

namespace {

D2D1_COLOR_F ToD2DColor(const Color &color, float opacity)
{
    return D2D1::ColorF(color.r, color.g, color.b, detail::ClampUnit(color.a * opacity));
}

} // namespace

FontRenderer::FontRenderer()
    : factory_(0), device_(0), context_(0), textBitmap_(0), solidBrush_(0), writeFactory_(0),
      targetWidth_(0), targetHeight_(0), drawing_(false)
{
}

FontRenderer::~FontRenderer() { Shutdown(); }

bool FontRenderer::Initialize(const App &app)
{
    Shutdown();
    if (!app.Device()) return false;

    HRESULT result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&factory_));
    IDXGIDevice *dxgiDevice = 0;
    if (SUCCEEDED(result)) result = app.Device()->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
    if (SUCCEEDED(result)) result = factory_->CreateDevice(dxgiDevice, &device_);
    if (SUCCEEDED(result)) result = device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_);
    if (SUCCEEDED(result)) {
        context_->SetDpi(96.0f, 96.0f);
        result = context_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &solidBrush_);
    }
    if (SUCCEEDED(result)) {
        result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5),
                                     reinterpret_cast<IUnknown **>(&writeFactory_));
    }
    detail::SafeRelease(dxgiDevice);
    if (FAILED(result)) Shutdown();
    return SUCCEEDED(result);
}

void FontRenderer::Shutdown()
{
    if (context_) {
        if (drawing_) context_->EndDraw();
        context_->SetTarget(0);
    }
    drawing_ = false;
    detail::SafeRelease(solidBrush_);
    detail::SafeRelease(textBitmap_);
    detail::SafeRelease(writeFactory_);
    detail::SafeRelease(context_);
    detail::SafeRelease(device_);
    detail::SafeRelease(factory_);
    targetWidth_ = targetHeight_ = 0;
}

bool FontRenderer::CreateTextBitmap(const App &app)
{
    if (!context_ || !app.Width() || !app.Height()) return false;
    detail::SafeRelease(textBitmap_);
    targetWidth_ = 0;
    targetHeight_ = 0;

    const D2D1_BITMAP_PROPERTIES1 textProperties = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_R8G8B8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    const HRESULT result = context_->CreateBitmap(
        D2D1::SizeU(app.Width(), app.Height()), 0, 0, &textProperties, &textBitmap_);
    if (FAILED(result)) return false;

    targetWidth_ = app.Width();
    targetHeight_ = app.Height();
    return true;
}

bool FontRenderer::Begin(const App &app)
{
    if (!context_ || drawing_ || !app.Context() || !app.SwapChain() ||
        !app.Width() || !app.Height()) {
        return false;
    }
    if (!textBitmap_ || targetWidth_ != app.Width() || targetHeight_ != app.Height()) {
        if (!CreateTextBitmap(app)) return false;
    }
    context_->SetDpi(96.0f, 96.0f);
    context_->SetTarget(textBitmap_);
    context_->SetTransform(D2D1::Matrix3x2F::Identity());
    context_->SetTextAntialiasMode(app.Antialias()
        ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE
        : D2D1_TEXT_ANTIALIAS_MODE_ALIASED);
    context_->BeginDraw();
    context_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    drawing_ = true;
    return true;
}

bool FontRenderer::End(const App &app)
{
    if (!context_ || !drawing_) return false;
    HRESULT result = context_->EndDraw();
    context_->SetTarget(0);

    if (SUCCEEDED(result)) {
        if (!const_cast<App &>(app).ResolveMultisample()) result = E_FAIL;
    }
    if (SUCCEEDED(result) && app.SwapChain()) {
        IDXGISurface *surface = 0;
        ID2D1Bitmap1 *backBufferTarget = 0;
        result = app.SwapChain()->GetBuffer(0, IID_PPV_ARGS(&surface));
        if (SUCCEEDED(result) && surface) {
            const D2D1_BITMAP_PROPERTIES1 properties = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                D2D1::PixelFormat(DXGI_FORMAT_R8G8B8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f);
            result = context_->CreateBitmapFromDxgiSurface(surface, &properties, &backBufferTarget);
        }
        detail::SafeRelease(surface);

        if (SUCCEEDED(result) && backBufferTarget) {
            context_->SetDpi(96.0f, 96.0f);
            context_->SetTarget(backBufferTarget);
            context_->SetTransform(D2D1::Matrix3x2F::Identity());
            context_->BeginDraw();
            const D2D1_RECT_F viewport = D2D1::RectF(
                app.ViewportOffsetX(), app.ViewportOffsetY(),
                app.ViewportOffsetX() + static_cast<float>(targetWidth_) * app.ViewportScale(),
                app.ViewportOffsetY() + static_cast<float>(targetHeight_) * app.ViewportScale());
            context_->DrawBitmap(textBitmap_, &viewport, 1.0f,
                                 D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            result = context_->EndDraw();
            context_->SetTarget(0);
        }
        detail::SafeRelease(backBufferTarget);
    }

    if (result == D2DERR_RECREATE_TARGET) {
        detail::SafeRelease(textBitmap_);
        targetWidth_ = targetHeight_ = 0;
    }

    drawing_ = false;
    const_cast<App &>(app).RestoreRenderTarget();
    return SUCCEEDED(result);
}

Font::Font()
    : writeFactory_(0), collection_(0), format_(0), color_(1.0f, 1.0f, 1.0f, 1.0f),
      gradientTop_(1.0f, 1.0f, 1.0f, 1.0f), gradientBottom_(1.0f, 1.0f, 1.0f, 1.0f),
      opacity_(1.0f), gradient_(false)
{
}

Font::~Font() { Release(); }

bool Font::LoadSystem(FontRenderer &renderer, const wchar_t *familyName, float size)
{
    Release();
    if (!renderer.WriteFactory() || !familyName || !std::isfinite(size) || size <= 0.0f) return false;
    writeFactory_ = renderer.WriteFactory();
    writeFactory_->AddRef();
    if (!CreateTextFormat(familyName, size)) {
        Release();
        return false;
    }
    return true;
}

bool Font::LoadFile(FontRenderer &renderer, const wchar_t *path, const wchar_t *familyName, float size)
{
    Release();
    if (!renderer.WriteFactory() || !path || !familyName || !std::isfinite(size) || size <= 0.0f) return false;

    IDWriteFontFile *fontFile = 0;
    IDWriteFontSetBuilder1 *builder = 0;
    IDWriteFontSet *fontSet = 0;
    HRESULT result = renderer.WriteFactory()->CreateFontFileReference(path, 0, &fontFile);
    if (SUCCEEDED(result)) result = renderer.WriteFactory()->CreateFontSetBuilder(&builder);
    if (SUCCEEDED(result)) result = builder->AddFontFile(fontFile);
    if (SUCCEEDED(result)) result = builder->CreateFontSet(&fontSet);
    if (SUCCEEDED(result)) result = renderer.WriteFactory()->CreateFontCollectionFromFontSet(fontSet, &collection_);
    detail::SafeRelease(fontSet);
    detail::SafeRelease(builder);
    detail::SafeRelease(fontFile);
    if (FAILED(result)) {
        Release();
        return false;
    }

    writeFactory_ = renderer.WriteFactory();
    writeFactory_->AddRef();
    if (!CreateTextFormat(familyName, size)) {
        Release();
        return false;
    }
    return true;
}

void Font::Release()
{
    detail::SafeRelease(format_);
    detail::SafeRelease(collection_);
    detail::SafeRelease(writeFactory_);
    familyName_.clear();
    gradient_ = false;
}

bool Font::CreateTextFormat(const wchar_t *familyName, float size)
{
    if (!writeFactory_ || !familyName || !std::isfinite(size) || size <= 0.0f) return false;
    IDWriteTextFormat *format = 0;
    const HRESULT result = writeFactory_->CreateTextFormat(
        familyName, collection_, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, size, L"", &format);
    if (FAILED(result)) return false;
    detail::SafeRelease(format_);
    format_ = format;
    familyName_ = familyName;
    return true;
}

bool Font::SetSize(float size)
{
    return !familyName_.empty() && CreateTextFormat(familyName_.c_str(), size);
}

void Font::SetOpacity(float opacity) { opacity_ = detail::ClampUnit(opacity); }

void Font::SetGradient(const Color &top, const Color &bottom)
{
    gradientTop_ = top;
    gradientBottom_ = bottom;
    gradient_ = true;
}

TextSize Font::Measure(const wchar_t *text) const
{
    if (!writeFactory_ || !format_ || !text) return TextSize();
    IDWriteTextLayout *layout = 0;
    HRESULT result = writeFactory_->CreateTextLayout(text, static_cast<UINT32>(wcslen(text)), format_,
                                                     FLT_MAX, FLT_MAX, &layout);
    DWRITE_TEXT_METRICS metrics = {};
    if (SUCCEEDED(result)) result = layout->GetMetrics(&metrics);
    detail::SafeRelease(layout);
    if (FAILED(result)) return TextSize();
    return TextSize(metrics.widthIncludingTrailingWhitespace, metrics.height);
}

bool Font::Draw(FontRenderer &renderer, const wchar_t *text, const RectF &destination) const
{
    ID2D1DeviceContext *context = renderer.Context();
    if (!renderer.IsDrawing() || !context || !format_ || !text) return false;
    const D2D1_RECT_F rectangle = D2D1::RectF(destination.left, destination.top, destination.right, destination.bottom);

    if (gradient_) {
        const D2D1_GRADIENT_STOP stops[] = {
            { 0.0f, ToD2DColor(gradientTop_, opacity_) },
            { 1.0f, ToD2DColor(gradientBottom_, opacity_) }
        };
        ID2D1GradientStopCollection *stopsCollection = 0;
        ID2D1LinearGradientBrush *gradientBrush = 0;
        HRESULT result = context->CreateGradientStopCollection(stops, ARRAYSIZE(stops), &stopsCollection);
        if (SUCCEEDED(result)) {
            result = context->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(
                    D2D1::Point2F(destination.left, destination.top),
                    D2D1::Point2F(destination.left, destination.bottom)),
                stopsCollection, &gradientBrush);
        }
        detail::SafeRelease(stopsCollection);
        if (FAILED(result) || !gradientBrush) return false;
        context->DrawText(text, static_cast<UINT32>(wcslen(text)), format_, rectangle, gradientBrush);
        detail::SafeRelease(gradientBrush);
        return true;
    }

    const D2D1_COLOR_F brushColor = ToD2DColor(color_, opacity_);
    ID2D1SolidColorBrush *reusableBrush = renderer.SolidBrush();
    if (reusableBrush) {
        reusableBrush->SetColor(brushColor);
        context->DrawText(text, static_cast<UINT32>(wcslen(text)), format_, rectangle, reusableBrush);
        return true;
    }

    ID2D1SolidColorBrush *tempBrush = 0;
    if (FAILED(context->CreateSolidColorBrush(brushColor, &tempBrush)) || !tempBrush) return false;
    context->DrawText(text, static_cast<UINT32>(wcslen(text)), format_, rectangle, tempBrush);
    detail::SafeRelease(tempBrush);
    return true;
}

} // namespace library
