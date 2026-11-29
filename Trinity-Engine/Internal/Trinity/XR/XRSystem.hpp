#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/XR/XRTypes.hpp"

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

        [[nodiscard]] const XRInfo& GetInfo() const { return m_Info; }

    protected:
        XRInfo m_Info;
    };

    // The simulated headset under xr.simulate outside Distribution, else OpenXR's. Main thread only
    [[nodiscard]] Expected<Scope<XRSystem>, std::string> CreateXRSystem(const XRSystemSpecification& specification);
}