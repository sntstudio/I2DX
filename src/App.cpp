#include "Dx11library/App.hpp"

#include "Dx11Internal.hpp"

#include <d3d11_1.h>
#include <cmath>
#include <string.h>
#include <vector>

namespace library {

namespace {

const wchar_t kWindowClass[] = L"Dx11libraryLibraryWindow";

class ScopedBoolFlag
{
public:
    explicit ScopedBoolFlag(bool &flag) : flag_(flag), previous_(flag)
    {
        flag_ = true;
    }
    ~ScopedBoolFlag()
    {
        flag_ = previous_;
    }

private:
    bool &flag_;
    bool previous_;

    ScopedBoolFlag(const ScopedBoolFlag &);
    ScopedBoolFlag &operator=(const ScopedBoolFlag &);
};

void EnableDpiAwareness()
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef BOOL(WINAPI *SetProcessDpiAwarenessContextFn)(HANDLE);
        SetProcessDpiAwarenessContextFn setContext = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setContext) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
            const HANDLE perMonitorV2 = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4));
            if (setContext(perMonitorV2)) return;
        }
        typedef BOOL(WINAPI *SetProcessDPIAwareFn)(void);
        SetProcessDPIAwareFn setAware = reinterpret_cast<SetProcessDPIAwareFn>(
            GetProcAddress(user32, "SetProcessDPIAware"));
        if (setAware) setAware();
    }
}

UINT QueryWindowDpi(HWND window)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && window) {
        typedef UINT(WINAPI *GetDpiForWindowFn)(HWND);
        GetDpiForWindowFn getForWindow = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(user32, "GetDpiForWindow"));
        if (getForWindow) {
            const UINT dpi = getForWindow(window);
            if (dpi != 0) return dpi;
        }
    }

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        typedef HRESULT(WINAPI *GetDpiForMonitorFn)(HMONITOR, int, UINT *, UINT *);
        GetDpiForMonitorFn getForMonitor = reinterpret_cast<GetDpiForMonitorFn>(
            GetProcAddress(shcore, "GetDpiForMonitor"));
        if (getForMonitor) {
            UINT dpiX = 96;
            UINT dpiY = 96;
            HMONITOR monitor = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
            if (SUCCEEDED(getForMonitor(monitor, 0, &dpiX, &dpiY)) && dpiX != 0) {
                FreeLibrary(shcore);
                return dpiX;
            }
        }
        FreeLibrary(shcore);
    }

    if (user32) {
        typedef UINT(WINAPI *GetDpiForSystemFn)(void);
        GetDpiForSystemFn getForSystem = reinterpret_cast<GetDpiForSystemFn>(
            GetProcAddress(user32, "GetDpiForSystem"));
        if (getForSystem) {
            const UINT dpi = getForSystem();
            if (dpi != 0) return dpi;
        }
    }

    return 96;
}

void AdjustWindowRectForWindow(RECT *rect, DWORD style, HWND window)
{
    if (!rect) return;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef BOOL(WINAPI *AdjustWindowRectExForDpiFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
        AdjustWindowRectExForDpiFn adjustForDpi = reinterpret_cast<AdjustWindowRectExForDpiFn>(
            GetProcAddress(user32, "AdjustWindowRectExForDpi"));
        if (adjustForDpi) {
            const UINT dpi = QueryWindowDpi(window);
            if (adjustForDpi(rect, style, FALSE, 0, dpi)) return;
        }
    }
    AdjustWindowRect(rect, style, FALSE);
}

