#pragma once

#include "Trinity/XR/OpenXR/OpenXRGraphics.hpp"
#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"
#include "Trinity/XR/XRSystem.hpp"

#include <chrono>
#include <string>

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
        [[nodiscard]] bool Update() override;

    private:
        [[nodiscard]] Expected<void, std::string> Start(const XRSystemSpecification& specification);
        [[nodiscard]] Expected<void, std::string> ReadSystem();
        void OnSessionStateChanged(XrSessionState state);
        void RunEmptyFrame();
        void DestroySession();

        OpenXRLoader m_Loader;
        Scope<OpenXRGraphics> m_Graphics;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_System = XR_NULL_SYSTEM_ID;
        XrSession m_Session = XR_NULL_HANDLE;
        XrEnvironmentBlendMode m_BlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        bool m_Running = false;
        bool m_Exiting = false;
        bool m_Lost = false;
        bool m_FrameFailed = false;
        bool m_PollFailed = false;
        // When the state last changed, as Update saw it, for the warning about a session left Idle
        XRSessionState m_WatchedState = XRSessionState::None;
        std::chrono::steady_clock::time_point m_StateSince;
        bool m_IdleReported = false;
    };
}