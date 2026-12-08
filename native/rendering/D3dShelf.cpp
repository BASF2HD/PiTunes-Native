#include "D3dShelf.h"
#include "HardwareCapabilities.h"
#include <algorithm>
#include <cmath>
#include <windows.h>
#include <d3d9.h>
#include <map>
#include <QSet>
#include <cstring>
#include <vector>

namespace {
template<typename T>
struct Com {
    T *ptr = nullptr;
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { if (ptr) ptr->Release(); }
    T *operator->() const { return ptr; }
};

QString errorCode(HRESULT result) {
    return QStringLiteral("0x%1").arg(quint32(result), 8, 16, QLatin1Char('0'));
}

constexpr DWORD fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
struct Vertex { float x, y, z, rhw; DWORD color; float u, v; };

// CoverFlow projects around the vertical axis, so the height of each vertical
// edge is proportional to 1/w. D3D uses that ratio to interpolate UVs across
// the face without a seam between triangles.
void band(Vertex *out, const QPolygonF &quad, float top, float bottom,
          int topLight, int bottomLight, int topAlpha, int bottomAlpha, bool reflected,
          float originU, float originV, float scaleU, float scaleV,
          float leftZ, float rightZ, bool snapPixels) {
    const double left = quad[3].y() - quad[0].y();
    const double right = quad[2].y() - quad[1].y();
    const double normal = (left + right) * .5;
    const auto vertex = [&](int edge, float t, int light, int alpha) {
        const int end = edge ? 2 : 3;
        const QPointF p = quad[edge] + (quad[end] - quad[edge]) * t;
        const float px = snapPixels ? float(std::round(p.x()) - .5) : float(p.x() - .5);
        const float py = snapPixels ? float(std::round(p.y()) - .5) : float(p.y() - .5);
        const float u = originU + float(edge) * scaleU;
        const float v = originV + (reflected ? 1.f - .5f * t : t) * scaleV;
        return Vertex{px, py, edge ? rightZ : leftZ,
                      float((edge ? right : left) / normal),
                      D3DCOLOR_ARGB(alpha, light, light, light), u, v};
    };
    out[0] = vertex(0, top, topLight, topAlpha);
    out[1] = vertex(1, top, topLight, topAlpha);
    out[2] = vertex(0, bottom, bottomLight, bottomAlpha);
    out[3] = out[2];
    out[4] = out[1];
    out[5] = vertex(1, bottom, bottomLight, bottomAlpha);
}
} // namespace

struct D3dShelf::Data {
    HMODULE dll = nullptr;
    Com<IDirect3DDevice9> device;
    IDirect3DDevice9Ex *ex = nullptr; // same owned reference as device
    D3DFORMAT backBufferFormat = D3DFMT_UNKNOWN;
    D3DFORMAT depthFormat = D3DFMT_UNKNOWN;
    D3DMULTISAMPLE_TYPE msaa = D3DMULTISAMPLE_NONE;
    DWORD msaaQuality = 0;
    DWORD maxAnisotropy = 1;
    bool mipLinear = false;
    struct Texture {
        Com<IDirect3DTexture9> object;
        qint64 bytes = 0;
        quint64 touched = 0;
        float originU = 0.f, originV = 0.f;
        float scaleU = 1.f, scaleV = 1.f;
    };
    std::map<qint64, Texture> textures;
    quint64 frame = 0;
    qint64 budget = 48 * 1024 * 1024;
    ~Data() {
        textures.clear();
        if (device.ptr) device.ptr->Release();
        device.ptr = nullptr;
        if (dll) FreeLibrary(dll);
    }
};

D3dShelf::D3dShelf() = default;
D3dShelf::~D3dShelf() = default;
void D3dShelf::close() { d.reset(); backend.clear(); }