bool IsBetterDisplayMode(const DXGI_MODE_DESC &candidate,
                         const DXGI_MODE_DESC &currentBest,
                         bool aspectFitOutput,
                         UINT desktopRefreshRate)
{
    const bool candidateProgressive =
        candidate.ScanlineOrdering == DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED ||
        candidate.ScanlineOrdering == DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    const bool bestProgressive =
        currentBest.ScanlineOrdering == DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED ||
        currentBest.ScanlineOrdering == DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;
    if (candidateProgressive != bestProgressive) return candidateProgressive;

    const double candidateHz = candidate.RefreshRate.Denominator
        ? static_cast<double>(candidate.RefreshRate.Numerator) /
          static_cast<double>(candidate.RefreshRate.Denominator)
        : 0.0;
    const double bestHz = currentBest.RefreshRate.Denominator
        ? static_cast<double>(currentBest.RefreshRate.Numerator) /
          static_cast<double>(currentBest.RefreshRate.Denominator)
        : 0.0;

    if (aspectFitOutput && desktopRefreshRate > 0) {
        const double targetHz = static_cast<double>(desktopRefreshRate);
        const double candidateDiff = fabs(candidateHz - targetHz);
        const double bestDiff = fabs(bestHz - targetHz);
        const bool candidateMatchesDesktop = candidateDiff <= 1.5;
        const bool bestMatchesDesktop = bestDiff <= 1.5;
        if (candidateMatchesDesktop != bestMatchesDesktop) return candidateMatchesDesktop;
        if (fabs(candidateDiff - bestDiff) > 0.05) return candidateDiff < bestDiff;
    } else if (fabs(candidateHz - bestHz) > 0.05) {
        return candidateHz > bestHz;
    }

    if (!aspectFitOutput) {
        const bool candidateStretched = candidate.Scaling == DXGI_MODE_SCALING_STRETCHED;
        const bool bestStretched = currentBest.Scaling == DXGI_MODE_SCALING_STRETCHED;
        if (candidateStretched != bestStretched) return candidateStretched;
    } else {
        const bool candidateUnspecified = candidate.Scaling == DXGI_MODE_SCALING_UNSPECIFIED;
        const bool bestUnspecified = currentBest.Scaling == DXGI_MODE_SCALING_UNSPECIFIED;
        if (candidateUnspecified != bestUnspecified) return candidateUnspecified;
    }

    return false;
}

} // namespace

App::App()
    : instance_(0), window_(0), device_(0), context_(0), swapChain_(0), renderTargetView_(0),
      multisampleTexture_(0), multisampleRenderTargetView_(0),
      depthStencilTexture_(0), depthStencilView_(0),
      rasterizerState_(0), multisampleRasterizerState_(0),
      sampleCount_(1), multisampleResolved_(false),
      width_(0), height_(0), bufferWidth_(0), bufferHeight_(0), viewportScale_(1.0f),
      swapChainFlags_(0), desktopRefreshRate_(0),
      frameLimiterTimer_(0), frameCounterStarted_(false), comInitialized_(false),
      clearViewSupported_(false), resizing_(false), destroyingWindow_(false),
      exclusiveFullscreenActive_(false), exclusiveAspectFitOutput_(false),
      needsFullscreenRestore_(false), active_(true), closing_(false)
{
    memset(&viewport_, 0, sizeof(viewport_));
    QueryPerformanceFrequency(&frameCounterFrequency_);
    lastFrameCounter_.QuadPart = 0;
}

App::~App()
{
    Shutdown();
    if (frameLimiterTimer_) {
        CloseHandle(frameLimiterTimer_);
        frameLimiterTimer_ = 0;
    }
}

