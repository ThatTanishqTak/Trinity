#pragma once

#include "Trinity/XR/OpenXR/OpenXRLoader.hpp"
#include "Trinity/XR/XRSystem.hpp"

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

    private:
        [[nodiscard]] Expected<void, std::string> Start(const XRSystemSpecification& specification);
        [[nodiscard]] Expected<void, std::string> ReadSystem();

        OpenXRLoader m_Loader;
        XrInstance m_Instance = XR_NULL_HANDLE;
        XrSystemId m_System = XR_NULL_SYSTEM_ID;
    };
}