bool D3dShelf::open(quintptr window, QSize pixels, bool allowEx) {
    close();
    failure.clear();
    adapter.clear();
    capabilities = PiTunes::systemCapabilities();
    auto state = std::make_unique<Data>();
    // Use the OS DLL from System32 rather than searching next to the ZIP.
    wchar_t system[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) { failure = "System32 path unavailable"; return false; }
    state->dll = LoadLibraryW(reinterpret_cast<LPCWSTR>((QString::fromWCharArray(system) + "\\d3d9.dll").utf16()));
    if (!state->dll) { failure = "System d3d9.dll unavailable"; return false; }
    const auto hwnd = reinterpret_cast<HWND>(window);
    const auto parameters = [&] {
        D3DPRESENT_PARAMETERS p{};
        p.Windowed = TRUE;
        p.hDeviceWindow = hwnd;
        p.SwapEffect = D3DSWAPEFFECT_DISCARD;
        p.BackBufferWidth = UINT(pixels.width());
        p.BackBufferHeight = UINT(pixels.height());
        p.BackBufferFormat = state->msaa != D3DMULTISAMPLE_NONE ? state->backBufferFormat : D3DFMT_UNKNOWN;
        p.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
        p.MultiSampleType = state->msaa;
        p.MultiSampleQuality = state->msaaQuality;
        if (state->depthFormat != D3DFMT_UNKNOWN) {
            p.EnableAutoDepthStencil = TRUE;
            p.AutoDepthStencilFormat = state->depthFormat;
        }
        return p;
    };
    const auto adapterFor = [&](IDirect3D9 *api) {
        const auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        for (UINT i = 0; i < api->GetAdapterCount(); ++i)
            if (api->GetAdapterMonitor(i) == monitor) return i;
        return UINT(D3DADAPTER_DEFAULT);
    };
    const auto inspect = [&](IDirect3D9 *api, UINT index) {
        D3DADAPTER_IDENTIFIER9 id{};
        D3DCAPS9 caps{};
        if (SUCCEEDED(api->GetAdapterIdentifier(index, 0, &id))) {
            const auto version = quint64(id.DriverVersion.QuadPart);
            adapter = QStringLiteral("%1 | %2 %3.%4.%5.%6 | PCI %7:%8")
                .arg(QString::fromLocal8Bit(id.Description), QString::fromLocal8Bit(id.Driver))
                .arg(version >> 48).arg((version >> 32) & 65535).arg((version >> 16) & 65535).arg(version & 65535)
                .arg(id.VendorId, 4, 16, QLatin1Char('0')).arg(id.DeviceId, 4, 16, QLatin1Char('0'));
        }
        capabilities["adapter"] = adapter;
        capabilities["adapterOrdinal"] = int(index);
        capabilities["vendorId"] = int(id.VendorId);
        capabilities["deviceId"] = int(id.DeviceId);
        capabilities["driver"] = QString::fromLocal8Bit(id.Driver);
        capabilities["hardwareAcceleration"] = QString::fromLocal8Bit(id.Driver).contains("warp", Qt::CaseInsensitive)
            ? QString("software driver") : QString("HAL raster device; physical verification required");
        const HRESULT result = api->GetDeviceCaps(index, D3DDEVTYPE_HAL, &caps);
        capabilities["maximumTextureWidth"] = int(caps.MaxTextureWidth);
        capabilities["maximumTextureHeight"] = int(caps.MaxTextureHeight);
        capabilities["argbTextures"] = SUCCEEDED(api->CheckDeviceFormat(index, D3DDEVTYPE_HAL,
            D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_A8R8G8B8));
        D3DDISPLAYMODE mode{};
        const D3DFORMAT adapterFmt = SUCCEEDED(api->GetAdapterDisplayMode(index, &mode))
            ? mode.Format : D3DFMT_X8R8G8B8;
        state->backBufferFormat = adapterFmt;
        state->depthFormat = D3DFMT_UNKNOWN;
        for (const D3DFORMAT candidate : {D3DFMT_D24S8, D3DFMT_D16}) {
            if (SUCCEEDED(api->CheckDeviceFormat(index, D3DDEVTYPE_HAL, adapterFmt,
                    D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, candidate)) &&
                SUCCEEDED(api->CheckDepthStencilMatch(index, D3DDEVTYPE_HAL, adapterFmt,
                    adapterFmt, candidate))) {
                state->depthFormat = candidate;
                break;
            }
        }
        capabilities["depthBuffer"] = state->depthFormat != D3DFMT_UNKNOWN;
        state->msaa = D3DMULTISAMPLE_NONE;
        state->msaaQuality = 0;
        for (const D3DMULTISAMPLE_TYPE sampleType : {D3DMULTISAMPLE_4_SAMPLES, D3DMULTISAMPLE_2_SAMPLES}) {
            DWORD colorQ = 0, depthQ = 0;
            const bool colorOk = SUCCEEDED(api->CheckDeviceMultiSampleType(
                index, D3DDEVTYPE_HAL, adapterFmt, TRUE, sampleType, &colorQ));
            const bool depthOk = state->depthFormat == D3DFMT_UNKNOWN ||
                SUCCEEDED(api->CheckDeviceMultiSampleType(
                    index, D3DDEVTYPE_HAL, state->depthFormat, TRUE, sampleType, &depthQ));
            if (colorOk && depthOk) {
                state->msaa = sampleType;
                state->msaaQuality = 0;
                break;
            }
        }
        state->maxAnisotropy = (caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC)
            ? std::clamp<DWORD>(caps.MaxAnisotropy, 1u, 8u) : 1u;
        state->mipLinear = (caps.TextureFilterCaps & D3DPTFILTERCAPS_MIPFLINEAR) != 0;
        capabilities["msaaSamples"] = int(state->msaa);
        capabilities["maxAnisotropy"] = int(state->maxAnisotropy);
        capabilities["mipmaps"] = true;
        if (FAILED(result)) return result;
        const DWORD filtering = D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MAGFLINEAR;
        if ((caps.TextureFilterCaps & filtering) != filtering || caps.MaxTextureWidth < 512 ||
            caps.MaxTextureHeight < 512 ||
            !(caps.TextureCaps & D3DPTEXTURECAPS_PERSPECTIVE)) return D3DERR_NOTAVAILABLE;
        adapter += QStringLiteral(" | max texture %1×%2").arg(caps.MaxTextureWidth).arg(caps.MaxTextureHeight);
        return HRESULT(D3D_OK);
    };
    constexpr DWORD flags = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
    if (allowEx) {
        using CreateEx = HRESULT (WINAPI *)(UINT, IDirect3D9Ex **);
        const auto create = reinterpret_cast<CreateEx>(GetProcAddress(state->dll, "Direct3DCreate9Ex"));
        Com<IDirect3D9Ex> api;
        HRESULT result = create ? create(D3D_SDK_VERSION, &api.ptr) : D3DERR_NOTAVAILABLE;
        if (SUCCEEDED(result)) {
            const UINT index = adapterFor(api.ptr);
            result = inspect(api.ptr, index);
            auto params = parameters();
            if (SUCCEEDED(result)) result = api->CreateDeviceEx(index, D3DDEVTYPE_HAL, hwnd, flags, &params, nullptr, &state->ex);
            if (SUCCEEDED(result)) {
                state->device.ptr = state->ex;
                backend = "Direct3D 9Ex HAL";
            }
        }
        if (FAILED(result)) failure = "9Ex " + errorCode(result);
    }
    if (!state->device.ptr) {
        using Create9 = IDirect3D9 *(WINAPI *)(UINT);
        const auto create = reinterpret_cast<Create9>(GetProcAddress(state->dll, "Direct3DCreate9"));
        Com<IDirect3D9> api;
        if (create) api.ptr = create(D3D_SDK_VERSION);
        HRESULT result = D3DERR_NOTAVAILABLE;
        if (api.ptr) {
            const UINT index = adapterFor(api.ptr);
            result = inspect(api.ptr, index);
            auto params = parameters();
            if (SUCCEEDED(result)) result = api->CreateDevice(index, D3DDEVTYPE_HAL, hwnd, flags, &params, &state->device.ptr);
        }
        if (FAILED(result)) {
            if (!failure.isEmpty()) failure += "; ";
            failure += "9 " + errorCode(result);
            return false;
        }
        backend = "Direct3D 9 HAL";
    }
    const double available = capabilities.value("availableMemoryBytes").toDouble();
    if (available > 0) state->budget = std::clamp<qint64>(qint64(available / 8), 48ll * 1024 * 1024, 192ll * 1024 * 1024);
    capabilities["textureBudgetBytes"] = double(state->budget);
    auto *device = state->device.ptr;
    device->SetFVF(fvf);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, state->msaa != D3DMULTISAMPLE_NONE ? TRUE : FALSE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    RECT client{};
    GetClientRect(hwnd, &client);
    capabilities["nativeClientWidth"] = int(client.right - client.left);
    capabilities["nativeClientHeight"] = int(client.bottom - client.top);
    capabilities["swapChainWidth"] = pixels.width();
    capabilities["swapChainHeight"] = pixels.height();
    capabilities["backend"] = backend;
    capabilities["initialised"] = true;
    capabilities["fallback"] = failure;
    d = std::move(state);
    return true;
}

