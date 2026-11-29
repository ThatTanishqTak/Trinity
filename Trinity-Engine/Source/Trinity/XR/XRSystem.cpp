#include "Trinity/XR/XRSystem.hpp"

#include "Trinity/Core/ConsoleVariable.hpp"
#include "Trinity/Core/Memory.hpp"

#if defined(TR_XR)
#include "Trinity/XR/OpenXR/OpenXRSystem.hpp"
#endif

#if !defined(TR_DISTRIBUTION)
#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"
#endif

#include <utility>

namespace Trinity
{
    namespace
    {
#if !defined(TR_DISTRIBUTION)
        ConsoleVariable<bool> s_SimulateVariable("xr.simulate", false, "Runs XR on a simulated headset in place of OpenXR, for checks without one. Not in Distribution", ConsoleVariableFlags::ReadOnly);
#endif
    }

    Expected<Scope<XRSystem>, std::string> CreateXRSystem([[maybe_unused]] const XRSystemSpecification& specification)
    {
#if !defined(TR_DISTRIBUTION)
        if (s_SimulateVariable.Get())
        {
            const MemoryTagScope l_Scope(MemoryTag::XR);

            return Scope<XRSystem>(CreateScope<SimulatedXRSystem>());
        }
#endif

#if defined(TR_XR)
        return OpenXRSystem::Create(specification);
#else
        return Unexpected{ std::string("this build has no OpenXR") };
#endif
    }
}