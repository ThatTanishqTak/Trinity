#include "Trinity/XR/XRTypes.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace Trinity
{
    namespace
    {
        // Written into project and game files, so a name never changes once released
        constexpr std::array<std::pair<XRMode, std::string_view>, 3> c_ModeNames{ { { XRMode::Off, "Off" },{ XRMode::Optional, "Optional" },{ XRMode::Required, "Required" } } };
        constexpr std::array<std::string_view, 9> c_StateNames{ "None", "Idle", "Ready", "Synchronized", "Visible", "Focused", "Stopping", "LossPending", "Exiting" };

        bool EqualsIgnoringCase(std::string_view left, std::string_view right)
        {
            return std::ranges::equal(left, right, [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
        }
    }

    std::string_view ToString(XRMode mode)
    {
        const auto a_Found = std::ranges::find(c_ModeNames, mode, &std::pair<XRMode, std::string_view>::first);

        return a_Found != c_ModeNames.end() ? a_Found->second : "Unknown";
    }

    std::string_view ToString(XRSessionState state)
    {
        const std::size_t l_Index = std::to_underlying(state);

        return l_Index < c_StateNames.size() ? c_StateNames[l_Index] : "Unknown";
    }

    std::optional<XRMode> ParseXRMode(std::string_view text)
    {
        const auto a_Found = std::ranges::find_if(c_ModeNames, [text](const std::pair<XRMode, std::string_view>& entry) { return EqualsIgnoringCase(entry.second, text); });

        return a_Found != c_ModeNames.end() ? std::optional(a_Found->first) : std::nullopt;
    }
}