bool D3dShelf::draw(const QVector<Card> &cards, const QVector<QImage> &art, Counters &counters) {
    auto *device = d->device.ptr;
    const auto check = [&](HRESULT result) {
        if (SUCCEEDED(result)) return true;
        if (!failure.isEmpty()) failure += "; ";
        failure += backend + " frame " + errorCode(result);
        return false;
    };
    ++d->frame;
    QSet<qint64> needed;
    for (const auto &card : cards) needed.insert(art.at(card.art).cacheKey());
    // Bound the live texture cache to 48 MiB, evicting least-recently drawn
    // entries before uploads. Never evict another card in this frame.
    qint64 allocated = 0;
    for (const auto &entry : d->textures) allocated += entry.second.bytes;
    for (const auto &card : cards) {
        const auto &source = art.at(card.art);
        const auto key = source.cacheKey();
        auto found = d->textures.find(key);
        if (found != d->textures.end()) { found->second.touched = d->frame; continue; }
        const auto powerOfTwo = [](int value) { int n = 1; while (n < value) n *= 2; return n; };
        // Always include a 1-px transparent feather border around cover art so
        // slanted top/bottom/side borders are smoothly anti-aliased on every GPU
        // and driver, even if hardware MSAA is unavailable or overridden.
        const bool featherBorder = !card.overlay;
        const int pad = featherBorder ? 1 : 0;
        const int width = powerOfTwo(source.width() + pad * 2);
        const int height = powerOfTwo(source.height() + pad * 2);
        const UINT mipLevels = card.overlay ? 1 : 0;
        const qint64 bytes = card.overlay ? (qint64(width) * height * 4) : (qint64(width) * height * 16 / 3);
        while (allocated + bytes > d->budget) {
            auto victim = d->textures.end();
            for (auto it = d->textures.begin(); it != d->textures.end(); ++it)
                if (!needed.contains(it->first) &&
                    (victim == d->textures.end() || it->second.touched < victim->second.touched)) victim = it;
            if (victim == d->textures.end()) { failure = "Visible textures exceed GPU cache budget"; return false; }
            allocated -= victim->second.bytes;
            d->textures.erase(victim);
        }
        auto &target = d->textures[key];
        // Keep source texels intact. Padding to legacy power-of-two dimensions
        // avoids resampling caption glyphs and artwork twice. For cover quads,
        // build full mipmap chains so 60-degree tilted covers stay crisp.
        const QImage image = source.convertToFormat(card.overlay || featherBorder
            ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
        Com<IDirect3DTexture9> staging;
        const auto format = (card.overlay || featherBorder) ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
        if (!check(device->CreateTexture(width, height, mipLevels, 0, format, D3DPOOL_DEFAULT, &target.object.ptr, nullptr)) ||
            !check(device->CreateTexture(width, height, mipLevels, 0, format, D3DPOOL_SYSTEMMEM, &staging.ptr, nullptr))) return false;
        std::vector<QRgb> prevLevel(size_t(width) * size_t(height), 0);
        for (int y = 0; y < height; ++y) {
            QRgb *dst = prevLevel.data() + size_t(y) * size_t(width);
            if (featherBorder) {
                if (y == 0 || y >= image.height() + 1) continue;
                const auto *input = reinterpret_cast<const QRgb *>(image.constScanLine(y - 1));
                std::memcpy(dst + 1, input, size_t(image.width()) * 4);
            } else {
                const auto *input = reinterpret_cast<const QRgb *>(image.constScanLine(qMin(y, image.height() - 1)));
                std::memcpy(dst, input, size_t(image.width()) * 4);
                std::fill(dst + image.width(), dst + width, input[image.width() - 1]);
            }
        }
        D3DLOCKED_RECT lock{};
        if (!check(staging->LockRect(0, &lock, nullptr, 0))) return false;
        for (int y = 0; y < height; ++y) {
            auto *row = reinterpret_cast<QRgb *>(static_cast<char *>(lock.pBits) + y * lock.Pitch);
            std::memcpy(row, prevLevel.data() + size_t(y) * size_t(width), size_t(width) * 4);
        }
        if (!check(staging->UnlockRect(0))) return false;
        const UINT levels = staging->GetLevelCount();
        int prevW = width, prevH = height;
        for (UINT level = 1; level < levels; ++level) {
            const int lw = qMax(1, prevW / 2);
            const int lh = qMax(1, prevH / 2);
            std::vector<QRgb> nextLevel(size_t(lw) * size_t(lh), 0);
            for (int y = 0; y < lh; ++y) {
                const int sy0 = y * 2;
                const int sy1 = qMin(sy0 + 1, prevH - 1);
                const QRgb *r0 = prevLevel.data() + size_t(sy0) * size_t(prevW);
                const QRgb *r1 = prevLevel.data() + size_t(sy1) * size_t(prevW);
                QRgb *out = nextLevel.data() + size_t(y) * size_t(lw);
                for (int x = 0; x < lw; ++x) {
                    const int sx0 = x * 2;
                    const int sx1 = qMin(sx0 + 1, prevW - 1);
                    const QRgb p00 = r0[sx0], p10 = r0[sx1], p01 = r1[sx0], p11 = r1[sx1];
                    const int a = (qAlpha(p00) + qAlpha(p10) + qAlpha(p01) + qAlpha(p11) + 2) >> 2;
                    const int r = (qRed(p00) + qRed(p10) + qRed(p01) + qRed(p11) + 2) >> 2;
                    const int g = (qGreen(p00) + qGreen(p10) + qGreen(p01) + qGreen(p11) + 2) >> 2;
                    const int b = (qBlue(p00) + qBlue(p10) + qBlue(p01) + qBlue(p11) + 2) >> 2;
                    out[x] = qRgba(r, g, b, a);
                }
            }
            D3DLOCKED_RECT mipLock{};
            if (!check(staging->LockRect(level, &mipLock, nullptr, 0))) return false;
            for (int y = 0; y < lh; ++y) {
                auto *row = reinterpret_cast<QRgb *>(static_cast<char *>(mipLock.pBits) + y * mipLock.Pitch);
                std::memcpy(row, nextLevel.data() + size_t(y) * size_t(lw), size_t(lw) * 4);
            }
            if (!check(staging->UnlockRect(level))) return false;
            prevLevel = std::move(nextLevel);
            prevW = lw;
            prevH = lh;
        }
        if (featherBorder) {
            target.originU = 0.5f / width;
            target.originV = 0.5f / height;
            target.scaleU = float(image.width() + 1) / width;
            // Keep bottom seam flush with artwork so reflection joins seamlessly.
            target.scaleV = float(image.height() + 0.5f) / height;
        } else {
            target.originU = 0.f;
            target.originV = 0.f;
            target.scaleU = float(image.width()) / width;
            target.scaleV = float(image.height()) / height;
        }
        if (!check(device->UpdateTexture(staging.ptr, target.object.ptr))) return false;
        target.bytes = bytes;
        target.touched = d->frame;
        allocated += bytes;
    }
    counters = {};
    counters.textures = int(d->textures.size());
    counters.textureBytes = allocated;
    const bool hasDepth = d->depthFormat != D3DFMT_UNKNOWN;
    const DWORD clearFlags = D3DCLEAR_TARGET | (hasDepth ? D3DCLEAR_ZBUFFER : 0);
    if (!check(device->Clear(0, nullptr, clearFlags, 0, 1.f, 0)) || !check(device->BeginScene())) return false;
    bool ok = true;
    for (const bool reflected : {true, false}) {
        if (!reflected && hasDepth) {
            if (!check(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.f, 0))) {
                ok = false;
                break;
            }
        }
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        for (const auto &card : cards) {
            if (reflected && card.reflection.isEmpty()) continue;
            const bool useZ = !card.overlay && hasDepth;
            device->SetRenderState(D3DRS_ZENABLE, useZ ? D3DZB_TRUE : D3DZB_FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, useZ ? TRUE : FALSE);
            if (useZ) device->SetRenderState(D3DRS_ZFUNC, card.depthTest ? D3DCMP_LESS : D3DCMP_ALWAYS);
            if (card.overlay) {
                device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
                device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
                device->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
                device->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, 1);
            } else {
                device->SetSamplerState(0, D3DSAMP_MINFILTER, d->maxAnisotropy > 1 ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR);
                device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
                device->SetSamplerState(0, D3DSAMP_MIPFILTER, d->mipLinear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
                device->SetSamplerState(0, D3DSAMP_MAXANISOTROPY, d->maxAnisotropy);
            }
            const auto &texture = d->textures.at(art.at(card.art).cacheKey());
            const float fade = card.overlay ? 1.f : std::clamp(card.brightness, 0.f, 1.f);
            const auto lit = [fade](int base) { return int(base * fade + .5f); };
            const float lz = std::clamp(card.leftZ, 0.f, 1.f);
            const float rz = std::clamp(card.rightZ, 0.f, 1.f);
            Vertex vertices[18];
            if (reflected) {
                // Opaque alpha (255) in the interior ensures nearer reflections
                // fully occlude farther ones while the 1-px transparent border
                // feathers cleanly without a dark halo.
                band(vertices, card.reflection, 0.f, .40f, lit(102), lit(82), 255, 255, true, texture.originU, texture.originV, texture.scaleU, texture.scaleV, lz, rz, false);
                band(vertices + 6, card.reflection, .40f, .66f, lit(82), lit(62), 255, 255, true, texture.originU, texture.originV, texture.scaleU, texture.scaleV, lz, rz, false);
                band(vertices + 12, card.reflection, .66f, 1.f, lit(62), 0, 255, 255, true, texture.originU, texture.originV, texture.scaleU, texture.scaleV, lz, rz, false);
            } else band(vertices, card.face, 0.f, 1.f, lit(255), lit(255), lit(255), lit(255), false, texture.originU, texture.originV, texture.scaleU, texture.scaleV, lz, rz, card.overlay);
            if (!check(device->SetTexture(0, d->textures.at(art.at(card.art).cacheKey()).object.ptr)) ||
                !check(device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, reflected ? 6 : 2, vertices, sizeof(Vertex)))) {
                ok = false;
                break;
            }
            ++counters.draws;
        }
        if (!ok) break;
    }
    if (!check(device->EndScene()) || !ok) return false;
    // Mode changes need a fresh swap chain. Occlusion needs no busy retry.
    const auto result = d->ex ? d->ex->PresentEx(nullptr, nullptr, nullptr, nullptr, 0)
                              : device->Present(nullptr, nullptr, nullptr, nullptr);
    return check(result == S_PRESENT_MODE_CHANGED ? D3DERR_DEVICENOTRESET : result);
}
