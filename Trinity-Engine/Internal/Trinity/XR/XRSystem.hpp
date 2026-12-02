#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/Renderer/Renderer.hpp"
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

    // One headset frame, as BeginFrame leaves it
    struct XRFrame
    {
        // A begun frame is ended by EndFrame, drawn or not
        bool Begun = false;
        // The runtime shows this frame, and both eyes' images were acquired for it
        bool Draw = false;
        std::array<HeadsetEye, 2> Eyes{};
    };

    // The headset a program runs with, found before its device is made, as the runtime picks the GPU
    class XRSystem
    {
    public:
        virtual ~XRSystem() = default;

        // What the device must be, as the runtime's adapter. Before the device is made
        [[nodiscard]] virtual Expected<void, std::string> RequireDevice(RHI::DeviceSpecification& specification) = 0;
        // On the device the requirements chose. Picks the images' format and blend mode, and makes them
        [[nodiscard]] virtual Expected<void, std::string> CreateSession(RHI::Device& device) = 0;
        // Between frames, waiting for the GPU. A session made again starts from Idle
        virtual void DestroySession() = 0;
        // Once a frame: the runtime's events. False to quit
        [[nodiscard]] virtual bool Update() = 0;
        // Before the layers update. Waits for the headset while the session runs, then acquires the eyes'
        [[nodiscard]] virtual XRFrame BeginFrame() = 0;
        // After the frame's work is submitted. Drawn shows the eyes, or the frame ends with nothing in it
        virtual void EndFrame(bool drawn) = 0;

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