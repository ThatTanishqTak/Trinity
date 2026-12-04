#include "Trinity/XR/OpenXR/OpenXRSystem.hpp"

#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Memory.hpp"
#include "Trinity/Core/Platform.hpp"
#include "Trinity/XR/OpenXR/OpenXRUtilities.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <initializer_list>
#include <span>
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
        // A wait for an eye's image that times out is made again, up to a second in all
        constexpr XrDuration c_ImageWait = 100'000'000;
        constexpr std::uint32_t c_ImageWaits = 10;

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

        m_Device = &device;
        m_Info.Format = RHI::Format::Unknown;
        m_Running = false;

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
            if (device.IsFormatSupported(it_Format, RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource) && std::ranges::find(l_Formats, m_Graphics->ToNativeFormat(it_Format)) != l_Formats.end())
            {
                m_Info.Format = it_Format;

                break;
            }
        }

        if (m_Info.Format == RHI::Format::Unknown)
        {
            return Unexpected{ std::format("the OpenXR runtime offers no image format the engine draws to: {}", l_Offered) };
        }

        m_Info.BlendMode = GetBlendModeName(m_BlendMode);
        TR_CORE_INFO("XR: image formats {}, using {}", l_Offered, RHI::ToString(m_Info.Format));
        TR_CORE_INFO("XR: blend mode {}", m_Info.BlendMode);
        if (const Expected<void, std::string> l_Eyes = CreateEyes(device); !l_Eyes)
        {
            return l_Eyes;
        }

        SetSessionState(XRSessionState::Idle);

        return {};
    }

    // Local space, then a swapchain per eye at the size the runtime recommends, each image a texture
    Expected<void, std::string> OpenXRSystem::CreateEyes(RHI::Device& device)
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrReferenceSpaceCreateInfo l_Space = OpenXR::MakeInfo<XrReferenceSpaceCreateInfo>(XR_TYPE_REFERENCE_SPACE_CREATE_INFO);
        l_Space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        l_Space.poseInReferenceSpace.orientation.w = 1.0f;
        if (const XrResult l_Result = l_XR.CreateReferenceSpace(m_Session, &l_Space, &m_Space); XR_FAILED(l_Result))
        {
            m_Space = XR_NULL_HANDLE;

            return Unexpected{ std::format("xrCreateReferenceSpace failed ({})", OpenXR::ToString(l_Result)) };
        }

        if (m_Info.Views.size() != m_Eyes.size())
        {
            return Unexpected{ std::format("{} has {} views, not one per eye", m_Info.System, m_Info.Views.size()) };
        }

        for (std::size_t it_Eye = 0; it_Eye < m_Eyes.size(); ++it_Eye)
        {
            Eye& l_Eye = m_Eyes[it_Eye];
            l_Eye.Width = m_Info.Views[it_Eye].Width;
            l_Eye.Height = m_Info.Views[it_Eye].Height;

            XrSwapchainCreateInfo l_Create = OpenXR::MakeInfo<XrSwapchainCreateInfo>(XR_TYPE_SWAPCHAIN_CREATE_INFO);
            l_Create.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
            l_Create.format = m_Graphics->ToNativeFormat(m_Info.Format);
            l_Create.sampleCount = 1;
            l_Create.width = l_Eye.Width;
            l_Create.height = l_Eye.Height;
            l_Create.faceCount = 1;
            l_Create.arraySize = 1;
            l_Create.mipCount = 1;
            if (const XrResult l_Result = l_XR.CreateSwapchain(m_Session, &l_Create, &l_Eye.Swapchain); XR_FAILED(l_Result))
            {
                l_Eye.Swapchain = XR_NULL_HANDLE;

                return Unexpected{ std::format("xrCreateSwapchain failed ({})", OpenXR::ToString(l_Result)) };
            }

            Expected<std::vector<RHI::TextureHandle>, std::string> l_Images = m_Graphics->WrapImages(device, l_Eye.Swapchain, m_Info.Format, l_Eye.Width, l_Eye.Height);
            if (!l_Images)
            {
                return Unexpected{ l_Images.GetError() };
            }

            l_Eye.Images = std::move(*l_Images);
        }

        TR_CORE_INFO("XR: a swapchain of {} {}x{} image(s) for each eye", m_Eyes[0].Images.size(), m_Eyes[0].Width, m_Eyes[0].Height);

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

    // Waited for and begun while the session runs. A frame not shown still ends, with nothing in it
    XRFrame OpenXRSystem::OnBeginFrame()
    {
        XRFrame l_Frame;
        if (!m_Running)
        {
            return l_Frame;
        }

        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        XrFrameWaitInfo l_Wait = OpenXR::MakeInfo<XrFrameWaitInfo>(XR_TYPE_FRAME_WAIT_INFO);
        XrFrameState l_State = OpenXR::MakeInfo<XrFrameState>(XR_TYPE_FRAME_STATE);
        if (const XrResult l_Result = l_XR.WaitFrame(m_Session, &l_Wait, &l_State); XR_FAILED(l_Result))
        {
            ReportFrameFailure("xrWaitFrame", l_Result);

            return l_Frame;
        }

        ReportDisplayPeriod(l_State.predictedDisplayPeriod);
        m_DisplayTime = l_State.predictedDisplayTime;

        // XR_FRAME_DISCARDED says the frame before was dropped, but this one has begun all the same
        XrFrameBeginInfo l_Begin = OpenXR::MakeInfo<XrFrameBeginInfo>(XR_TYPE_FRAME_BEGIN_INFO);
        if (const XrResult l_Result = l_XR.BeginFrame(m_Session, &l_Begin); XR_FAILED(l_Result))
        {
            ReportFrameFailure("xrBeginFrame", l_Result);

            return l_Frame;
        }

        l_Frame.Begun = true;
        if (l_State.shouldRender != XR_TRUE)
        {
            return l_Frame;
        }

        for (std::size_t it_Eye = 0; it_Eye < m_Eyes.size(); ++it_Eye)
        {
            Eye& l_Eye = m_Eyes[it_Eye];
            if (!AcquireImage(l_Eye))
            {
                return l_Frame;
            }

            l_Frame.Eyes[it_Eye] = { l_Eye.Images[l_Eye.Index], l_Eye.Width, l_Eye.Height, m_Info.Format, RHI::ResourceState::RenderTarget };
        }

        l_Frame.Draw = true;

        return l_Frame;
    }

    // At the time the frame is shown, in local space, as the projection layer gives them back. Without
    // a valid orientation nothing is drawn
    bool OpenXRSystem::LocateEyes(std::span<HeadsetEye> eyes)
    {
        XrViewLocateInfo l_Locate = OpenXR::MakeInfo<XrViewLocateInfo>(XR_TYPE_VIEW_LOCATE_INFO);
        l_Locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        l_Locate.displayTime = m_DisplayTime;
        l_Locate.space = m_Space;

        XrViewState l_State = OpenXR::MakeInfo<XrViewState>(XR_TYPE_VIEW_STATE);
        m_Views.fill(OpenXR::MakeInfo<XrView>(XR_TYPE_VIEW));
        std::uint32_t l_Count = 0;
        const XrResult l_Result = m_Loader.GetFunctions().LocateViews(m_Session, &l_Locate, &l_State, static_cast<std::uint32_t>(m_Views.size()), &l_Count, m_Views.data());
        if (XR_FAILED(l_Result))
        {
            ReportFrameFailure("xrLocateViews", l_Result);

            return false;
        }

        if (l_Count != m_Views.size() || (l_State.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0)
        {
            return false;
        }

        for (std::size_t it_Eye = 0; it_Eye < std::min(eyes.size(), m_Views.size()); ++it_Eye)
        {
            const XrPosef& l_Pose = m_Views[it_Eye].pose;
            const XrFovf& l_Fov = m_Views[it_Eye].fov;
            const glm::quat l_Orientation(l_Pose.orientation.w, l_Pose.orientation.x, l_Pose.orientation.y, l_Pose.orientation.z);
            eyes[it_Eye].Pose = glm::translate(glm::mat4(1.0f), glm::vec3(l_Pose.position.x, l_Pose.position.y, l_Pose.position.z)) * glm::mat4_cast(l_Orientation);
            eyes[it_Eye].Tangents = glm::vec4(std::tan(l_Fov.angleLeft), std::tan(l_Fov.angleRight), std::tan(l_Fov.angleUp), std::tan(l_Fov.angleDown));
        }

        return true;
    }

    // An image whose wait failed or kept timing out stays acquired, and is waited for again next frame
    bool OpenXRSystem::AcquireImage(Eye& eye)
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        if (!eye.Acquired)
        {
            const XrSwapchainImageAcquireInfo l_Acquire = OpenXR::MakeInfo<XrSwapchainImageAcquireInfo>(XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO);
            if (const XrResult l_Result = l_XR.AcquireSwapchainImage(eye.Swapchain, &l_Acquire, &eye.Index); XR_FAILED(l_Result))
            {
                ReportFrameFailure("xrAcquireSwapchainImage", l_Result);

                return false;
            }

            eye.Acquired = true;
        }

        XrSwapchainImageWaitInfo l_Wait = OpenXR::MakeInfo<XrSwapchainImageWaitInfo>(XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO);
        l_Wait.timeout = c_ImageWait;
        XrResult l_Result = XR_TIMEOUT_EXPIRED;
        for (std::uint32_t it_Wait = 0; it_Wait < c_ImageWaits && l_Result == XR_TIMEOUT_EXPIRED; ++it_Wait)
        {
            l_Result = l_XR.WaitSwapchainImage(eye.Swapchain, &l_Wait);
            m_Frames.ImageWaitTimeouts += l_Result == XR_TIMEOUT_EXPIRED ? 1 : 0;
        }

        if (l_Result == XR_TIMEOUT_EXPIRED)
        {
            if (!std::exchange(m_ImageWaitReported, true))
            {
                TR_CORE_WARN("XR: an eye's image was not ready after {} ms, so the frame shows nothing", c_ImageWait * c_ImageWaits / 1'000'000);
            }

            return false;
        }

        if (l_Result != XR_SUCCESS)
        {
            ReportFrameFailure("xrWaitSwapchainImage", l_Result);

            return false;
        }

        eye.Waited = true;

        return eye.Index < eye.Images.size();
    }

    // The images go back after the work drawing them is submitted, which the runtime waits for
    bool OpenXRSystem::OnEndFrame(bool drawn)
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        for (Eye& it_Eye : m_Eyes)
        {
            if (!it_Eye.Waited)
            {
                continue;
            }

            const XrSwapchainImageReleaseInfo l_Release = OpenXR::MakeInfo<XrSwapchainImageReleaseInfo>(XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO);
            if (const XrResult l_Result = l_XR.ReleaseSwapchainImage(it_Eye.Swapchain, &l_Release); XR_FAILED(l_Result))
            {
                ReportFrameFailure("xrReleaseSwapchainImage", l_Result);
            }

            it_Eye.Acquired = false;
            it_Eye.Waited = false;
        }

        // The poses as located, in the runtime's space, which the runtime reprojects from
        std::array<XrCompositionLayerProjectionView, 2> l_Views{};
        for (std::size_t it_Eye = 0; it_Eye < l_Views.size(); ++it_Eye)
        {
            l_Views[it_Eye] = OpenXR::MakeInfo<XrCompositionLayerProjectionView>(XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW);
            l_Views[it_Eye].pose = m_Views[it_Eye].pose;
            l_Views[it_Eye].fov = m_Views[it_Eye].fov;
            l_Views[it_Eye].subImage.swapchain = m_Eyes[it_Eye].Swapchain;
            l_Views[it_Eye].subImage.imageRect.extent = { static_cast<std::int32_t>(m_Eyes[it_Eye].Width), static_cast<std::int32_t>(m_Eyes[it_Eye].Height) };
        }

        XrCompositionLayerProjection l_Projection = OpenXR::MakeInfo<XrCompositionLayerProjection>(XR_TYPE_COMPOSITION_LAYER_PROJECTION);
        l_Projection.space = m_Space;
        l_Projection.viewCount = static_cast<std::uint32_t>(l_Views.size());
        l_Projection.views = l_Views.data();
        const XrCompositionLayerBaseHeader* l_Layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&l_Projection);

        XrFrameEndInfo l_End = OpenXR::MakeInfo<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
        l_End.displayTime = m_DisplayTime;
        l_End.environmentBlendMode = m_BlendMode;
        l_End.layerCount = drawn ? 1 : 0;
        l_End.layers = drawn ? &l_Layer : nullptr;
        if (const XrResult l_Result = l_XR.EndFrame(m_Session, &l_End); XR_FAILED(l_Result))
        {
            ReportFrameFailure("xrEndFrame", l_Result);

            return false;
        }

        return true;
    }

    void OpenXRSystem::ReportFrameFailure(std::string_view call, XrResult result)
    {
        if (!m_FrameFailed)
        {
            m_FrameFailed = true;
            TR_CORE_ERROR("XR: {} failed ({}). Later frame failures are not logged", call, OpenXR::ToString(result));
        }
    }

    // The textures' views go at once, so the GPU must be done with the images first
    void OpenXRSystem::DestroySession()
    {
        ReportFrames();
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        if (m_Device != nullptr && std::ranges::any_of(m_Eyes, [](const Eye& eye) { return !eye.Images.empty(); }))
        {
            m_Device->WaitIdle();
        }

        for (Eye& it_Eye : m_Eyes)
        {
            if (m_Graphics && m_Device != nullptr)
            {
                m_Graphics->UnwrapImages(*m_Device, it_Eye.Images);
            }

            if (it_Eye.Swapchain != XR_NULL_HANDLE)
            {
                l_XR.DestroySwapchain(it_Eye.Swapchain);
            }

            it_Eye = Eye{};
        }

        if (m_Space != XR_NULL_HANDLE)
        {
            l_XR.DestroySpace(m_Space);
            m_Space = XR_NULL_HANDLE;
        }

        if (m_Session != XR_NULL_HANDLE)
        {
            l_XR.DestroySession(m_Session);
            m_Session = XR_NULL_HANDLE;
        }

        m_Running = false;
        SetSessionState(XRSessionState::None);
    }
}