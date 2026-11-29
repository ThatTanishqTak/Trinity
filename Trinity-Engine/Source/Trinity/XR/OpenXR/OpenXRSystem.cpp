#include "Trinity/XR/OpenXR/OpenXRSystem.hpp"

#include "Trinity/Core/Memory.hpp"
#include "Trinity/Core/Platform.hpp"
#include "Trinity/XR/OpenXR/OpenXRUtilities.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace Trinity
{
    namespace
    {
        // The extension binding a device of this API to the runtime. Null where OpenXR has none
        const char* GetBindingExtension(GraphicsAPI api)
        {
            switch (api)
            {
                case GraphicsAPI::D3D12:
                {
                    return "XR_KHR_D3D12_enable";
                }
                case GraphicsAPI::Vulkan:
                {
                    return "XR_KHR_vulkan_enable2";
                }
                default:
                {
                    return nullptr;
                }
            }
        }

        std::string_view GetBlendModeName(XrEnvironmentBlendMode mode)
        {
            switch (mode)
            {
                case XR_ENVIRONMENT_BLEND_MODE_OPAQUE:
                {
                    return "Opaque";
                }
                case XR_ENVIRONMENT_BLEND_MODE_ADDITIVE:
                {
                    return "Additive";
                }
                case XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND:
                {
                    return "AlphaBlend";
                }
                default:
                {
                    return "Other";
                }
            }
        }

        // Cut to fit, as OpenXR's names are fixed arrays ending in a null
        template<std::size_t N>
        void CopyName(char(&destination)[N], std::string_view name)
        {
            const std::size_t l_Length = std::min(name.size(), N - 1);
            std::memcpy(destination, name.data(), l_Length);
            destination[l_Length] = '\0';
        }
    }

    Expected<Scope<XRSystem>, std::string> OpenXRSystem::Create(const XRSystemSpecification& specification)
    {
        Scope<OpenXRSystem> l_System;
        {
            // The system alone. On Linux the loader and runtime allocate through the engine's new too
            const MemoryTagScope l_Scope(MemoryTag::XR);
            l_System = CreateScope<OpenXRSystem>();
        }

        if (const Expected<void, std::string> l_Started = l_System->Start(specification); !l_Started)
        {
            return Unexpected{ l_Started.GetError() };
        }

        return Scope<XRSystem>(std::move(l_System));
    }

    OpenXRSystem::~OpenXRSystem()
    {
        if (m_Instance != XR_NULL_HANDLE && m_Loader.GetFunctions().DestroyInstance != nullptr)
        {
            m_Loader.GetFunctions().DestroyInstance(m_Instance);
        }

        m_Loader.ClearInstanceFunctions();
    }

    Expected<void, std::string> OpenXRSystem::Start(const XRSystemSpecification& specification)
    {
        // The loader prints its own errors unless told not to, and the engine logs what failed
        static_cast<void>(Platform::SetEnvironmentDefault("XR_LOADER_DEBUG", "none"));
        if (const Expected<void, std::string> l_Loaded = m_Loader.Load(); !l_Loaded)
        {
            return Unexpected{ std::format("no OpenXR loader. {}", l_Loaded.GetError()) };
        }

        const char* l_Binding = GetBindingExtension(specification.API);
        if (l_Binding == nullptr)
        {
            return Unexpected{ std::format("OpenXR has no graphics binding for {}", ToString(specification.API)) };
        }

        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        std::vector<XrExtensionProperties> l_Extensions;
        const XrResult l_Listed = OpenXR::Enumerate(l_Extensions, OpenXR::MakeInfo<XrExtensionProperties>(XR_TYPE_EXTENSION_PROPERTIES), [&l_XR](std::uint32_t capacity, std::uint32_t* count, XrExtensionProperties* items) { return l_XR.EnumerateInstanceExtensionProperties(nullptr, capacity, count, items); });
        if (XR_FAILED(l_Listed))
        {
            return Unexpected{ std::format("no OpenXR runtime is active ({})", OpenXR::ToString(l_Listed)) };
        }

        if (std::ranges::none_of(l_Extensions, [l_Binding](const XrExtensionProperties& extension) { return std::string_view(extension.extensionName) == l_Binding; }))
        {
            return Unexpected{ std::format("the OpenXR runtime has no {} for {}", l_Binding, ToString(specification.API)) };
        }

        XrInstanceCreateInfo l_Create = OpenXR::MakeInfo<XrInstanceCreateInfo>(XR_TYPE_INSTANCE_CREATE_INFO);
        CopyName(l_Create.applicationInfo.applicationName, specification.ApplicationName.empty() ? std::string_view("Trinity") : specification.ApplicationName);
        CopyName(l_Create.applicationInfo.engineName, "Trinity");
        l_Create.enabledExtensionCount = 1;
        l_Create.enabledExtensionNames = &l_Binding;

        // 1.1 where the runtime has it. The engine relies on 1.0's core alone
        XrResult l_Result = XR_ERROR_API_VERSION_UNSUPPORTED;
        for (const XrVersion it_Version : { XR_API_VERSION_1_1, XR_API_VERSION_1_0 })
        {
            l_Create.applicationInfo.apiVersion = it_Version;
            l_Result = l_XR.CreateInstance(&l_Create, &m_Instance);
            if (l_Result != XR_ERROR_API_VERSION_UNSUPPORTED)
            {
                break;
            }
        }

        if (XR_FAILED(l_Result))
        {
            m_Instance = XR_NULL_HANDLE;

            return Unexpected{ std::format("the OpenXR runtime made no instance ({})", OpenXR::ToString(l_Result)) };
        }

        m_Info.APIVersion = std::format("{}.{}", XR_VERSION_MAJOR(l_Create.applicationInfo.apiVersion), XR_VERSION_MINOR(l_Create.applicationInfo.apiVersion));
        m_Info.Binding = l_Binding;
        if (const Expected<void, std::string> l_Functions = m_Loader.LoadInstanceFunctions(m_Instance); !l_Functions)
        {
            return Unexpected{ l_Functions.GetError() };
        }

        return ReadSystem();
    }

    // The headset, its views and blend modes, which an instance reads before any session
    Expected<void, std::string> OpenXRSystem::ReadSystem()
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrInstanceProperties l_Instance = OpenXR::MakeInfo<XrInstanceProperties>(XR_TYPE_INSTANCE_PROPERTIES);
        if (const XrResult l_Result = l_XR.GetInstanceProperties(m_Instance, &l_Instance); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrGetInstanceProperties failed ({})", OpenXR::ToString(l_Result)) };
        }

        m_Info.Runtime = l_Instance.runtimeName;
        m_Info.RuntimeVersion = std::format("{}.{}.{}", XR_VERSION_MAJOR(l_Instance.runtimeVersion), XR_VERSION_MINOR(l_Instance.runtimeVersion), XR_VERSION_PATCH(l_Instance.runtimeVersion));

        XrSystemGetInfo l_Get = OpenXR::MakeInfo<XrSystemGetInfo>(XR_TYPE_SYSTEM_GET_INFO);
        l_Get.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        if (const XrResult l_Result = l_XR.GetSystem(m_Instance, &l_Get, &m_System); XR_FAILED(l_Result))
        {
            if (l_Result == XR_ERROR_FORM_FACTOR_UNAVAILABLE)
            {
                return Unexpected{ std::format("no headset is connected to {}", m_Info.Runtime) };
            }

            return Unexpected{ std::format("{} has no headset ({})", m_Info.Runtime, OpenXR::ToString(l_Result)) };
        }

        XrSystemProperties l_Properties = OpenXR::MakeInfo<XrSystemProperties>(XR_TYPE_SYSTEM_PROPERTIES);
        if (const XrResult l_Result = l_XR.GetSystemProperties(m_Instance, m_System, &l_Properties); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrGetSystemProperties failed ({})", OpenXR::ToString(l_Result)) };
        }

        m_Info.System = l_Properties.systemName;
        m_Info.VendorID = l_Properties.vendorId;
        m_Info.OrientationTracking = l_Properties.trackingProperties.orientationTracking == XR_TRUE;
        m_Info.PositionTracking = l_Properties.trackingProperties.positionTracking == XR_TRUE;

        std::vector<XrViewConfigurationType> l_Configurations;
        const XrResult l_Configured = OpenXR::Enumerate(l_Configurations, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, [&](std::uint32_t capacity, std::uint32_t* count, XrViewConfigurationType* items) { return l_XR.EnumerateViewConfigurations(m_Instance, m_System, capacity, count, items); });
        if (XR_FAILED(l_Configured) || std::ranges::find(l_Configurations, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) == l_Configurations.end())
        {
            return Unexpected{ std::format("{} has no stereo view", m_Info.System) };
        }

        std::vector<XrViewConfigurationView> l_Views;
        if (const XrResult l_Result = OpenXR::Enumerate(l_Views, OpenXR::MakeInfo<XrViewConfigurationView>(XR_TYPE_VIEW_CONFIGURATION_VIEW), [&](std::uint32_t capacity, std::uint32_t* count, XrViewConfigurationView* items) { return l_XR.EnumerateViewConfigurationViews(m_Instance, m_System, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, capacity, count, items); }); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrEnumerateViewConfigurationViews failed ({})", OpenXR::ToString(l_Result)) };
        }

        for (const XrViewConfigurationView& it_View : l_Views)
        {
            m_Info.Views.push_back({ .Width = it_View.recommendedImageRectWidth, .Height = it_View.recommendedImageRectHeight, .MaxWidth = it_View.maxImageRectWidth, .MaxHeight = it_View.maxImageRectHeight, .Samples = it_View.recommendedSwapchainSampleCount, .MaxSamples = it_View.maxSwapchainSampleCount });
        }

        std::vector<XrEnvironmentBlendMode> l_Modes;
        if (const XrResult l_Result = OpenXR::Enumerate(l_Modes, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, [&](std::uint32_t capacity, std::uint32_t* count, XrEnvironmentBlendMode* items) { return l_XR.EnumerateEnvironmentBlendModes(m_Instance, m_System, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, capacity, count, items); }); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrEnumerateEnvironmentBlendModes failed ({})", OpenXR::ToString(l_Result)) };
        }

        for (const XrEnvironmentBlendMode it_Mode : l_Modes)
        {
            m_Info.BlendModes.emplace_back(GetBlendModeName(it_Mode));
        }

        m_Info.Available = true;

        return {};
    }
}