bool App::Initialize(HINSTANCE instance, const AppOptions &options)
{
    Shutdown();
    if (!instance || !options.width || !options.height || !options.title) return false;
    if (options.fullscreenMode != FullscreenMode::Borderless &&
        options.fullscreenMode != FullscreenMode::Exclusive) return false;

    EnableDpiAwareness();

    instance_ = instance;
    options_ = options;
    width_ = options.width;
    height_ = options.height;
    bufferWidth_ = width_;
    bufferHeight_ = height_;
    swapChainFlags_ = (!options_.windowed && options_.fullscreenMode == FullscreenMode::Exclusive)
                          ? DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH
                          : 0;
    desktopRefreshRate_ = 0;
    clearViewSupported_ = false;
    resizing_ = false;
    destroyingWindow_ = false;
    exclusiveFullscreenActive_ = false;
    exclusiveAspectFitOutput_ = false;
    needsFullscreenRestore_ = false;
    frameCounterStarted_ = false;
    active_ = true;
    closing_ = false;

    const HRESULT comResult = CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    comInitialized_ = SUCCEEDED(comResult);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        Shutdown();
        return false;
    }

    WNDCLASSW windowClass;
    memset(&windowClass, 0, sizeof(windowClass));
    windowClass.hInstance = instance_;
    windowClass.hCursor = LoadCursor(0, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = kWindowClass;
    if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        Shutdown();
        return false;
    }

    const DWORD style = options_.windowed ? (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX) : WS_POPUP;
    RECT rect = { 0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_) };
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (options_.windowed) {
        AdjustWindowRectForWindow(&rect, style, 0);
    } else {
        MONITORINFOEXW monitor = {};
        monitor.cbSize = sizeof(monitor);
        HMONITOR display = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(display, &monitor);
        rect = monitor.rcMonitor;
        x = rect.left;
        y = rect.top;
        DEVMODEW currentMode = {};
        currentMode.dmSize = sizeof(currentMode);
        if (EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &currentMode) &&
            currentMode.dmPelsWidth && currentMode.dmPelsHeight) {
            desktopRefreshRate_ = currentMode.dmDisplayFrequency;
            if (options_.fullscreenMode == FullscreenMode::Borderless) {
                bufferWidth_ = currentMode.dmPelsWidth;
                bufferHeight_ = currentMode.dmPelsHeight;
            } else if (static_cast<unsigned long long>(options_.width) * currentMode.dmPelsHeight !=
                       static_cast<unsigned long long>(options_.height) * currentMode.dmPelsWidth) {
                // If the ratios differ, render to the monitor-sized buffer and
                // fit the logical viewport with bars instead of stretching it.
                exclusiveAspectFitOutput_ = true;
                bufferWidth_ = currentMode.dmPelsWidth;
                bufferHeight_ = currentMode.dmPelsHeight;
            }
        } else {
            bufferWidth_ = static_cast<unsigned int>(rect.right - rect.left);
            bufferHeight_ = static_cast<unsigned int>(rect.bottom - rect.top);
            if (options_.fullscreenMode == FullscreenMode::Exclusive &&
                static_cast<unsigned long long>(options_.width) * bufferHeight_ !=
                static_cast<unsigned long long>(options_.height) * bufferWidth_)
                exclusiveAspectFitOutput_ = true;
        }
    }
    window_ = CreateWindowExW(0, kWindowClass, options_.title, style, x, y,
                              rect.right - rect.left, rect.bottom - rect.top, 0, 0, instance_, this);
    if (!window_) {
        Shutdown();
        return false;
    }
    if (options_.windowed) {
        // Re-adjust in case the window landed on a monitor with a different DPI
        // than the primary monitor, then sync buffer size to actual client pixels.
        RECT clientRect = {};
        if (GetClientRect(window_, &clientRect)) {
            const UINT actualW = static_cast<UINT>(clientRect.right - clientRect.left);
            const UINT actualH = static_cast<UINT>(clientRect.bottom - clientRect.top);
            if (actualW > 0 && actualH > 0) {
                bufferWidth_ = actualW;
                bufferHeight_ = actualH;
            }
        }
    }
    // DXGI requires a visible window before it can take exclusive ownership
    // of the output. Borderless and windowed windows retain the old flow.
    if (!options_.windowed && options_.fullscreenMode == FullscreenMode::Exclusive) {
        ShowWindow(window_, SW_SHOW);
        UpdateWindow(window_);
    }
    if (!CreateDeviceResources()) {
        Shutdown();
        return false;
    }
    if (options_.windowed || options_.fullscreenMode == FullscreenMode::Borderless) {
        ShowWindow(window_, SW_SHOW);
        UpdateWindow(window_);
    }
    return true;
}

void App::Shutdown()
{
    if (context_) {
        context_->ClearState();
        context_->Flush();
    }
    ReleaseMultisampleTarget();
    ReleaseDepthStencilTarget();
    detail::SafeRelease(multisampleRasterizerState_);
    detail::SafeRelease(rasterizerState_);
    ReleaseBackBufferView();
    if (swapChain_) {
        BOOL isFullscreen = FALSE;
        if (SUCCEEDED(swapChain_->GetFullscreenState(&isFullscreen, 0)) && isFullscreen) {
            swapChain_->SetFullscreenState(FALSE, 0);
        }
        exclusiveFullscreenActive_ = false;
    }
    detail::SafeRelease(swapChain_);
    detail::SafeRelease(context_);
    detail::SafeRelease(device_);
    if (window_) {
        destroyingWindow_ = true;
        DestroyWindow(window_);
        destroyingWindow_ = false;
        window_ = 0;
    }
    if (comInitialized_) {
        CoUninitialize();
        comInitialized_ = false;
    }
    memset(&viewport_, 0, sizeof(viewport_));
    instance_ = 0;
    width_ = height_ = 0;
    bufferWidth_ = bufferHeight_ = 0;
    viewportScale_ = 1.0f;
    sampleCount_ = 1;
    multisampleResolved_ = false;
    swapChainFlags_ = 0;
    desktopRefreshRate_ = 0;
    clearViewSupported_ = false;
    resizing_ = false;
    exclusiveFullscreenActive_ = false;
    exclusiveAspectFitOutput_ = false;
    needsFullscreenRestore_ = false;
    frameCounterStarted_ = false;
    active_ = true;
    closing_ = false;
}

