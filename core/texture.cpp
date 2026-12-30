// Texture replacement on the GPU side (Direct3D 11).
//
// Measured in the live game (engine-map.md, "Textures"):
//   UTexture +0x40  Resource            FTexture2DResource*
//   Resource +0x30  TextureRHI          FD3D11Texture2D*      (+0x88 ID3D11Texture2D, +0x90 SRV)
//   UTexture +0x78  TextureReference.TextureReferenceRHI      FD3D11TextureReference* (+0x90 SRV copy)
// Shaders and UI read the ShaderResourceView (SRV) pointer from those objects at draw time, so a
// replacement builds its own texture + SRV from a PNG on the game's D3D11 device and swaps the
// SRV pointer in both places. Every material, mesh and UI image using that texture then shows
// the PNG, at any size. Each pointer is verified with QueryInterface before it is touched.
// Streaming can give a texture a new RHI object; Tick() notices and swaps again.
#include "texture.h"

#include <windows.h>
#include <d3d11.h>

#include <memory>
#include <unordered_map>
#include <vector>

#include "engine.h"
#include "log.h"
#include "reflect.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_FAILURE_USERMSG
#pragma warning(push)
#pragma warning(disable : 4505)  // stb: unused static helpers
#include "stb/stb_image.h"
#pragma warning(pop)

namespace pl::texture {
namespace {
using ue::UObject;

constexpr int kTexResource = 0x40;
constexpr int kTexReferenceRHI = 0x78;
constexpr int kResourceRHI = 0x30;
constexpr int kRHISrv = 0x90;

struct Image {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

struct Replacement {
    std::string target, owner;
    std::wstring file;
    std::shared_ptr<Image> image;      // freed once uploaded
    ID3D11ShaderResourceView* srvLinear = nullptr;  // created on first use, per color space
    ID3D11ShaderResourceView* srvSrgb = nullptr;
    UObject* lastTexture = nullptr;
    bool reportedApplied = false, failed = false;
};

std::vector<std::unique_ptr<Replacement>> g_list;
std::unordered_map<std::string, Replacement*> g_byTarget;
std::vector<IUnknown*> g_retired;  // original SRVs we took the engine's reference from (kept alive)
ULONGLONG g_lastScan = 0;

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (512ll << 20);
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(f);
    return ok;
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

bool InModule(const void* p, const wchar_t* module) {
    HMODULE m = GetModuleHandleW(module);
    MEMORY_BASIC_INFORMATION mbi{};
    return p && m && VirtualQuery(p, &mbi, sizeof mbi) && mbi.AllocationBase == m;
}

bool IsExeObject(const void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    return InModule(*static_cast<void* const*>(p), nullptr);
}

// A pointer that is really an ID3D11ShaderResourceView: its vtable is in d3d11.dll and
// QueryInterface agrees. Returns the SRV (no extra reference) or nullptr.
ID3D11ShaderResourceView* AsSrv(void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return nullptr;
    if (!InModule(*static_cast<void**>(p), L"d3d11.dll")) return nullptr;
    auto* unk = static_cast<IUnknown*>(p);
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(unk->QueryInterface(__uuidof(ID3D11ShaderResourceView), reinterpret_cast<void**>(&srv))) || !srv)
        return nullptr;
    srv->Release();
    return srv;
}

bool IsSrgb(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM_SRGB: case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

// Full mip chain with a 2x2 box filter (premultiplied by alpha so edges don't darken).
std::vector<std::vector<uint8_t>> BuildMips(const Image& img) {
    std::vector<std::vector<uint8_t>> mips{img.rgba};
    int w = img.width, h = img.height;
    while (w > 1 || h > 1) {
        const int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        const auto& src = mips.back();
        std::vector<uint8_t> dst(static_cast<size_t>(nw) * nh * 4);
        for (int y = 0; y < nh; ++y) {
            for (int x = 0; x < nw; ++x) {
                float acc[4] = {}, alpha = 0;
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dx = 0; dx < 2; ++dx) {
                        const int sx = (std::min)(x * 2 + dx, w - 1), sy = (std::min)(y * 2 + dy, h - 1);
                        const uint8_t* p = &src[(static_cast<size_t>(sy) * w + sx) * 4];
                        const float a = p[3] / 255.0f;
                        for (int c = 0; c < 3; ++c) acc[c] += p[c] * a;
                        acc[3] += p[3];
                        alpha += a;
                    }
                }
                uint8_t* o = &dst[(static_cast<size_t>(y) * nw + x) * 4];
                for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(alpha > 0 ? acc[c] / alpha + 0.5f : 0);
                o[3] = static_cast<uint8_t>(acc[3] / 4 + 0.5f);
            }
        }
        mips.push_back(std::move(dst));
        w = nw;
        h = nh;
    }
    return mips;
}

ID3D11ShaderResourceView* CreateSrv(ID3D11Device* dev, const Image& img, bool srgb) {
    auto mips = BuildMips(img);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = img.width;
    td.Height = img.height;
    td.MipLevels = static_cast<UINT>(mips.size());
    td.ArraySize = 1;
    td.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<D3D11_SUBRESOURCE_DATA> init(mips.size());
    int w = img.width;
    for (size_t i = 0; i < mips.size(); ++i) {
        init[i].pSysMem = mips[i].data();
        init[i].SysMemPitch = static_cast<UINT>(w) * 4;
        w = w > 1 ? w / 2 : 1;
    }
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, init.data(), &tex)) || !tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    HRESULT hr = dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();  // the SRV keeps the texture alive
    return SUCCEEDED(hr) ? srv : nullptr;
}

