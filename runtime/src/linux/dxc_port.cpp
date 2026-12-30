// The DXC shader compiler on Linux (see d3d12_port.h). In a file of its own:
// DXC's headers and vkd3d-proton's each define the basic Windows types, not in
// the same way.
#ifdef VR_HAVE_VKD3D
#include <dxc/dxcapi.h>

#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <iterator>
#include <string>
#include <vector>

void Log(const char* fmt, ...);

namespace d3dport
{
    std::string LibraryPath(const char* name);

    namespace { DxcCreateInstanceProc g_create = nullptr; }

    bool LoadCompiler()
    {
        void* lib = dlopen(LibraryPath("libdxcompiler.so").c_str(), RTLD_NOW);
        if (!lib)
        {
            Log("[d3d12] shader compiler not available: %s", dlerror());
            return false;
        }
        g_create = reinterpret_cast<DxcCreateInstanceProc>(dlsym(lib, "DxcCreateInstance"));
        return g_create != nullptr;
    }

    bool CompileHlsl(const std::string& source, const char* entry, const char* target, std::vector<uint8_t>& code, std::string& error)
    {
        CComPtr<IDxcCompiler3> dxc;
        if (FAILED(g_create(CLSID_DxcCompiler, IID_PPV_ARGS(&dxc))))
        {
            error = "DxcCreateInstance failed";
            return false;
        }
        std::wstring wentry(entry, entry + strlen(entry)), wtarget(target, target + strlen(target));
        LPCWSTR args[] = { L"-E", wentry.c_str(), L"-T", wtarget.c_str(), L"-HV", L"2018", L"-O3" };
        DxcBuffer buf = { source.data(), source.size(), DXC_CP_UTF8 };
        CComPtr<IDxcResult> result;
        HRESULT status = E_FAIL;
        if (FAILED(dxc->Compile(&buf, args, UINT32(std::size(args)), nullptr, IID_PPV_ARGS(&result))))
        {
            error = "Compile failed";
            return false;
        }
        result->GetStatus(&status);
        CComPtr<IDxcBlobUtf8> errors;
        result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
        if (errors && errors->GetStringLength())
            error = errors->GetStringPointer();
        CComPtr<IDxcBlob> obj;
        if (FAILED(status) || FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&obj), nullptr)) || !obj)
            return false;
        const uint8_t* p = static_cast<const uint8_t*>(obj->GetBufferPointer());
        code.assign(p, p + obj->GetBufferSize());
        return true;
    }
}
#endif
