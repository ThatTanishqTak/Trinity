#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/RHI/Device.hpp"
#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"

#include <cstdint>
#include <string>

namespace Trinity
{
    // What one graphics API needs between OpenXR and the RHI: the device's requirements and its binding
    class OpenXRGraphics
    {
    public:
        virtual ~OpenXRGraphics() = default;

        // The runtime's adapter and limits. OpenXR also refuses a session until they were asked for
        [[nodiscard]] virtual Expected<void, std::string> Require(RHI::DeviceSpecification& specification) = 0;
        // Chained into xrCreateSession, and kept alive by this object
        [[nodiscard]] virtual Expected<const void*, std::string> Bind(RHI::Device& device) = 0;
        // As the runtime numbers swapchain formats, 0 where the API has none for it
        [[nodiscard]] virtual std::int64_t ToNativeFormat(RHI::Format format) const = 0;
    };

    // Fails with why when this build or this version has no session for the API
    [[nodiscard]] Expected<Scope<OpenXRGraphics>, std::string> CreateOpenXRGraphics(GraphicsAPI api, const OpenXRLoader& loader, XrInstance instance, XrSystemId system);
}