bool App::CreateDeviceResources()
{
    DXGI_SWAP_CHAIN_DESC swapDescription;
    memset(&swapDescription, 0, sizeof(swapDescription));
    swapDescription.BufferCount = 2;
    swapDescription.BufferDesc.Width = bufferWidth_;
    swapDescription.BufferDesc.Height = bufferHeight_;
    swapDescription.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swapDescription.BufferDesc.RefreshRate.Numerator = 0;
    swapDescription.BufferDesc.RefreshRate.Denominator = 0;
    swapDescription.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapDescription.OutputWindow = window_;
    swapDescription.SampleDesc.Count = 1;
    swapDescription.Windowed = TRUE;
    swapDescription.Flags = swapChainFlags_;

    const D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    const D3D_DRIVER_TYPE drivers[] = {
        D3D_DRIVER_TYPE_HARDWARE,
        D3D_DRIVER_TYPE_WARP
    };
    const DXGI_SWAP_EFFECT swapEffects[] = {
        DXGI_SWAP_EFFECT_FLIP_DISCARD,
        DXGI_SWAP_EFFECT_DISCARD
    };

    D3D_FEATURE_LEVEL createdLevel = D3D_FEATURE_LEVEL_11_0;
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT result = E_FAIL;

    for (size_t d = 0; d < ARRAYSIZE(drivers) && FAILED(result); ++d) {
        for (size_t s = 0; s < ARRAYSIZE(swapEffects) && FAILED(result); ++s) {
            swapDescription.SwapEffect = swapEffects[s];
            result = D3D11CreateDeviceAndSwapChain(
                0, drivers[d], 0, flags,
                featureLevels, ARRAYSIZE(featureLevels), D3D11_SDK_VERSION,
                &swapDescription, &swapChain_, &device_, &createdLevel, &context_);
        }
    }
    if (FAILED(result)) return false;

    IDXGIFactory *factory = 0;
    if (SUCCEEDED(swapChain_->GetParent(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))) && factory) {
        factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER);
        detail::SafeRelease(factory);
    }

    D3D11_FEATURE_DATA_D3D11_OPTIONS d3d11Options = {};
    clearViewSupported_ = SUCCEEDED(device_->CheckFeatureSupport(
                              D3D11_FEATURE_D3D11_OPTIONS, &d3d11Options, sizeof(d3d11Options))) &&
                          d3d11Options.ClearView != FALSE;

    if (!CreateRasterizerStates()) return false;

    if (!options_.windowed && options_.fullscreenMode == FullscreenMode::Exclusive &&
        !EnterExclusiveFullscreen()) return false;

    if (!CreateBackBufferView()) return false;

    sampleCount_ = 1;
    if (options_.antialias) {
        const unsigned int candidateSamples[] = { 4, 2 };
        for (size_t i = 0; i < ARRAYSIZE(candidateSamples); ++i) {
            UINT quality = 0;
            if (SUCCEEDED(device_->CheckMultisampleQualityLevels(
                    DXGI_FORMAT_R8G8B8A8_UNORM, candidateSamples[i], &quality)) &&
                quality > 0) {
                sampleCount_ = candidateSamples[i];
                if (CreateMultisampleTarget()) break;
                sampleCount_ = 1;
            }
        }
    }

    if (!CreateDepthStencilTarget()) return false;
    return true;
}

