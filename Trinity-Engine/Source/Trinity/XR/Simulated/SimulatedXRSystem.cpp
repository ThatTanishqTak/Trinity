#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"

#if !defined(TR_DISTRIBUTION)

#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Version.hpp"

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

    Expected<void, std::string> SimulatedXRSystem::CreateSession(RHI::Device& device)
    {
        std::string l_Offered;
        for (const RHI::Format it_Format : c_ImageFormats)
        {
            l_Offered += std::format("{}{}", l_Offered.empty() ? "" : ", ", RHI::ToString(it_Format));
            if (m_Info.Format.empty() && device.IsFormatSupported(it_Format, RHI::TextureUsage::RenderTarget))
            {
                m_Info.Format = RHI::ToString(it_Format);
            }
        }

        if (m_Info.Format.empty())
        {
            return Unexpected{ std::format("the device draws to none of {}", l_Offered) };
        }

        m_Info.BlendMode = "Opaque";
        TR_CORE_INFO("XR: image formats {}, using {}", l_Offered, m_Info.Format);
        TR_CORE_INFO("XR: blend mode {}", m_Info.BlendMode);
        SetSessionState(XRSessionState::Idle);

        return {};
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
}

#endif