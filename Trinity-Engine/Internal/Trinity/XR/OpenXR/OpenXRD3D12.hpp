#pragma once

#if defined(TR_RHI_D3D12)

#include "Trinity/RHI/D3D12/D3D12Headers.hpp"
#include "Trinity/XR/OpenXR/OpenXRGraphics.hpp"

#define XR_USE_GRAPHICS_API_D3D12
#include <openxr/openxr_platform.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Trinity
{
    // The runtime names its adapter by LUID, the session draws through the device's graphics queue,
    // and each swapchain image comes in as a swap chain buffer does: no allocation, one view
    class OpenXRD3D12Graphics final : public OpenXRGraphics
    {
    public:
        OpenXRD3D12Graphics(const OpenXRLoader& loader, XrInstance instance, XrSystemId system);

        [[nodiscard]] Expected<void, std::string> Require(RHI::DeviceSpecification& specification) override;
        [[nodiscard]] Expected<const void*, std::string> Bind(RHI::Device& device) override;
        [[nodiscard]] std::int64_t ToNativeFormat(RHI::Format format) const override;
        [[nodiscard]] Expected<std::vector<RHI::TextureHandle>, std::string> WrapImages(RHI::Device& device, XrSwapchain swapchain, RHI::Format format, std::uint32_t width, std::uint32_t height) override;
        void UnwrapImages(RHI::Device& device, std::span<const RHI::TextureHandle> textures) override;

    private:
        const OpenXRLoader& m_Loader;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_System = XR_NULL_SYSTEM_ID;
        XrGraphicsBindingD3D12KHR m_Binding{};
    };
}

#endif