bool App::EnterExclusiveFullscreen()
{
    if (!swapChain_ || !context_) return false;

    ScopedBoolFlag resizeGuard(resizing_);

    ReleaseMultisampleTarget();
    ReleaseDepthStencilTarget();
    context_->OMSetRenderTargets(0, 0, 0);
    ReleaseBackBufferView();

    IDXGIOutput *output = 0;
    if (FAILED(swapChain_->GetContainingOutput(&output)) || !output) return false;

    UINT modeCount = 0;
    HRESULT result = output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &modeCount, 0);
    if (FAILED(result) || !modeCount) {
        detail::SafeRelease(output);
        return false;
    }

    std::vector<DXGI_MODE_DESC> modes(modeCount);
    result = output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &modeCount, modes.data());
    if (FAILED(result)) {
        detail::SafeRelease(output);
        return false;
    }

    DXGI_MODE_DESC requestedMode = {};
    bool foundMode = false;
    const unsigned int fullscreenWidth = exclusiveAspectFitOutput_ ? bufferWidth_ : options_.width;
    const unsigned int fullscreenHeight = exclusiveAspectFitOutput_ ? bufferHeight_ : options_.height;
    for (UINT i = 0; i < modeCount; ++i) {
        if (modes[i].Width != fullscreenWidth || modes[i].Height != fullscreenHeight) continue;
        if (!foundMode || IsBetterDisplayMode(modes[i], requestedMode,
                                              exclusiveAspectFitOutput_, desktopRefreshRate_)) {
            requestedMode = modes[i];
            foundMode = true;
        }
    }
    if (!foundMode) {
        detail::SafeRelease(output);
        return false;
    }

    if (exclusiveAspectFitOutput_) {
        requestedMode.Scaling = DXGI_MODE_SCALING_UNSPECIFIED;
    }

    result = swapChain_->ResizeTarget(&requestedMode);
    if (SUCCEEDED(result)) {
        result = swapChain_->SetFullscreenState(TRUE, output);
    }
    if (SUCCEEDED(result)) {
        exclusiveFullscreenActive_ = true;
        result = swapChain_->ResizeBuffers(0, fullscreenWidth, fullscreenHeight,
                                           DXGI_FORMAT_R8G8B8A8_UNORM, swapChainFlags_);
    }
    detail::SafeRelease(output);

    if (FAILED(result)) {
        if (exclusiveFullscreenActive_) {
            if (SUCCEEDED(swapChain_->SetFullscreenState(FALSE, 0))) {
                exclusiveFullscreenActive_ = false;
            }
        }
        return false;
    }

    bufferWidth_ = fullscreenWidth;
    bufferHeight_ = fullscreenHeight;
    needsFullscreenRestore_ = false;
    return true;
}

void App::RestoreExclusiveFullscreen()
{
    if (!swapChain_ || options_.windowed || options_.fullscreenMode != FullscreenMode::Exclusive) {
        needsFullscreenRestore_ = false;
        return;
    }

    BOOL isFullscreen = FALSE;
    if (SUCCEEDED(swapChain_->GetFullscreenState(&isFullscreen, 0)) && isFullscreen) {
        exclusiveFullscreenActive_ = true;
        needsFullscreenRestore_ = false;
        return;
    }

    if (EnterExclusiveFullscreen()) {
        if (!CreateBackBufferView()) return;
        if (sampleCount_ > 1 && !CreateMultisampleTarget()) sampleCount_ = 1;
        CreateDepthStencilTarget();
    }
}

bool App::CreateRasterizerStates()
{
    if (!rasterizerState_) {
        D3D11_RASTERIZER_DESC rasterizer = {};
        rasterizer.FillMode = D3D11_FILL_SOLID;
        rasterizer.CullMode = D3D11_CULL_NONE;
        rasterizer.DepthClipEnable = TRUE;
        rasterizer.MultisampleEnable = FALSE;
        if (FAILED(device_->CreateRasterizerState(&rasterizer, &rasterizerState_))) return false;
    }
    if (!multisampleRasterizerState_) {
        D3D11_RASTERIZER_DESC rasterizer = {};
        rasterizer.FillMode = D3D11_FILL_SOLID;
        rasterizer.CullMode = D3D11_CULL_NONE;
        rasterizer.DepthClipEnable = TRUE;
        rasterizer.MultisampleEnable = TRUE;
        if (FAILED(device_->CreateRasterizerState(&rasterizer, &multisampleRasterizerState_))) return false;
    }
    return true;
}

bool App::CreateMultisampleTarget()
{
    if (!device_ || sampleCount_ <= 1 || !bufferWidth_ || !bufferHeight_) return false;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = bufferWidth_;
    desc.Height = bufferHeight_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = sampleCount_;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT result = device_->CreateTexture2D(&desc, 0, &multisampleTexture_);
    if (SUCCEEDED(result)) {
        result = device_->CreateRenderTargetView(multisampleTexture_, 0, &multisampleRenderTargetView_);
    }
    if (FAILED(result)) {
        ReleaseMultisampleTarget();
        return false;
    }
    return true;
}

