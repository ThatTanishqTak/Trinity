#include "Trinity/XR/XRSystem.hpp"

#include "Trinity/Core/ConsoleVariable.hpp"
#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Memory.hpp"
#include "Trinity/Core/Profiler.hpp"

#if defined(TR_XR)
#include "Trinity/XR/OpenXR/OpenXRSystem.hpp"
#endif

#if !defined(TR_DISTRIBUTION)
#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"
#endif

#include <chrono>
#include <cstdint>
#include <utility>

namespace Trinity
{
    namespace
    {
#if !defined(TR_DISTRIBUTION)
        ConsoleVariable<bool> s_SimulateVariable("xr.simulate", false, "Runs XR on a simulated headset in place of OpenXR, for checks without one. Not in Distribution", ConsoleVariableFlags::ReadOnly);
#endif
    }

    void XRSystem::SetSessionState(XRSessionState state)
    {
        if (state != m_State)
        {
            m_State = state;
            TR_CORE_INFO("XR: session {}", ToString(state));
        }
    }

    // The time between frames is counted only from one begun frame to the next
    XRFrame XRSystem::BeginFrame()
    {
        TR_PROFILE_FUNCTION();

        const XRFrame l_Frame = OnBeginFrame();
        if (!l_Frame.Begun)
        {
            m_LastBegin.reset();

            return l_Frame;
        }

        const auto l_Now = std::chrono::steady_clock::now();
        ++m_Frames.Begun;
        if (m_LastBegin)
        {
            m_Frames.IntervalTotal += std::chrono::duration_cast<std::chrono::nanoseconds>(l_Now - *m_LastBegin).count();
            ++m_Frames.Intervals;
        }

        m_LastBegin = l_Now;

        return l_Frame;
    }

    void XRSystem::EndFrame(bool drawn)
    {
        TR_PROFILE_FUNCTION();

        if (OnEndFrame(drawn))
        {
            ++m_Frames.Ended;
            m_Frames.Shown += drawn ? 1 : 0;
        }
    }

    void XRSystem::ReportFrames()
    {
        if (m_Frames.Begun != 0)
        {
            const double l_Rate = m_Frames.IntervalTotal > 0 ? 1.0e9 * static_cast<double>(m_Frames.Intervals) / static_cast<double>(m_Frames.IntervalTotal) : 0.0;
            TR_CORE_INFO("XR: {} frames ended, {} shown, at {:.1f} Hz", m_Frames.Ended, m_Frames.Shown, l_Rate);
            if (m_Frames.Ended != m_Frames.Begun)
            {
                TR_CORE_ERROR("XR: {} of {} begun frames did not end", m_Frames.Begun - m_Frames.Ended, m_Frames.Begun);
            }

            if (m_Frames.ImageWaitTimeouts != 0)
            {
                TR_CORE_WARN("XR: {} waits for an eye's image timed out", m_Frames.ImageWaitTimeouts);
            }
        }

        m_Frames = XRFrameStats{ .DisplayPeriod = m_Frames.DisplayPeriod };
        m_LastBegin.reset();
    }

    void XRSystem::ReportDisplayPeriod(std::int64_t nanoseconds)
    {
        m_Frames.DisplayPeriod = nanoseconds > 0 ? nanoseconds : m_Frames.DisplayPeriod;
        if (!m_PeriodReported && nanoseconds > 0)
        {
            m_PeriodReported = true;
            TR_CORE_INFO("XR: display period {:.3f} ms, {:.1f} Hz", static_cast<double>(nanoseconds) / 1.0e6, 1.0e9 / static_cast<double>(nanoseconds));
        }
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