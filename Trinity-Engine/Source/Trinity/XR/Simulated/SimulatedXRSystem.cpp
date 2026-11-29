#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"

#if !defined(TR_DISTRIBUTION)

#include "Trinity/Core/Version.hpp"

namespace Trinity
{
    namespace
    {
        // Quest 3's aspect, at a size lavapipe draws in reasonable time
        constexpr XRView c_View{ .Width = 960, .Height = 1024, .MaxWidth = 4096, .MaxHeight = 4096, .Samples = 1, .MaxSamples = 4 };
    }

    SimulatedXRSystem::SimulatedXRSystem()
    {
        m_Info.Available = true;
        m_Info.Simulated = true;
        m_Info.Runtime = "Trinity simulated headset";
        m_Info.RuntimeVersion = GetVersionString();
        m_Info.System = "Simulated Headset";
        m_Info.Views = { c_View, c_View };
        m_Info.BlendModes = { "Opaque" };
        m_Info.OrientationTracking = true;
        m_Info.PositionTracking = true;
    }
}

#endif