void App::ReleaseMultisampleTarget()
{
    detail::SafeRelease(multisampleRenderTargetView_);
    detail::SafeRelease(multisampleTexture_);
}

bool App::CreateDepthStencilTarget()
{
    ReleaseDepthStencilTarget();
    if (!device_ || !bufferWidth_ || !bufferHeight_) return false;

    const unsigned int effectiveSamples = multisampleTexture_ ? sampleCount_ : 1;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = bufferWidth_;
    desc.Height = bufferHeight_;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.SampleDesc.Count = effectiveSamples;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    HRESULT result = device_->CreateTexture2D(&desc, 0, &depthStencilTexture_);
    if (SUCCEEDED(result)) {
        result = device_->CreateDepthStencilView(depthStencilTexture_, 0, &depthStencilView_);
    }
    if (FAILED(result)) {
        ReleaseDepthStencilTarget();
        return false;
    }
    return true;
}

void App::ReleaseDepthStencilTarget()
{
    detail::SafeRelease(depthStencilView_);
    detail::SafeRelease(depthStencilTexture_);
}

bool App::ResolveMultisampleTarget()
{
    if (!multisampleTexture_ || sampleCount_ == 1 || multisampleResolved_) return true;
    if (!context_ || !swapChain_) return false;
    context_->OMSetRenderTargets(0, 0, 0);
    ID3D11Texture2D *backBuffer = 0;
    HRESULT result = swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&backBuffer));
    if (SUCCEEDED(result) && backBuffer) {
        context_->ResolveSubresource(backBuffer, 0, multisampleTexture_, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
        multisampleResolved_ = true;
    }
    detail::SafeRelease(backBuffer);
    return SUCCEEDED(result);
}

bool App::ResolveMultisample() { return ResolveMultisampleTarget(); }

void App::RestoreRenderTarget()
{
    if (!context_ || !renderTargetView_) return;

    if (!multisampleResolved_ && multisampleRenderTargetView_) {
        context_->OMSetRenderTargets(1, &multisampleRenderTargetView_, depthStencilView_);
        context_->RSSetState(multisampleRasterizerState_);
    } else {
        ID3D11DepthStencilView *dsv = (sampleCount_ == 1) ? depthStencilView_ : 0;
        context_->OMSetRenderTargets(1, &renderTargetView_, dsv);
        context_->RSSetState(rasterizerState_);
    }
    context_->RSSetViewports(1, &viewport_);
}

bool App::CreateBackBufferView()
{
    if (!swapChain_ || !device_ || !width_ || !height_ || !bufferWidth_ || !bufferHeight_) return false;
    ID3D11Texture2D *backBuffer = 0;
    if (FAILED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&backBuffer)))) return false;
    const HRESULT result = device_->CreateRenderTargetView(backBuffer, 0, &renderTargetView_);
    detail::SafeRelease(backBuffer);
    if (FAILED(result)) return false;

    const float scaleX = static_cast<float>(bufferWidth_) / static_cast<float>(width_);
    const float scaleY = static_cast<float>(bufferHeight_) / static_cast<float>(height_);
    // Keep the logical render area at the requested aspect ratio in every
    // presentation mode. Any unused area is letterboxed by centering it.
    viewportScale_ = scaleX < scaleY ? scaleX : scaleY;
    viewport_.Width = static_cast<float>(width_) * viewportScale_;
    viewport_.Height = static_cast<float>(height_) * viewportScale_;
    viewport_.TopLeftX = (static_cast<float>(bufferWidth_) - viewport_.Width) * 0.5f;
    viewport_.TopLeftY = (static_cast<float>(bufferHeight_) - viewport_.Height) * 0.5f;
    viewport_.MinDepth = 0.0f;
    viewport_.MaxDepth = 1.0f;
    return true;
}

void App::ReleaseBackBufferView() { detail::SafeRelease(renderTargetView_); }

bool App::EnsureRenderTarget()
{
    if (renderTargetView_) return true;
    if (!swapChain_ || !window_ || resizing_) return false;

    RECT clientRect = {};
    if (!GetClientRect(window_, &clientRect)) return false;
    const unsigned int width = static_cast<unsigned int>(clientRect.right - clientRect.left);
    const unsigned int height = static_cast<unsigned int>(clientRect.bottom - clientRect.top);
    if (width == 0 || height == 0) return false;
    return Resize(width, height) && renderTargetView_ != 0;
}

