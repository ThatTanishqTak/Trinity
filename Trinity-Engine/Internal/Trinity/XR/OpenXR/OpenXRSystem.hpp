#pragma once

#include "Trinity/XR/OpenXR/OpenXRGraphics.hpp"
#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"
#include "Trinity/XR/XRSystem.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Trinity
{
    // A headset through the OpenXR loader and the runtime the system has made active
    class OpenXRSystem final : public XRSystem
    {
    public:
        // Fails with what is missing: the loader, a runtime, the graphics binding or a headset
        [[nodiscard]] static Expected<Scope<XRSystem>, std::string> Create(const XRSystemSpecification& specification);

        OpenXRSystem() = default;
        ~OpenXRSystem() override;

        OpenXRSystem(const OpenXRSystem&) = delete;
        OpenXRSystem& operator=(const OpenXRSystem&) = delete;

        [[nodiscard]] Expected<void, std::string> RequireDevice(RHI::DeviceSpecification& specification) override;
        [[nodiscard]] Expected<void, std::string> CreateSession(RHI::Device& device) override;
        void DestroySession() override;
        [[nodiscard]] bool Update() override;
        [[nodiscard]] bool IsRunning() const override { return m_Running; }
        [[nodiscard]] bool LocateEyes(std::span<HeadsetEye> eyes) override;

    protected:
        [[nodiscard]] XRFrame OnBeginFrame() override;
        [[nodiscard]] bool OnEndFrame(bool drawn) override;

    private:
        // One swapchain, and the image it lent for this frame. Acquired and not waited keeps it lent
        struct Eye
        {
            XrSwapchain Swapchain = XR_NULL_HANDLE;
            std::vector<RHI::TextureHandle> Images;
            std::uint32_t Width = 0;
            std::uint32_t Height = 0;
            std::uint32_t Index = 0;
            bool Acquired = false;
            bool Waited = false;
        };

        [[nodiscard]] Expected<void, std::string> Start(const XRSystemSpecification& specification);
        [[nodiscard]] Expected<void, std::string> ReadSystem();
        [[nodiscard]] Expected<void, std::string> CreateEyes(RHI::Device& device);
        void OnSessionStateChanged(XrSessionState state);
        [[nodiscard]] bool AcquireImage(Eye& eye);
        // Logs the first failure only, as a failing call most often fails every frame
        void ReportFrameFailure(std::string_view call, XrResult result);

        OpenXRLoader m_Loader;
        Scope<OpenXRGraphics> m_Graphics;
        RHI::Device* m_Device = nullptr;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_System = XR_NULL_SYSTEM_ID;
        XrSession m_Session = XR_NULL_HANDLE;
        // Local space, which the poses of the projection layer are in until the rig chooses another
        XrSpace m_Space = XR_NULL_HANDLE;
        std::array<Eye, 2> m_Eyes{};
        std::array<XrView, 2> m_Views{};
        XrTime m_DisplayTime = 0;
        XrEnvironmentBlendMode m_BlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        bool m_Running = false;
        bool m_Exiting = false;
        bool m_Lost = false;
        bool m_FrameFailed = false;
        bool m_PollFailed = false;
        bool m_ImageWaitReported = false;
        // When the state last changed, as Update saw it, for the warning about a session left Idle
        XRSessionState m_WatchedState = XRSessionState::None;
        std::chrono::steady_clock::time_point m_StateSince;
        bool m_IdleReported = false;
    };
}