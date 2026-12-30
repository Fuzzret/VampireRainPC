// Dear ImGui's Direct3D 12 backend, unchanged, on Linux: the few Windows calls
// it makes besides Direct3D itself are given here.
#ifdef VR_HAVE_IMGUI
#include "d3d12_port.h"

#include "imgui.h"
// CreateEvent has nothing to return (see d3d12_port.h), which an assertion
// there objects to.
#undef IM_ASSERT
#define IM_ASSERT(x) ((void)(x))

namespace
{
    // Only asked whether presenting may tear.
    struct Factory
    {
        HRESULT CheckFeatureSupport(int, void* data, UINT) { *static_cast<BOOL*>(data) = TRUE; return S_OK; }
        ULONG Release() { return 0; }
    };

    using HINSTANCE = void*;
    HINSTANCE GetModuleHandleA(const char*) { static int module; return &module; }
    HINSTANCE LoadLibraryA(const char*) { return nullptr; }
    void* GetProcAddress(HINSTANCE, const char*) { return reinterpret_cast<void*>(&d3dport::SerializeRootSignature); }
    HANDLE CreateEvent(void*, BOOL, BOOL, void*) { return nullptr; }
    void CloseHandle(HANDLE) {}

    HRESULT D3DCompile(const void* source, size_t size, const char*, const void*, void*, const char* entry, const char* target,
                       UINT, UINT, ID3DBlob** code, ID3DBlob**)
    {
        std::vector<uint8_t> bytes;
        std::string error;
        const std::string model6 = std::string(target, 3) + "6_0";
        if (!d3dport::CompileHlsl(std::string(static_cast<const char*>(source), size), entry, model6.c_str(), bytes, error))
            return E_FAIL;
        *code = d3dport::MakeBlob(bytes.data(), bytes.size()).Detach();
        return S_OK;
    }
}
template <> inline const GUID& __vkd3d_uuidof<Factory>() { static const GUID none = {}; return none; }
static HRESULT CreateFactory(const GUID&, void** out) { static Factory factory; *out = &factory; return S_OK; }

#define IDXGIFactory5 Factory
#define CreateDXGIFactory1 CreateFactory
#define ZeroMemory(p, n) memset(p, 0, n)
#define WAIT_TIMEOUT 0x102u
#define WAIT_FAILED 0xFFFFFFFFu
// SetEventOnCompletion has already waited (see d3d12_port.h).
static DWORD WaitForMultipleObjects(DWORD, const HANDLE*, BOOL, DWORD) { return 0; }
#ifndef DXGI_FEATURE_PRESENT_ALLOW_TEARING
#define DXGI_FEATURE_PRESENT_ALLOW_TEARING 0
#endif
#ifndef _countof
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#endif
#include "backends/imgui_impl_dx12.cpp"
#endif
