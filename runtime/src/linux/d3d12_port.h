// What the Direct3D 12 renderer needs from Windows, on Linux: Direct3D 12
// itself is vkd3d-proton (built as a native library, loaded when the game
// starts), the shader compiler is Microsoft's libdxcompiler.so, and the swap
// chain is vkd3d-proton's own, on an SDL window. The names are Windows' so
// d3d12_backend.cpp reads the same on both.
#pragma once
#include <climits>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// As vkd3d_windows.h's, but usable in constants like the Windows SDK's.
#define DEFINE_ENUM_FLAG_OPERATORS(type) \
    extern "C++" \
    { \
        constexpr type operator|(type a, type b) { return type(int(a) | int(b)); } \
        constexpr type operator&(type a, type b) { return type(int(a) & int(b)); } \
        constexpr type operator^(type a, type b) { return type(int(a) ^ int(b)); } \
        constexpr type operator~(type a) { return type(~int(a)); } \
        inline type& operator|=(type& a, type b) { return a = a | b; } \
        inline type& operator&=(type& a, type b) { return a = a & b; } \
        inline type& operator^=(type& a, type b) { return a = a ^ b; } \
    }
#include <vkd3d_windows.h>
#include <vkd3d_d3d12.h>
#include <vkd3d_dxgi1_5.h>

using HWND = void*; // an SDL_Window*

struct IDXGIVkSwapChain;

#ifndef IID_PPV_ARGS
#define IID_PPV_ARGS(pp) __vkd3d_uuidof<std::remove_pointer_t<std::remove_pointer_t<decltype(pp)>>>(), reinterpret_cast<void**>(pp)
#endif

// The parts of Microsoft::WRL::ComPtr the renderer uses.
template <typename T>
class ComPtr
{
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    ComPtr(T* p) : m_p(p) { if (m_p) m_p->AddRef(); }
    ComPtr(const ComPtr& o) : ComPtr(o.m_p) {}
    ComPtr(ComPtr&& o) noexcept : m_p(std::exchange(o.m_p, nullptr)) {}
    ~ComPtr() { Reset(); }
    ComPtr& operator=(ComPtr o) noexcept { std::swap(m_p, o.m_p); return *this; }
    T* Get() const { return m_p; }
    T* operator->() const { return m_p; }
    explicit operator bool() const { return m_p != nullptr; }
    void Reset() { if (T* p = std::exchange(m_p, nullptr)) p->Release(); }
    T* Detach() { return std::exchange(m_p, nullptr); }
    T** GetAddressOf() { return &m_p; }
    T** ReleaseAndGetAddressOf() { Reset(); return &m_p; }
    T** operator&() { return ReleaseAndGetAddressOf(); }
    template <typename U>
    HRESULT As(U** out) const { return m_p->QueryInterface(__vkd3d_uuidof<U>(), reinterpret_cast<void**>(out)); }

private:
    T* m_p = nullptr;
};

// Fences are waited for by passing no event, which makes vkd3d-proton's
// SetEventOnCompletion itself wait; the event calls have nothing left to do.
#ifndef DXGI_PRESENT_ALLOW_TEARING
#define DXGI_PRESENT_ALLOW_TEARING 0x00000200UL
#endif
#define _byteswap_ulong __builtin_bswap32
#define _byteswap_ushort __builtin_bswap16

constexpr DWORD INFINITE = 0xFFFFFFFF;
inline HANDLE CreateEventW(void*, BOOL, BOOL, void*) { return nullptr; }
inline void WaitForSingleObject(HANDLE, DWORD) {}

// The window's size in real pixels.
void GetClientRect(HWND window, RECT* rc);

namespace d3dport
{
    // Loads vkd3d-proton. False (logged) if it isn't there.
    bool Load(const std::string& cacheDir);
    // A device on the first GPU that has rasterizer ordered views.
    bool PickDevice(ComPtr<ID3D12Device>& out);
    HRESULT SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC* desc, D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob** blob, ID3DBlob** error);

    ComPtr<ID3DBlob> MakeBlob(const void* data, size_t size);

    // dxc_port.cpp. The target is shader model 6 ("ps_6_0").
    bool LoadCompiler();
    bool CompileHlsl(const std::string& source, const char* entry, const char* target, std::vector<uint8_t>& code, std::string& error);

    // Full path of a library shipped with the game, or just its name (then
    // the system looks for it).
    std::string LibraryPath(const char* name);

    class SwapChain
    {
    public:
        static std::unique_ptr<SwapChain> Create(ID3D12CommandQueue* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc);
        ~SwapChain();
        HRESULT GetBuffer(UINT i, REFIID iid, void** out);
        UINT GetCurrentBackBufferIndex();
        HRESULT ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags);
        HRESULT Present(UINT interval, UINT flags);

    private:
        IDXGIVkSwapChain* m_chain = nullptr;
        DXGI_SWAP_CHAIN_DESC1 m_desc = {};
    };
}