bool App::Resize(unsigned int width, unsigned int height)
{
    if (!swapChain_ || !width || !height || resizing_) return true;
    if (width == bufferWidth_ && height == bufferHeight_ && renderTargetView_) return true;

    ScopedBoolFlag resizeGuard(resizing_);

    bufferWidth_ = width;
    bufferHeight_ = height;
    ReleaseMultisampleTarget();
    ReleaseDepthStencilTarget();
    context_->OMSetRenderTargets(0, 0, 0);
    ReleaseBackBufferView();
    if (FAILED(swapChain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, swapChainFlags_))) return false;
    if (!CreateBackBufferView()) return false;
    if (sampleCount_ > 1 && !CreateMultisampleTarget()) sampleCount_ = 1;
    if (!CreateDepthStencilTarget()) return false;
    return true;
}

bool App::PumpMessages()
{
    MSG message;
    while (PeekMessageW(&message, 0, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) {
            closing_ = true;
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return !closing_;
}

void App::ClearViewport(ID3D11RenderTargetView *target, const float color[4])
{
    const bool letterboxed =
        viewport_.TopLeftX > 0.5f ||
        viewport_.TopLeftY > 0.5f ||
        viewport_.Width < static_cast<float>(bufferWidth_) - 0.5f ||
        viewport_.Height < static_cast<float>(bufferHeight_) - 0.5f;

    if (letterboxed && clearViewSupported_) {
        const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        context_->ClearRenderTargetView(target, black);

        ID3D11DeviceContext1 *context1 = 0;
        if (SUCCEEDED(context_->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                               reinterpret_cast<void **>(&context1))) &&
            context1) {
            const LONG maxW = static_cast<LONG>(bufferWidth_);
            const LONG maxH = static_cast<LONG>(bufferHeight_);
            D3D11_RECT rect;
            rect.left = static_cast<LONG>(floorf(viewport_.TopLeftX + 0.5f));
            rect.top = static_cast<LONG>(floorf(viewport_.TopLeftY + 0.5f));
            rect.right = static_cast<LONG>(floorf(viewport_.TopLeftX + viewport_.Width + 0.5f));
            rect.bottom = static_cast<LONG>(floorf(viewport_.TopLeftY + viewport_.Height + 0.5f));
            if (rect.left < 0) rect.left = 0;
            if (rect.top < 0) rect.top = 0;
            if (rect.right > maxW) rect.right = maxW;
            if (rect.bottom > maxH) rect.bottom = maxH;
            if (rect.right > rect.left && rect.bottom > rect.top) {
                context1->ClearView(target, color, &rect, 1);
            }
            detail::SafeRelease(context1);
            return;
        }
    }

    context_->ClearRenderTargetView(target, color);
}

bool App::BeginFrame(const Color &clearColor)
{
    if (!context_ || !swapChain_ || closing_) return false;
    if (needsFullscreenRestore_ && active_) {
        RestoreExclusiveFullscreen();
    }
    if (!renderTargetView_ && !EnsureRenderTarget()) return false;

    const float color[] = { clearColor.r, clearColor.g, clearColor.b, clearColor.a };
    multisampleResolved_ = false;
    RestoreRenderTarget();
    ID3D11RenderTargetView *target = multisampleRenderTargetView_ ? multisampleRenderTargetView_ : renderTargetView_;
    ClearViewport(target, color);
    if (depthStencilView_) {
        context_->ClearDepthStencilView(depthStencilView_, D3D11_CLEAR_DEPTH, 1.0f, 0);
    }
    return true;
}

bool App::EndFrame()
{
    if (!swapChain_ || !ResolveMultisampleTarget()) return false;

    const HRESULT presentResult = swapChain_->Present(options_.vsync ? 1 : 0, 0);
    if (presentResult == DXGI_STATUS_OCCLUDED) {
        if (!options_.vsync && options_.targetFps) {
            LimitFrameRate();
        } else {
            Sleep(16);
        }
        return true;
    }
    if (FAILED(presentResult)) return false;

    // VSync already paces presentation to the display. Applying a second
    // software limiter here can miss a refresh when its sleep resumes late.
    if (!options_.vsync) LimitFrameRate();
    return true;
}

void App::LimitFrameRate()
{
    if (!options_.targetFps || frameCounterFrequency_.QuadPart <= 0) return;
    if (!frameLimiterTimer_) {
        frameLimiterTimer_ = CreateWaitableTimerExW(0, 0, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!frameLimiterTimer_) frameLimiterTimer_ = CreateWaitableTimerW(0, FALSE, 0);
    }

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!frameCounterStarted_) {
        lastFrameCounter_ = now;
        frameCounterStarted_ = true;
        return;
    }
    const double frameSeconds = 1.0 / static_cast<double>(options_.targetFps);
    const double elapsed = static_cast<double>(now.QuadPart - lastFrameCounter_.QuadPart) /
                           static_cast<double>(frameCounterFrequency_.QuadPart);
    const double remaining = frameSeconds - elapsed;
    if (remaining > 0.0) {
        // Sleep() may resume several milliseconds late. Wait on a high
        // resolution timer until just before the deadline, then spin briefly.
        if (remaining > 0.001) {
            const double waitSeconds = remaining - 0.001;
            LARGE_INTEGER dueTime;
            dueTime.QuadPart = -static_cast<LONGLONG>(waitSeconds * 10000000.0);
            if (frameLimiterTimer_ &&
                SetWaitableTimer(frameLimiterTimer_, &dueTime, 0, 0, 0, FALSE)) {
                WaitForSingleObject(frameLimiterTimer_, INFINITE);
            } else {
                Sleep(static_cast<DWORD>(waitSeconds * 1000.0));
            }
        }
        do {
            YieldProcessor();
            QueryPerformanceCounter(&now);
        } while (static_cast<double>(now.QuadPart - lastFrameCounter_.QuadPart) /
                     static_cast<double>(frameCounterFrequency_.QuadPart) < frameSeconds);
    }

    const LONGLONG frameTicks = static_cast<LONGLONG>(
        frameSeconds * static_cast<double>(frameCounterFrequency_.QuadPart) + 0.5);
    const LONGLONG nextCounter = lastFrameCounter_.QuadPart + frameTicks;
    if (now.QuadPart - nextCounter > frameTicks) {
        lastFrameCounter_ = now;
    } else {
        lastFrameCounter_.QuadPart = nextCounter;
    }
}

