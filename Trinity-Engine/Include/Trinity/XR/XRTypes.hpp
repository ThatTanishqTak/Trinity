#pragma once

#include "Trinity/Core/Export.hpp"
#include "Trinity/RHI/Types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Trinity
{
    // How a program starts with a headset: never, with one when one is there, or not without one
    enum class XRMode : std::uint8_t
    {
        Off,
        Optional,
        Required
    };

    [[nodiscard]] TRINITY_API std::string_view ToString(XRMode mode);
    // Off, Optional or Required, in any case
    [[nodiscard]] TRINITY_API std::optional<XRMode> ParseXRMode(std::string_view text);

    // OpenXR's session states, and None before a session exists or once it is gone
    enum class XRSessionState : std::uint8_t
    {
        None,
        Idle,
        Ready,
        Synchronized,
        Visible,
        Focused,
        Stopping,
        LossPending,
        Exiting
    };

    [[nodiscard]] TRINITY_API std::string_view ToString(XRSessionState state);

    // What checks make the simulated headset do, as its runtime's menu or the headset's sleep would
    enum class XRSimulation : std::uint8_t
    {
        OpenMenu,
        CloseMenu,
        Sleep,
        Wake
    };

    // The headset's frames since its session was made. Every begun frame ends, shown or not
    struct XRFrameStats
    {
        std::uint64_t Begun = 0;
        std::uint64_t Ended = 0;
        std::uint64_t Shown = 0;
        // Waits for an eye's image that timed out, each made again
        std::uint64_t ImageWaitTimeouts = 0;
        // Between frames begun one after another, as the headset paced them, in nanoseconds
        std::uint64_t Intervals = 0;
        std::int64_t IntervalTotal = 0;
        // The runtime's, once it has timed a frame
        std::int64_t DisplayPeriod = 0;
    };

    // One eye's image size as the headset recommends it, and the most it takes
    struct XRView
    {
        std::uint32_t Width = 0;
        std::uint32_t Height = 0;
        std::uint32_t MaxWidth = 0;
        std::uint32_t MaxHeight = 0;
        std::uint32_t Samples = 1;
        std::uint32_t MaxSamples = 1;

        [[nodiscard]] bool operator==(const XRView&) const = default;
    };

    // What the program found as it started. Reason says why there is no headset, when Mode is not Off
    struct XRInfo
    {
        XRMode Mode = XRMode::Off;
        bool Available = false;
        bool Simulated = false;
        std::string Reason;
        std::string Runtime;
        std::string RuntimeVersion;
        // The OpenXR version the instance runs, as 1.1. Empty for the simulated headset
        std::string APIVersion;
        // The extension binding the device to the runtime. Empty for the simulated headset
        std::string Binding;
        std::string System;
        std::uint32_t VendorID = 0;
        std::vector<XRView> Views;
        std::vector<std::string> BlendModes;
        bool OrientationTracking = false;
        bool PositionTracking = false;
        // Chosen once the session exists: the headset images' format and how the runtime blends them
        RHI::Format Format = RHI::Format::Unknown;
        std::string BlendMode;

        [[nodiscard]] bool operator==(const XRInfo&) const = default;
    };
}