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

    // The runtime may make an sRGB image typeless, so copies use the resource's own format
    Expected<std::vector<RHI::TextureHandle>, std::string> OpenXRD3D12Graphics::WrapImages(RHI::Device& device, XrSwapchain swapchain, RHI::Format format, std::uint32_t width, std::uint32_t height)
    {
        const OpenXRFunctions& l_XR = m_Loader.GetFunctions();
        std::vector<XrSwapchainImageD3D12KHR> l_Images;
        if (const XrResult l_Result = OpenXR::Enumerate(l_Images, OpenXR::MakeInfo<XrSwapchainImageD3D12KHR>(XR_TYPE_SWAPCHAIN_IMAGE_D3D12_KHR), [&](std::uint32_t capacity, std::uint32_t* count, XrSwapchainImageD3D12KHR* items) { return l_XR.EnumerateSwapchainImages(swapchain, capacity, count, reinterpret_cast<XrSwapchainImageBaseHeader*>(items)); }); XR_FAILED(l_Result))
        {
            return Unexpected{ std::format("xrEnumerateSwapchainImages failed ({})", OpenXR::ToString(l_Result)) };
        }

        RHI::D3D12Context& l_Context = static_cast<RHI::D3D12Context&>(device);
        std::vector<RHI::TextureHandle> l_Textures;
        for (const XrSwapchainImageD3D12KHR& it_Image : l_Images)
        {
            l_Textures.push_back(l_Context.AddSwapChainBuffer(it_Image.texture, format, RHI::GetResourceDescription(it_Image.texture).Format, width, height));
        }

        return l_Textures;
    }

    void OpenXRD3D12Graphics::UnwrapImages(RHI::Device& device, std::span<const RHI::TextureHandle> textures)
    {
        RHI::D3D12Context& l_Context = static_cast<RHI::D3D12Context&>(device);
        for (const RHI::TextureHandle it_Texture : textures)
        {
            l_Context.RemoveSwapChainBuffer(it_Texture);
        }
    }
}

#endif