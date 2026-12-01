#include "Trinity/XR/OpenXR/OpenXRSystem.hpp"

#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Memory.hpp"
#include "Trinity/Core/Platform.hpp"
#include "Trinity/XR/OpenXR/OpenXRUtilities.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Trinity
{
    namespace
    {
        // How long a session may wait in Idle before the log says so, once for each wait
        constexpr std::chrono::seconds c_IdleWarning{ 10 };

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

        // The engine's name for a runtime's format, or its number where the engine has none
        std::string GetFormatName(const OpenXRGraphics& graphics, std::int64_t format)
        {
            for (std::uint8_t it_Format = 1; it_Format <= std::to_underlying(RHI::Format::BC7Srgb); ++it_Format)
            {
                if (graphics.ToNativeFormat(static_cast<RHI::Format>(it_Format)) == format)
                {
                    return std::string(RHI::ToString(static_cast<RHI::Format>(it_Format)));
                }
            }

            return std::to_string(format);
        }

        // Numbered as OpenXR numbers them, from Idle to Exiting
        XRSessionState ToSessionState(XrSessionState state)
        {
            const bool l_Known = state >= XR_SESSION_STATE_IDLE && state <= XR_SESSION_STATE_EXITING;

            return l_Known ? static_cast<XRSessionState>(state) : XRSessionState::None;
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
        DestroySession();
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

        if (l_Modes.empty())
        {
            return Unexpected{ std::format("{} has no blend mode", m_Info.System) };
        }

        // Opaque where offered, as the engine draws every pixel of its frames
        m_BlendMode = std::ranges::find(l_Modes, XR_ENVIRONMENT_BLEND_MODE_OPAQUE) != l_Modes.end() ? XR_ENVIRONMENT_BLEND_MODE_OPAQUE : l_Modes.front();
        m_Info.Available = true;

        return {};
    }

    Expected<void, std::string> OpenXRSystem::RequireDevice(RHI::DeviceSpecification& specification)
    {
        Expected<Scope<OpenXRGraphics>, std::string> l_Graphics = CreateOpenXRGraphics(specification.API, m_Loader, m_Instance, m_System);
        if (!l_Graphics)
        {
            return Unexpected{ l_Graphics.GetError() };
        }

        m_Graphics = std::move(*l_Graphics);

        return m_Graphics->Require(specification);
    }

    Expected<void, std::string> OpenXRSystem::CreateSession(RHI::Device& device)
    {
        if (!m_Graphics)
        {
            return Unexpected{ std::string("the runtime's requirements were not asked for") };
        }

        const Expected<const void*, std::string> l_Binding = m_Graphics->Bind(device);
        if (!l_Binding)
        {
            return Unexpected{ l_Binding.GetError() };
        }

        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrSessionCreateInfo l_Create = OpenXR::MakeInfo<XrSessionCreateInfo>(XR_TYPE_SESSION_CREATE_INFO);
        l_Create.next = *l_Binding;
        l_Create.systemId = m_System;
        if (const XrResult l_Result = l_XR.CreateSession(m_Instance, &l_Create, &m_Session); XR_FAILED(l_Result))
        {
            m_Session = XR_NULL_HANDLE;

            return Unexpected{ std::format("the OpenXR runtime made no session ({})", OpenXR::ToString(l_Result)) };
        }

        std::vector<std::int64_t> l_Formats;
        if (const XrResult l_Result = OpenXR::Enumerate(l_Formats, std::int64_t{ 0 }, [&](std::uint32_t capacity, std::uint32_t* count, std::int64_t* items) { return l_XR.EnumerateSwapchainFormats(m_Session, capacity, count, items); }); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrEnumerateSwapchainFormats failed ({})", OpenXR::ToString(l_Result)) };
        }

        std::string l_Offered;
        for (const std::int64_t it_Format : l_Formats)
        {
            l_Offered += std::format("{}{}", l_Offered.empty() ? "" : ", ", GetFormatName(*m_Graphics, it_Format));
        }

        // The engine's order, not the runtime's, as only some formats suit what the renderer writes
        for (const RHI::Format it_Format : c_ImageFormats)
        {
            if (device.IsFormatSupported(it_Format, RHI::TextureUsage::RenderTarget) && std::ranges::find(l_Formats, m_Graphics->ToNativeFormat(it_Format)) != l_Formats.end())
            {
                m_Info.Format = RHI::ToString(it_Format);

                break;
            }
        }

        if (m_Info.Format.empty())
        {
            return Unexpected{ std::format("the OpenXR runtime offers no image format the engine draws to: {}", l_Offered) };
        }

        m_Info.BlendMode = GetBlendModeName(m_BlendMode);
        TR_CORE_INFO("XR: image formats {}, using {}", l_Offered, m_Info.Format);
        TR_CORE_INFO("XR: blend mode {}", m_Info.BlendMode);
        SetSessionState(XRSessionState::Idle);

        return {};
    }

    bool OpenXRSystem::Update()
    {
        if (m_Lost)
        {
            return true;
        }

        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrEventDataBuffer l_Event = OpenXR::MakeInfo<XrEventDataBuffer>(XR_TYPE_EVENT_DATA_BUFFER);
        while (true)
        {
            const XrResult l_Polled = l_XR.PollEvent(m_Instance, &l_Event);
            if (l_Polled != XR_SUCCESS)
            {
                if (XR_FAILED(l_Polled) && !m_PollFailed)
                {
                    m_PollFailed = true;
                    TR_CORE_ERROR("XR: xrPollEvent failed ({}). Later failures are not logged", OpenXR::ToString(l_Polled));
                }

                break;
            }

            if (l_Event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            {
                OnSessionStateChanged(reinterpret_cast<const XrEventDataSessionStateChanged&>(l_Event).state);
            }
            else if (l_Event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING)
            {
                TR_CORE_WARN("XR: the OpenXR runtime is going away, so the headset stops");
                DestroySession();
                m_Lost = true;

                return true;
            }
            else if (l_Event.type == XR_TYPE_EVENT_DATA_EVENTS_LOST)
            {
                TR_CORE_WARN("XR: the runtime dropped {} event(s) the engine read too late", reinterpret_cast<const XrEventDataEventsLost&>(l_Event).lostEventCount);
            }
            else
            {
                TR_CORE_INFO("XR: the runtime sent {}, which the engine does not use yet", OpenXR::ToString(l_Event.type));
            }

            l_Event = OpenXR::MakeInfo<XrEventDataBuffer>(XR_TYPE_EVENT_DATA_BUFFER);
        }

        // A runtime leaves a session Idle while it will not show it, as with the headset off or asleep
        const auto l_Now = std::chrono::steady_clock::now();
        if (m_State != m_WatchedState)
        {
            m_WatchedState = m_State;
            m_StateSince = l_Now;
            m_IdleReported = false;
        }
        else if (m_State == XRSessionState::Idle && !m_IdleReported && l_Now - m_StateSince >= c_IdleWarning)
        {
            m_IdleReported = true;
            TR_CORE_WARN("XR: the session is still Idle after {} s, as the runtime has not readied it", c_IdleWarning.count());
        }

        if (m_Running)
        {
            RunEmptyFrame();
        }

        return !m_Exiting;
    }

    void OpenXRSystem::OnSessionStateChanged(XrSessionState state)
    {
        SetSessionState(ToSessionState(state));

        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        if (state == XR_SESSION_STATE_READY)
        {
            XrSessionBeginInfo l_Begin = OpenXR::MakeInfo<XrSessionBeginInfo>(XR_TYPE_SESSION_BEGIN_INFO);
            l_Begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            const XrResult l_Result = l_XR.BeginSession(m_Session, &l_Begin);
            m_Running = XR_SUCCEEDED(l_Result);
            if (!m_Running)
            {
                TR_CORE_ERROR("XR: xrBeginSession failed ({})", OpenXR::ToString(l_Result));
            }
        }
        else if (state == XR_SESSION_STATE_STOPPING)
        {
            m_Running = false;
            if (const XrResult l_Result = l_XR.EndSession(m_Session); XR_FAILED(l_Result))
            {
                TR_CORE_ERROR("XR: xrEndSession failed ({})", OpenXR::ToString(l_Result));
            }
        }
        else if (state == XR_SESSION_STATE_EXITING)
        {
            // The person quit from the runtime's menu, so the program quits too
            m_Running = false;
            m_Exiting = true;
        }
        else if (state == XR_SESSION_STATE_LOSS_PENDING)
        {
            TR_CORE_WARN("XR: the OpenXR runtime lost the session, so the headset stops");
            DestroySession();
        }
    }

    // Begun and ended at once with no layers, which keeps the session running until frames have images
    void OpenXRSystem::RunEmptyFrame()
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrFrameWaitInfo l_Wait = OpenXR::MakeInfo<XrFrameWaitInfo>(XR_TYPE_FRAME_WAIT_INFO);
        XrFrameState l_Frame = OpenXR::MakeInfo<XrFrameState>(XR_TYPE_FRAME_STATE);
        XrResult l_Result = l_XR.WaitFrame(m_Session, &l_Wait, &l_Frame);
        if (XR_SUCCEEDED(l_Result))
        {
            ReportDisplayPeriod(l_Frame.predictedDisplayPeriod);
            XrFrameBeginInfo l_Begin = OpenXR::MakeInfo<XrFrameBeginInfo>(XR_TYPE_FRAME_BEGIN_INFO);
            l_Result = l_XR.BeginFrame(m_Session, &l_Begin);
        }

        // XR_FRAME_DISCARDED says the frame before was dropped, but this one has begun all the same
        if (XR_SUCCEEDED(l_Result))
        {
            XrFrameEndInfo l_End = OpenXR::MakeInfo<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
            l_End.displayTime = l_Frame.predictedDisplayTime;
            l_End.environmentBlendMode = m_BlendMode;
            l_Result = l_XR.EndFrame(m_Session, &l_End);
        }

        if (XR_FAILED(l_Result) && !m_FrameFailed)
        {
            m_FrameFailed = true;
            TR_CORE_ERROR("XR: a frame failed ({}). Later failures are not logged", OpenXR::ToString(l_Result));
        }
    }

    void OpenXRSystem::DestroySession()
    {
        if (m_Session != XR_NULL_HANDLE)
        {
            m_Loader.GetFunctions().DestroySession(m_Session);
            m_Session = XR_NULL_HANDLE;
        }

        m_Running = false;
        SetSessionState(XRSessionState::None);
    }
}