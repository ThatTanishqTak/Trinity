#pragma once

#include <openxr/openxr.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace Trinity
{
    namespace OpenXR
    {
        // An OpenXR structure with every member zero except its type
        template<typename T>
        [[nodiscard]] T MakeInfo(XrStructureType type)
        {
            T l_Info{};
            l_Info.type = type;

            return l_Info;
        }

        // As XR_ERROR_RUNTIME_UNAVAILABLE. Unlike xrResultToString, it needs no instance
        [[nodiscard]] std::string_view ToString(XrResult result);
        // As XR_TYPE_EVENT_DATA_EVENTS_LOST. Unlike xrStructureTypeToString, it needs no instance
        [[nodiscard]] std::string_view ToString(XrStructureType type);

        // OpenXR's two calls, the count and then the items, made as call(capacity, count, items)
        template<typename T, typename F>
        [[nodiscard]] XrResult Enumerate(std::vector<T>& items, const T& blank, F&& call)
        {
            std::uint32_t l_Count = 0;
            XrResult l_Result = call(0u, &l_Count, static_cast<T*>(nullptr));
            if (XR_FAILED(l_Result))
            {
                items.clear();

                return l_Result;
            }

            items.assign(l_Count, blank);
            l_Result = call(l_Count, &l_Count, items.data());
            items.resize(XR_SUCCEEDED(l_Result) ? l_Count : 0);

            return l_Result;
        }
    }
}