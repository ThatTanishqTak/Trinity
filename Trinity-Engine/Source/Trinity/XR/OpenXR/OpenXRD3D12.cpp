#include "Trinity/XR/OpenXR/OpenXRD3D12.hpp"

#if defined(TR_RHI_D3D12)

#include "Trinity/RHI/D3D12/D3D12Context.hpp"
#include "Trinity/RHI/D3D12/D3D12Utilities.hpp"
#include "Trinity/XR/OpenXR/OpenXRUtilities.hpp"

#include <format>

namespace Trinity
{
    OpenXRD3D12Graphics::OpenXRD3D12Graphics(const OpenXRLoader& loader, XrInstance instance, XrSystemId system) : m_Loader(loader), m_Instance(instance), m_System(system)
    {

    }

    Expected<void, std::string> OpenXRD3D12Graphics::Require(RHI::DeviceSpecification& specification)
    {
        PFN_xrVoidFunction l_Function = nullptr;
        if (XR_FAILED(m_Loader.GetFunctions().GetInstanceProcAddr(m_Instance, "xrGetD3D12GraphicsRequirementsKHR", &l_Function)) || l_Function == nullptr)
        {
            return Unexpected{ std::string("the OpenXR runtime has no xrGetD3D12GraphicsRequirementsKHR") };
        }

        XrGraphicsRequirementsD3D12KHR l_Requirements = OpenXR::MakeInfo<XrGraphicsRequirementsD3D12KHR>(XR_TYPE_GRAPHICS_REQUIREMENTS_D3D12_KHR);
        if (const XrResult l_Result = reinterpret_cast<PFN_xrGetD3D12GraphicsRequirementsKHR>(l_Function)(m_Instance, m_System, &l_Requirements); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrGetD3D12GraphicsRequirementsKHR failed ({})", OpenXR::ToString(l_Result)) };
        }

        specification.AdapterLUID = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(l_Requirements.adapterLuid.HighPart)) << 32) | l_Requirements.adapterLuid.LowPart;
        specification.MinimumFeatureLevel = static_cast<std::uint32_t>(l_Requirements.minFeatureLevel);

        return {};
    }

    Expected<const void*, std::string> OpenXRD3D12Graphics::Bind(RHI::Device& device)
    {
        if (device.GetInfo().API != GraphicsAPI::D3D12)
        {
            return Unexpected{ std::format("the device is {}, not D3D12", ToString(device.GetInfo().API)) };
        }

        const RHI::D3D12Context& l_Context = static_cast<const RHI::D3D12Context&>(device);
        m_Binding = OpenXR::MakeInfo<XrGraphicsBindingD3D12KHR>(XR_TYPE_GRAPHICS_BINDING_D3D12_KHR);
        m_Binding.device = l_Context.GetDeviceHandle();
        m_Binding.queue = l_Context.GetQueue();

        return static_cast<const void*>(&m_Binding);
    }

    std::int64_t OpenXRD3D12Graphics::ToNativeFormat(RHI::Format format) const
    {
        return static_cast<std::int64_t>(RHI::ToDXGIFormat(format));
    }
}

#endif