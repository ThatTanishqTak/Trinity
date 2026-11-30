#pragma once

#if defined(TR_RHI_D3D12)

#include "Trinity/RHI/D3D12/D3D12Headers.hpp"
#include "Trinity/XR/OpenXR/OpenXRGraphics.hpp"

#define XR_USE_GRAPHICS_API_D3D12
#include <openxr/openxr_platform.h>

#include <cstdint>
#include <string>

namespace Trinity
{
    // The runtime names its adapter by LUID, and the session draws through the device's graphics queue
    class OpenXRD3D12Graphics final : public OpenXRGraphics
    {
    public:
        OpenXRD3D12Graphics(const OpenXRLoader& loader, XrInstance instance, XrSystemId system);

        [[nodiscard]] Expected<void, std::string> Require(RHI::DeviceSpecification& specification) override;
        [[nodiscard]] Expected<const void*, std::string> Bind(RHI::Device& device) override;
        [[nodiscard]] std::int64_t ToNativeFormat(RHI::Format format) const override;

    private:
        const OpenXRLoader& m_Loader;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_System = XR_NULL_SYSTEM_ID;
        XrGraphicsBindingD3D12KHR m_Binding{};
    };
}

#endif