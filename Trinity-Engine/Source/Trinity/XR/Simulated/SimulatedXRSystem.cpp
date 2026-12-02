#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"

#if !defined(TR_DISTRIBUTION)

#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Version.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>

namespace Trinity
{
    namespace
    {
        // Quest 3's aspect, at a size lavapipe draws in reasonable time
        constexpr XRView c_View{ .Width = 960, .Height = 1024, .MaxWidth = 4096, .MaxHeight = 4096, .Samples = 1, .MaxSamples = 4 };
        // 90 Hz, as a PC headset most often runs
        constexpr std::int64_t c_DisplayPeriod = 11111111;
    }

    SimulatedXRSystem::SimulatedXRSystem()
    {
        m_Info.Available = true;
        m_Info.Simulated = true;
        m_Info.Runtime = "Trinity simulated headset";
        m_Info.RuntimeVersion = GetVersionString();
        m_Info.System = "Simulated Headset";
        m_Info.Views = { c_View, c_View };
        m_Info.BlendModes = { "Opaque" };
        m_Info.OrientationTracking = true;
        m_Info.PositionTracking = true;
    }

    Expected<void, std::string> SimulatedXRSystem::RequireDevice(RHI::DeviceSpecification&)
    {
        return {};
    }

    SimulatedXRSystem::~SimulatedXRSystem()
    {
        DestroySession();
    }

    // The eyes' images are the engine's own textures, read back as a runtime's never are
    Expected<void, std::string> SimulatedXRSystem::CreateSession(RHI::Device& device)
    {
        m_Device = &device;
        m_Info.Format = RHI::Format::Unknown;
        std::string l_Offered;
        for (const RHI::Format it_Format : c_ImageFormats)
        {
            l_Offered += std::format("{}{}", l_Offered.empty() ? "" : ", ", RHI::ToString(it_Format));
            if (m_Info.Format == RHI::Format::Unknown && device.IsFormatSupported(it_Format, RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource))
            {
                m_Info.Format = it_Format;
            }
        }

        if (m_Info.Format == RHI::Format::Unknown)
        {
            return Unexpected{ std::format("the device draws to none of {}", l_Offered) };
        }

        RHI::TextureDescription l_Description;
        l_Description.Width = c_View.Width;
        l_Description.Height = c_View.Height;
        l_Description.TextureFormat = m_Info.Format;
        l_Description.Usage = RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource;
        l_Description.OptimizedClear = false;
        l_Description.DebugName = "Simulated headset eye";
        for (Eye& it_Eye : m_Eyes)
        {
            for (RHI::TextureHandle& it_Image : it_Eye.Images)
            {
                it_Image = device.CreateTexture(l_Description);
                if (!it_Image)
                {
                    DestroySession();

                    return Unexpected{ std::string("the device made no image for the simulated headset") };
                }
            }
        }

        m_Info.BlendMode = "Opaque";
        TR_CORE_INFO("XR: image formats {}, using {}", l_Offered, RHI::ToString(m_Info.Format));
        TR_CORE_INFO("XR: blend mode {}", m_Info.BlendMode);
        SetSessionState(XRSessionState::Idle);

        return {};
    }

    void SimulatedXRSystem::DestroySession()
    {
        for (Eye& it_Eye : m_Eyes)
        {
            for (const RHI::TextureHandle it_Image : it_Eye.Images)
            {
                if (it_Image && m_Device != nullptr)
                {
                    m_Device->DestroyTexture(it_Image);
                }
            }

            it_Eye = Eye{};
        }

        m_Index = 0;
        m_Acquired = false;
        SetSessionState(XRSessionState::None);
    }

    // A state further each frame until Focused, as a runtime moves a session that shows its frames
    bool SimulatedXRSystem::Update()
    {
        if (m_State != XRSessionState::None && m_State < XRSessionState::Focused)
        {
            SetSessionState(static_cast<XRSessionState>(std::to_underlying(m_State) + 1));
        }

        if (m_State >= XRSessionState::Synchronized)
        {
            ReportDisplayPeriod(c_DisplayPeriod);
        }

        return true;
    }

    // Running from Synchronized, as a begun OpenXR session is, and shown from Visible
    XRFrame SimulatedXRSystem::BeginFrame()
    {
        XRFrame l_Frame;
        if (m_State < XRSessionState::Synchronized || m_State > XRSessionState::Focused)
        {
            return l_Frame;
        }

        l_Frame.Begun = true;
        l_Frame.Draw = m_State >= XRSessionState::Visible;
        m_Acquired = l_Frame.Draw;
        for (std::size_t it_Eye = 0; it_Eye < m_Eyes.size() && l_Frame.Draw; ++it_Eye)
        {
            const Eye& l_Eye = m_Eyes[it_Eye];
            l_Frame.Eyes[it_Eye] = { l_Eye.Images[m_Index], c_View.Width, c_View.Height, m_Info.Format, l_Eye.Drawn[m_Index] ? RHI::ResourceState::RenderTarget : RHI::ResourceState::Undefined };
        }

        return l_Frame;
    }

    // The next frame takes the next images, as a swapchain hands them out
    void SimulatedXRSystem::EndFrame(bool drawn)
    {
        if (!std::exchange(m_Acquired, false))
        {
            return;
        }

        for (Eye& it_Eye : m_Eyes)
        {
            it_Eye.Drawn[m_Index] = it_Eye.Drawn[m_Index] || drawn;
        }

        m_Index = (m_Index + 1) % c_ImageCount;
    }
}

#endif