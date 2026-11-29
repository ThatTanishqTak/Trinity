#pragma once

#include "Trinity/Core/Expected.hpp"
#include "Trinity/Core/SharedLibrary.hpp"

#include <openxr/openxr.h>

#include <filesystem>
#include <string>

namespace Trinity
{
    // Every OpenXR call goes through these, so no program imports the loader
    struct OpenXRFunctions
    {
        PFN_xrGetInstanceProcAddr GetInstanceProcAddr = nullptr;

#define TR_XR_GLOBAL(name) PFN_xr##name name = nullptr;
#define TR_XR_INSTANCE(name) PFN_xr##name name = nullptr;
#include "Trinity/XR/OpenXR/OpenXRFunctions.def"
#undef TR_XR_INSTANCE
#undef TR_XR_GLOBAL
    };

    // Opens the loader beside the executable, by its path. Load and unload on the main thread
    class OpenXRLoader
    {
    public:
        OpenXRLoader() = default;
        ~OpenXRLoader();

        OpenXRLoader(const OpenXRLoader&) = delete;
        OpenXRLoader& operator=(const OpenXRLoader&) = delete;

        [[nodiscard]] Expected<void, std::string> Load();
        void Unload();

        // Once xrCreateInstance has made the instance. A failure keeps those found, to destroy it with
        [[nodiscard]] Expected<void, std::string> LoadInstanceFunctions(XrInstance instance);
        void ClearInstanceFunctions();

        [[nodiscard]] bool IsLoaded() const { return m_Library.IsLoaded(); }
        [[nodiscard]] const std::filesystem::path& GetPath() const { return m_Library.GetPath(); }
        [[nodiscard]] const OpenXRFunctions& GetFunctions() const { return m_Functions; }

    private:
        SharedLibrary m_Library;
        OpenXRFunctions m_Functions;
    };
}