// Puts `ours` into an engine SRV slot. The slot's reference to the original moves to
// g_retired (kept alive: render commands in flight may still use it); the engine gets its
// own reference to ours and releases it normally when the texture is destroyed.
void SwapSlot(void** slot, ID3D11ShaderResourceView* ours) {
    ours->AddRef();
    void* old = InterlockedExchangePointer(slot, ours);
    if (old) g_retired.push_back(static_cast<IUnknown*>(old));
}

// Returns true when the replacement is (now) in place for this texture object.
bool Apply(Replacement& r, UObject* tex) {
    void* resource = ue::Read<void*>(tex, kTexResource);
    if (!IsExeObject(resource)) return false;  // not created yet (still loading)
    void* rhi = ue::Read<void*>(resource, kResourceRHI);
    if (!IsExeObject(rhi)) return false;
    void** texSlot = reinterpret_cast<void**>(static_cast<uint8_t*>(rhi) + kRHISrv);
    void* refRhi = ue::Read<void*>(tex, kTexReferenceRHI);
    void** refSlot = IsExeObject(refRhi) ? reinterpret_cast<void**>(static_cast<uint8_t*>(refRhi) + kRHISrv) : nullptr;

    if ((*texSlot == r.srvLinear || *texSlot == r.srvSrgb) && *texSlot &&
        (!refSlot || *refSlot == *texSlot))
        return true;  // already ours

    ID3D11ShaderResourceView* original = AsSrv(*texSlot);
    if (!original) {
        if (*texSlot != r.srvLinear && *texSlot != r.srvSrgb) {
            Log("ReplaceTexture %s: unexpected texture layout, not replaced (game changed?)", r.target.c_str());
            r.failed = true;
        }
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    original->GetDesc(&desc);
    if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) {
        Log("ReplaceTexture %s: not a plain 2D texture (view type %d), skipped", r.target.c_str(), desc.ViewDimension);
        r.failed = true;
        return false;
    }
    const bool srgb = IsSrgb(desc.Format);
    ID3D11ShaderResourceView*& ours = srgb ? r.srvSrgb : r.srvLinear;
    if (!ours) {
        if (!r.image) {  // decoded image was freed after the other color space was built
            Log("ReplaceTexture %s: color space changed, re-read the PNG", r.target.c_str());
            r.failed = true;
            return false;
        }
        ID3D11Device* dev = nullptr;
        original->GetDevice(&dev);
        if (!dev) return false;
        ours = CreateSrv(dev, *r.image, srgb);
        dev->Release();
        if (!ours) {
            Log("ReplaceTexture %s: Direct3D could not create the texture (%dx%d)", r.target.c_str(), r.image->width, r.image->height);
            r.failed = true;
            return false;
        }
    }
    SwapSlot(texSlot, ours);
    if (refSlot && *refSlot != ours && AsSrv(*refSlot)) SwapSlot(refSlot, ours);
    if (!r.reportedApplied) {
        r.reportedApplied = true;
        Log("Texture replaced: %s <- %s (%dx%d, %s, by %s)", r.target.c_str(), Narrow(r.file).c_str(),
            r.image ? r.image->width : 0, r.image ? r.image->height : 0, srgb ? "sRGB" : "linear", r.owner.c_str());
    }
    return true;
}
}  // namespace

bool Replace(const std::string& texturePath, const std::wstring& pngFile, const std::string& owner) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(pngFile, bytes)) {
        Log("ReplaceTexture: cannot read %s (%s)", Narrow(pngFile).c_str(), owner.c_str());
        return false;
    }
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4);
    if (!px) {
        Log("ReplaceTexture: %s is not a readable PNG: %s (%s)", Narrow(pngFile).c_str(), stbi_failure_reason(), owner.c_str());
        return false;
    }
    auto img = std::make_shared<Image>();
    img->width = w;
    img->height = h;
    img->rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    if (w > 16384 || h > 16384) {
        Log("ReplaceTexture: %s is %dx%d, larger than Direct3D 11 allows (16384)", Narrow(pngFile).c_str(), w, h);
        return false;
    }

    auto it = g_byTarget.find(texturePath);
    if (it != g_byTarget.end()) {
        Log("ReplaceTexture: %s replaces the texture %s set by %s for %s", owner.c_str(), Narrow(pngFile).c_str(),
            it->second->owner.c_str(), texturePath.c_str());
        it->second->target.clear();  // retire the older one (its SRVs stay alive in the engine if in use)
    }
    auto r = std::make_unique<Replacement>();
    r->target = texturePath;
    r->owner = owner;
    r->file = pngFile;
    r->image = std::move(img);
    g_byTarget[texturePath] = r.get();
    g_list.push_back(std::move(r));
    g_lastScan = 0;  // apply soon
    return true;
}

void Tick() {
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastScan < 500 || g_byTarget.empty()) return;
    g_lastScan = now;
    for (auto& [path, r] : g_byTarget) {
        if (r->failed) continue;
        // StaticFindObject is a hash lookup; textures load and unload with levels and menus.
        UObject* tex = ue::FindObjectByPath(path);
        if (!tex) continue;
        if (tex != r->lastTexture) {
            r->lastTexture = tex;
            const std::string cls = ue::ClassName(tex);
            if (cls != "Texture2D") {
                Log("ReplaceTexture %s: target is a %s, only Texture2D is supported", path.c_str(), cls.c_str());
                r->failed = true;
                continue;
            }
        }
        Apply(*r, tex);
    }
}
}  // namespace pl::texture
