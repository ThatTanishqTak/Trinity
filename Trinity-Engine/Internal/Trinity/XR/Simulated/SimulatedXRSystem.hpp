#pragma once

#if !defined(TR_DISTRIBUTION)

#include "Trinity/XR/XRSystem.hpp"

namespace Trinity
{
    // A headset with fixed views and no runtime, for checks without one. Not in Distribution
    class SimulatedXRSystem final : public XRSystem
    {
    public:
        SimulatedXRSystem();
    };
}

#endif