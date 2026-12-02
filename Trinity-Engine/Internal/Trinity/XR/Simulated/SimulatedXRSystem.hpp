#pragma once

#if !defined(TR_DISTRIBUTION)

#include "Trinity/XR/XRSystem.hpp"

#include <array>
#include <cstdint>

namespace Trinity
{
    // A headset with fixed views and no runtime, for checks without one. Not in Distribution
    class SimulatedXRSystem final : public XRSystem
    {
    public:
        SimulatedXRSystem();
        ~SimulatedXRSystem() override;

        SimulatedXRSystem(const SimulatedXRSystem&) = delete;
        SimulatedXRSystem& operator=(const SimulatedXRSystem&) = delete;

        [[nodiscard]] Expected<void, std::string> RequireDevice(RHI::DeviceSpecification& specification) override;
        [[nodiscard]] Expected<void, std::string> CreateSession(RHI::Device& device) override;
        void DestroySession() override;
        [[nodiscard]] bool Update() override;
        [[nodiscard]] XRFrame BeginFrame() override;
        void EndFrame(bool drawn) override;

    private:
        // As many as a runtime's swapchain most often holds, used in turn
        static constexpr std::uint32_t c_ImageCount = 3;

        // Each eye's images, and whether each was drawn, so the first use comes from Undefined
        struct Eye
        {
            std::array<RHI::TextureHandle, c_ImageCount> Images{};
            std::array<bool, c_ImageCount> Drawn{};
        };

        RHI::Device* m_Device = nullptr;
        std::array<Eye, 2> m_Eyes{};
        std::uint32_t m_Index = 0;
        bool m_Acquired = false;
    };
}

#endif