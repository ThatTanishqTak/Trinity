#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/RHI/Device.hpp"
#include "Trinity/XR/XRTypes.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace Trinity
{
    struct XRSystemSpecification
    {
        // The device's, whose graphics binding the runtime must offer
        GraphicsAPI API = GraphicsAPI::None;
        std::string_view ApplicationName;
    };

    // The headset a program runs with, found before its device is made, as the runtime picks the GPU
    class XRSystem
    {
    public:
        virtual ~XRSystem() = default;

        // What the device must be, as the runtime's adapter. Before the device is made
        [[nodiscard]] virtual Expected<void, std::string> RequireDevice(RHI::DeviceSpecification& specification) = 0;
        // On the device the requirements chose. Picks the images' format and the blend mode
        [[nodiscard]] virtual Expected<void, std::string> CreateSession(RHI::Device& device) = 0;
        // Once a frame: the runtime's events, then an empty frame while the session runs. False to quit
        [[nodiscard]] virtual bool Update() = 0;

        [[nodiscard]] const XRInfo& GetInfo() const { return m_Info; }
        [[nodiscard]] XRSessionState GetSessionState() const { return m_State; }

    protected:
        // sRGB first, so the images encode what the renderer writes in linear light
        static constexpr std::array<RHI::Format, 4> c_ImageFormats{ RHI::Format::RGBA8Srgb, RHI::Format::BGRA8Srgb, RHI::Format::RGBA8Unorm, RHI::Format::BGRA8Unorm };

        void SetSessionState(XRSessionState state);
        // Logged once, from the first frame the runtime times
        void ReportDisplayPeriod(std::int64_t nanoseconds);

        XRInfo m_Info;
        XRSessionState m_State = XRSessionState::None;
        bool m_PeriodReported = false;
    };

    // The simulated headset under xr.simulate outside Distribution, else OpenXR's. Main thread only
    [[nodiscard]] Expected<Scope<XRSystem>, std::string> CreateXRSystem(const XRSystemSpecification& specification);
}