#include "D3dShelf.h"
#include <windows.h>
#include <d3d9.h>
#include <array>
#include <cstring>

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
          int topLight, int bottomLight, bool reflected) {
    const double left = quad[3].y() - quad[0].y();
    const double right = quad[2].y() - quad[1].y();
    const double normal = (left + right) * .5;
    const auto vertex = [&](int edge, float t, int light) {
        const int end = edge ? 2 : 3;
        const QPointF p = quad[edge] + (quad[end] - quad[edge]) * t;
        const float v = reflected ? 1.f - .5f * t : t;
        return Vertex{float(p.x() - .5), float(p.y() - .5), .5f, float((edge ? right : left) / normal),
                      D3DCOLOR_XRGB(light, light, light), float(edge), v};
    };
    out[0] = vertex(0, top, topLight);
    out[1] = vertex(1, top, topLight);
    out[2] = vertex(0, bottom, bottomLight);
    out[3] = out[2];
    out[4] = out[1];
    out[5] = vertex(1, bottom, bottomLight);
}
} // namespace

struct D3dShelf::Data {
    HMODULE dll = nullptr;
    Com<IDirect3DDevice9> device;
    IDirect3DDevice9Ex *ex = nullptr; // same owned reference as device
    std::array<Com<IDirect3DTexture9>, 24> textures;
    ~Data() {
        for (auto &texture : textures) {
            if (texture.ptr) texture.ptr->Release();
            texture.ptr = nullptr;
        }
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
        p.BackBufferFormat = D3DFMT_UNKNOWN;
        p.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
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
        const HRESULT result = api->GetDeviceCaps(index, D3DDEVTYPE_HAL, &caps);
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
    auto *device = state->device.ptr;
    device->SetFVF(fvf);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    device->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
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
    for (const auto &card : cards) {
        auto &target = d->textures.at(card.art);
        if (target.ptr) continue;
        const auto &image = art.at(card.art);
        Com<IDirect3DTexture9> staging;
        constexpr auto format = D3DFMT_X8R8G8B8;
        if (!check(device->CreateTexture(512, 512, 1, 0, format, D3DPOOL_DEFAULT, &target.ptr, nullptr)) ||
            !check(device->CreateTexture(512, 512, 1, 0, format, D3DPOOL_SYSTEMMEM, &staging.ptr, nullptr))) return false;
        D3DLOCKED_RECT lock{};
        if (!check(staging->LockRect(0, &lock, nullptr, 0))) return false;
        for (int y = 0; y < 512; ++y)
            std::memcpy(static_cast<char *>(lock.pBits) + y * lock.Pitch, image.constScanLine(y), 512 * 4);
        if (!check(staging->UnlockRect(0)) || !check(device->UpdateTexture(staging.ptr, target.ptr))) return false;
    }
    counters = {};
    for (const auto &texture : d->textures) counters.textures += texture.ptr != nullptr;
    if (!check(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.f, 0)) || !check(device->BeginScene())) return false;
    bool ok = true;
    for (const bool reflected : {true, false}) {
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, !reflected);
        for (const auto &card : cards) {
            Vertex vertices[18];
            if (reflected) {
                band(vertices, card.reflection, 0.f, .40f, 95, 78, true);
                band(vertices + 6, card.reflection, .40f, .66f, 78, 61, true);
                band(vertices + 12, card.reflection, .66f, 1.f, 61, 0, true);
            } else band(vertices, card.face, 0.f, 1.f, 255, 255, false);
            if (!check(device->SetTexture(0, d->textures.at(card.art).ptr)) ||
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
