#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/RHI/Device.hpp"
#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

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
        // Each of a swapchain's images as a texture the device draws to, in the runtime's order
        [[nodiscard]] virtual Expected<std::vector<RHI::TextureHandle>, std::string> WrapImages(RHI::Device& device, XrSwapchain swapchain, RHI::Format format, std::uint32_t width, std::uint32_t height) = 0;
        // Once the device is idle, before the swapchain is destroyed, as its views go at once
        virtual void UnwrapImages(RHI::Device& device, std::span<const RHI::TextureHandle> textures) = 0;
    };

    // Fails with why when this build or this version has no session for the API
    [[nodiscard]] Expected<Scope<OpenXRGraphics>, std::string> CreateOpenXRGraphics(GraphicsAPI api, const OpenXRLoader& loader, XrInstance instance, XrSystemId system);
}