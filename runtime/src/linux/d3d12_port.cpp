// See d3d12_port.h.
#ifdef VR_HAVE_VKD3D
#include <vulkan/vulkan.h>
#include "d3d12_port.h"
#include <vkd3d_swapchain_factory.h>
#include <vkd3d_device_vkd3d_ext.h>

#include "sdl_window.h"
#include "../kernel.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>

void GetClientRect(HWND, RECT* rc)
{
    uint32_t w = 0, h = 0;
    sdlwin::PixelSize(w, h);
    *rc = { 0, 0, LONG(w), LONG(h) };
}

namespace d3dport
{
    namespace
    {
        using CreateDeviceFn = HRESULT (*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
        using SerializeFn = HRESULT (*)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
        CreateDeviceFn g_createDevice = nullptr;
        SerializeFn g_serialize = nullptr;

        class Blob final : public ID3DBlob
        {
        public:
            Blob(const void* data, size_t size) : m_data(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size) {}
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override
            {
                if (!IsEqualGUID(iid, __vkd3d_uuidof<ID3DBlob>()) && !IsEqualGUID(iid, __vkd3d_uuidof<IUnknown>()))
                {
                    *out = nullptr;
                    return E_NOINTERFACE;
                }
                AddRef();
                *out = this;
                return S_OK;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
            ULONG STDMETHODCALLTYPE Release() override
            {
                ULONG n = --m_refs;
                if (!n)
                    delete this;
                return n;
            }
            void* STDMETHODCALLTYPE GetBufferPointer() override { return m_data.data(); }
            SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return m_data.size(); }

        private:
            std::atomic<ULONG> m_refs{ 0 };
            std::vector<uint8_t> m_data;
        };

        // Gives vkd3d-proton the window to show frames in. Lives on the stack
        // of SwapChain::Create, the only time it is used.
        class SurfaceFactory final : public IDXGIVkSurfaceFactory
        {
        public:
            explicit SurfaceFactory(SDL_Window* w) : m_window(w) {}
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
            ULONG STDMETHODCALLTYPE Release() override { return 1; }
            VkResult STDMETHODCALLTYPE CreateSurface(VkInstance instance, VkPhysicalDevice, VkSurfaceKHR* surface) override
            {
                if (SDL_Vulkan_CreateSurface(m_window, instance, nullptr, surface))
                    return VK_SUCCESS;
                LOG("[d3d12] no Vulkan surface for the window: %s", SDL_GetError());
                return VK_ERROR_INITIALIZATION_FAILED;
            }

        private:
            SDL_Window* m_window;
        };

        VkPhysicalDeviceProperties DeviceProperties(ID3D12Device* device)
        {
            VkPhysicalDeviceProperties props = {};
            ComPtr<ID3D12DXVKInteropDevice> interop;
            VkInstance instance = VK_NULL_HANDLE;
            VkPhysicalDevice gpu = VK_NULL_HANDLE;
            VkDevice dev = VK_NULL_HANDLE;
            auto getProc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
            if (getProc && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&interop))) &&
                SUCCEEDED(interop->GetVulkanHandles(&instance, &gpu, &dev)))
                if (auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(getProc(instance, "vkGetPhysicalDeviceProperties")))
                    fn(gpu, &props);
            return props;
        }
    }

    std::string LibraryPath(const char* name)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path exe = fs::read_symlink("/proc/self/exe", ec).parent_path();
        for (const fs::path& dir : { exe / "lib", exe })
            if (fs::exists(dir / name, ec))
                return (dir / name).string();
        return name;
    }

    bool Load(const std::string& cacheDir)
    {
        // Its shader cache belongs with the game's own, not in the current folder.
        setenv("VKD3D_SHADER_CACHE_PATH", cacheDir.c_str(), 0);
        // Loaded first, so that the other library finds it already there.
        dlopen(LibraryPath("libvkd3d-proton-d3d12core.so").c_str(), RTLD_NOW | RTLD_GLOBAL);
        void* lib = dlopen(LibraryPath("libvkd3d-proton-d3d12.so").c_str(), RTLD_NOW);
        if (!lib)
        {
            LOG("[d3d12] vkd3d-proton not available: %s", dlerror());
            return false;
        }
        g_createDevice = reinterpret_cast<CreateDeviceFn>(dlsym(lib, "D3D12CreateDevice"));
        g_serialize = reinterpret_cast<SerializeFn>(dlsym(lib, "D3D12SerializeRootSignature"));
        return g_createDevice && g_serialize;
    }

    HRESULT SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC* desc, D3D_ROOT_SIGNATURE_VERSION version, ID3DBlob** blob, ID3DBlob** error)
    {
        return g_serialize(desc, version, blob, error);
    }

    ComPtr<ID3DBlob> MakeBlob(const void* data, size_t size) { return ComPtr<ID3DBlob>(new Blob(data, size)); }

    bool PickDevice(ComPtr<ID3D12Device>& out)
    {
        // vkd3d-proton's own choice first, then every GPU by number. A
        // processor pretending to be a GPU is slower than the software
        // renderer; only for testing.
        const bool allowCpu = getenv("VR_ALLOW_CPU_VULKAN") != nullptr;
        const bool chosen = getenv("VKD3D_VULKAN_DEVICE") != nullptr;
        for (int i = -1; i < (chosen ? 0 : 8); i++)
        {
            if (i >= 0)
                setenv("VKD3D_VULKAN_DEVICE", std::to_string(i).c_str(), 1);
            ComPtr<ID3D12Device> device;
            HRESULT hr = g_createDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
            if (FAILED(hr))
            {
                if (i < 0)
                    LOG("[d3d12] the first GPU has no Direct3D 12 (0x%08X)", unsigned(hr));
                continue;
            }
            const VkPhysicalDeviceProperties props = DeviceProperties(device.Get());
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU && !allowCpu)
                continue;
            D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
            device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
            if (!opts.ROVsSupported)
            {
                LOG("[d3d12] GPU: %s - no rasterizer ordered views (VK_EXT_fragment_shader_interlock)", props.deviceName);
                continue;
            }
            LOG("[d3d12] using GPU: %s (Vulkan %u.%u, driver 0x%X)", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
                VK_API_VERSION_MINOR(props.apiVersion), props.driverVersion);
            out = device;
            return true;
        }
        return false;
    }

    std::unique_ptr<SwapChain> SwapChain::Create(ID3D12CommandQueue* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc)
    {
        ComPtr<IDXGIVkSwapChainFactory> factory;
        HRESULT hr = queue->QueryInterface(IID_PPV_ARGS(&factory));
        auto sc = std::make_unique<SwapChain>();
        sc->m_desc = desc;
        if (SUCCEEDED(hr))
        {
            SurfaceFactory surface(static_cast<SDL_Window*>(window));
            hr = factory->CreateSwapChain(&surface, &sc->m_desc, &sc->m_chain);
        }
        if (FAILED(hr))
        {
            LOG("[d3d12] swap chain failed: 0x%08X", unsigned(hr));
            return nullptr;
        }
        return sc;
    }

    SwapChain::~SwapChain()
    {
        if (m_chain)
            m_chain->Release();
    }

    HRESULT SwapChain::GetBuffer(UINT i, REFIID iid, void** out) { return m_chain->GetImage(i, iid, out); }
    UINT SwapChain::GetCurrentBackBufferIndex() { return m_chain->GetImageIndex(); }

    HRESULT SwapChain::ResizeBuffers(UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
    {
        DXGI_SWAP_CHAIN_DESC1 d = m_desc;
        d.BufferCount = count;
        d.Width = width;
        d.Height = height;
        d.Format = format;
        d.Flags = flags;
        HRESULT hr = m_chain->ChangeProperties(&d, nullptr, nullptr);
        if (SUCCEEDED(hr))
            m_desc = d;
        return hr;
    }

    HRESULT SwapChain::Present(UINT interval, UINT flags) { return m_chain->Present(interval, flags, nullptr); }
}
#endif
