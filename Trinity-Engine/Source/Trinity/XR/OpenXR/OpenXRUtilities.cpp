#include "Trinity/XR/OpenXR/OpenXRUtilities.hpp"

#include <openxr/openxr_reflection.h>

#include <algorithm>
#include <array>
#include <utility>

namespace Trinity
{
    namespace OpenXR
    {
        namespace
        {
            constexpr auto c_ResultNames = std::to_array<std::pair<XrResult, std::string_view>>({
#define TR_XR_RESULT(name, value) { name, #name },
                XR_LIST_ENUM_XrResult(TR_XR_RESULT)
#undef TR_XR_RESULT
            });
        }

        std::string_view ToString(XrResult result)
        {
            const auto a_Found = std::ranges::find(c_ResultNames, result, &std::pair<XrResult, std::string_view>::first);

            return a_Found != c_ResultNames.end() ? a_Found->second : "an unknown result";
        }
    }
}