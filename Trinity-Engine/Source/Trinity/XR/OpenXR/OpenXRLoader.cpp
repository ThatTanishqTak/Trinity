#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"

#include <format>
#include <utility>

namespace Trinity
{
    namespace
    {
#if defined(TR_PLATFORM_WINDOWS)
        constexpr const char* c_LoaderFile = "openxr_loader.dll";
#else
        constexpr const char* c_LoaderFile = "libopenxr_loader.so.1";
#endif

        // Leaves missing at the first name the loader does not give, and looks up nothing after it
        template<typename T>
        void Resolve(PFN_xrGetInstanceProcAddr getInstanceProcAddr, XrInstance instance, const char* name, T& function, const char*& missing)
        {
            function = nullptr;
            if (missing != nullptr)
            {
                return;
            }

            PFN_xrVoidFunction l_Function = nullptr;
            if (XR_FAILED(getInstanceProcAddr(instance, name, &l_Function)) || l_Function == nullptr)
            {
                missing = name;

                return;
            }

            function = reinterpret_cast<T>(l_Function);
        }
    }

    OpenXRLoader::~OpenXRLoader()
    {
        Unload();
    }

    Expected<void, std::string> OpenXRLoader::Load()
    {
        Unload();

        Expected<SharedLibrary, std::string> l_Library = SharedLibrary::Load(c_LoaderFile);
        if (!l_Library)
        {
            return Unexpected{ l_Library.GetError() };
        }

        OpenXRFunctions l_Functions;
        l_Functions.GetInstanceProcAddr = l_Library->GetFunction<PFN_xrGetInstanceProcAddr>("xrGetInstanceProcAddr");
        if (l_Functions.GetInstanceProcAddr == nullptr)
        {
            return Unexpected{ std::format("OpenXR: {} has no xrGetInstanceProcAddr", l_Library->GetPath().string()) };
        }

        const char* l_Missing = nullptr;
#define TR_XR_GLOBAL(name) Resolve(l_Functions.GetInstanceProcAddr, XR_NULL_HANDLE, "xr" #name, l_Functions.name, l_Missing);
#define TR_XR_INSTANCE(name)
#include "Trinity/XR/OpenXR/OpenXRFunctions.def"
#undef TR_XR_INSTANCE
#undef TR_XR_GLOBAL
        if (l_Missing != nullptr)
        {
            return Unexpected{ std::format("OpenXR: {} has no {}", l_Library->GetPath().string(), l_Missing) };
        }

        m_Library = std::move(*l_Library);
        m_Functions = l_Functions;

        return {};
    }

    void OpenXRLoader::Unload()
    {
        m_Functions = {};
        m_Library.Unload();
    }

    Expected<void, std::string> OpenXRLoader::LoadInstanceFunctions(XrInstance instance)
    {
        if (m_Functions.GetInstanceProcAddr == nullptr)
        {
            return Unexpected{ std::string("OpenXR: the loader is not open") };
        }

        const char* l_Missing = nullptr;
#define TR_XR_GLOBAL(name)
#define TR_XR_INSTANCE(name) Resolve(m_Functions.GetInstanceProcAddr, instance, "xr" #name, m_Functions.name, l_Missing);
#include "Trinity/XR/OpenXR/OpenXRFunctions.def"
#undef TR_XR_INSTANCE
#undef TR_XR_GLOBAL
        if (l_Missing != nullptr)
        {
            ClearInstanceFunctions();

            return Unexpected{ std::format("OpenXR: the instance has no {}", l_Missing) };
        }

        return {};
    }

    void OpenXRLoader::ClearInstanceFunctions()
    {
#define TR_XR_GLOBAL(name)
#define TR_XR_INSTANCE(name) m_Functions.name = nullptr;
#include "Trinity/XR/OpenXR/OpenXRFunctions.def"
#undef TR_XR_INSTANCE
#undef TR_XR_GLOBAL
    }
}