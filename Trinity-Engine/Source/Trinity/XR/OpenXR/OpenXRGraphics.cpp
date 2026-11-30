#include "Trinity/XR/OpenXR/OpenXRGraphics.hpp"

#if defined(TR_RHI_D3D12)
#include "Trinity/XR/OpenXR/OpenXRD3D12.hpp"
#endif

#include <format>

namespace Trinity
{
    Expected<Scope<OpenXRGraphics>, std::string> CreateOpenXRGraphics(GraphicsAPI api, [[maybe_unused]] const OpenXRLoader& loader, [[maybe_unused]] XrInstance instance, [[maybe_unused]] XrSystemId system)
    {
#if defined(TR_RHI_D3D12)
        if (api == GraphicsAPI::D3D12)
        {
            return Scope<OpenXRGraphics>(CreateScope<OpenXRD3D12Graphics>(loader, instance, system));
        }
#endif

        if (api == GraphicsAPI::Vulkan)
        {
            return Unexpected{ std::string("OpenXR sessions run on D3D12 only for now") };
        }

        return Unexpected{ std::format("OpenXR has no graphics binding for {}", ToString(api)) };
    }
}