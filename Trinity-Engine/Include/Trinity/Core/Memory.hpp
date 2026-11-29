#pragma once

#include "Trinity/Core/Export.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Trinity
{
    enum class MemoryTag : std::uint8_t
    {
        Untagged = 0,
        Engine,
        Log,
        Frame,
        Jobs,
        FileSystem,
        Renderer,
        UI,
        Scene,
        Assets,
        Audio,
        Physics,
        Scripting,
        Game,
        Input,
        GameUI,
        XR,

        Count
    };

    struct MemoryTagStats
    {
        std::uint64_t CurrentBytes = 0;
        std::uint64_t PeakBytes = 0;
        std::uint64_t LiveAllocations = 0;
        std::uint64_t TotalAllocations = 0;
    };

    [[nodiscard]] TRINITY_API std::string_view ToString(MemoryTag tag);

    namespace Memory
    {
        TRINITY_API void Initialize();
        TRINITY_API void Shutdown();

        [[nodiscard]] TRINITY_API void* Allocate(std::size_t size, MemoryTag tag, std::size_t alignment = alignof(std::max_align_t));
        TRINITY_API void Free(void* memory);

        // Counted under the innermost MemoryTagScope on this thread, or untagged outside one
        [[nodiscard]] TRINITY_API void* AllocateGlobal(std::size_t size, std::size_t alignment) noexcept;
        // Recounts the tag's live scoped allocations as untagged, and returns what was moved
        TRINITY_API MemoryTagStats UntagScopedAllocations(MemoryTag tag);
        [[nodiscard]] TRINITY_API void* TryAllocate(std::size_t size, MemoryTag tag, std::size_t alignment = alignof(std::max_align_t)) noexcept;
        [[nodiscard]] TRINITY_API void* Reallocate(void* memory, std::size_t size, MemoryTag tag, std::size_t alignment = alignof(std::max_align_t)) noexcept;

        template<typename T, typename... Args>
        [[nodiscard]] T* New(MemoryTag tag, Args&&... args)
        {
            void* l_Memory = Allocate(sizeof(T), tag, alignof(T));
            try
            {
                return ::new (l_Memory) T(std::forward<Args>(args)...);
            }
            catch (...)
            {
                Free(l_Memory);
                throw;
            }
        }

        template<typename T>
        void Delete(T* object)
        {
            if (object == nullptr)
            {
                return;
            }

            void* l_Memory = nullptr;
            if constexpr (std::is_polymorphic_v<T>)
            {
                l_Memory = dynamic_cast<void*>(object);
            }
            else
            {
                l_Memory = object;
            }

            object->~T();
            Free(l_Memory);
        }

        [[nodiscard]] TRINITY_API bool IsTrackingGlobalAllocations();

        [[nodiscard]] TRINITY_API MemoryTagStats GetStats(MemoryTag tag);
        [[nodiscard]] TRINITY_API MemoryTagStats GetTotalStats();

        TRINITY_API void LogUsage();

        [[nodiscard]] TRINITY_API std::string FormatBytes(std::uint64_t bytes);
    }

    // Global new on this thread counts under the tag while one lives. Scopes nest
    class TRINITY_API MemoryTagScope
    {
    public:
        explicit MemoryTagScope(MemoryTag tag);
        ~MemoryTagScope();

        MemoryTagScope(const MemoryTagScope&) = delete;
        MemoryTagScope& operator=(const MemoryTagScope&) = delete;

    private:
        MemoryTag m_Previous;
    };

    template<typename T, MemoryTag Tag>
    class TaggedAllocator
    {
    public:
        using value_type = T;

        template<typename U>
        struct rebind
        {
            using other = TaggedAllocator<U, Tag>;
        };

        TaggedAllocator() noexcept = default;

        template<typename U>
        TaggedAllocator(const TaggedAllocator<U, Tag>&) noexcept
        {

        }

        [[nodiscard]] T* allocate(std::size_t count)
        {
            if (count > std::numeric_limits<std::size_t>::max() / sizeof(T))
            {
                throw std::bad_array_new_length();
            }

            return static_cast<T*>(Memory::Allocate(count * sizeof(T), Tag, alignof(T)));
        }

        void deallocate(T* memory, std::size_t) noexcept
        {
            Memory::Free(memory);
        }

        template<typename U>
        [[nodiscard]] bool operator==(const TaggedAllocator<U, Tag>&) const noexcept
        {
            return true;
        }
    };

    template<MemoryTag Tag>
    using TaggedString = std::basic_string<char, std::char_traits<char>, TaggedAllocator<char, Tag>>;
}