LRESULT CALLBACK App::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    App *app = reinterpret_cast<App *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = reinterpret_cast<App *>(reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    if (app) {
        if (message == WM_ACTIVATEAPP) {
            app->active_ = (wParam != 0);
            if (app->active_ && !app->options_.windowed &&
                app->options_.fullscreenMode == FullscreenMode::Exclusive) {
                app->needsFullscreenRestore_ = true;
            }
        }
        if (message == WM_SIZE && wParam != SIZE_MINIMIZED && !app->resizing_ &&
            (app->options_.windowed || app->options_.fullscreenMode == FullscreenMode::Borderless)) {
            app->Resize(LOWORD(lParam), HIWORD(lParam));
        }
        if (message == WM_DPICHANGED && app->options_.windowed) {
            const RECT *suggested = reinterpret_cast<const RECT *>(lParam);
            if (suggested) {
                SetWindowPos(window, 0,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        if (message == WM_DISPLAYCHANGE && !app->options_.windowed &&
            app->options_.fullscreenMode == FullscreenMode::Borderless) {
            MONITORINFO monitor = {};
            monitor.cbSize = sizeof(monitor);
            if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &monitor)) {
                const int monW = monitor.rcMonitor.right - monitor.rcMonitor.left;
                const int monH = monitor.rcMonitor.bottom - monitor.rcMonitor.top;
                SetWindowPos(window, 0, monitor.rcMonitor.left, monitor.rcMonitor.top,
                             monW, monH, SWP_NOZORDER | SWP_NOACTIVATE);
                if (monW > 0 && monH > 0) {
                    app->Resize(static_cast<unsigned int>(monW), static_cast<unsigned int>(monH));
                }
            }
        }
        if (message == WM_ERASEBKGND && app->renderTargetView_) {
            return 1;
        }
        if (message == WM_CLOSE) {
            app->closing_ = true;
            DestroyWindow(window);
            return 0;
        }
        if (message == WM_DESTROY) {
            if (!app->destroyingWindow_) {
                PostQuitMessage(0);
            }
            return 0;
        }
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            app->window_ = 0;
        }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

} // namespace library
