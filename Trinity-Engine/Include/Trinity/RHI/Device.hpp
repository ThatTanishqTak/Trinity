#pragma once

#include "Trinity/Core/Base.hpp"
#include "Trinity/Core/Expected.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"
#include "Trinity/RHI/CommandList.hpp"
#include "Trinity/RHI/Pipeline.hpp"
#include "Trinity/RHI/Resources.hpp"
#include "Trinity/RHI/SwapChain.hpp"
#include "Trinity/RHI/Types.hpp"
#include "Trinity/RHI/UploadRing.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace Trinity
{
    namespace RHI
    {
        // Compute runs alongside graphics where the GPU has a compute queue of its own
        enum class QueueType : std::uint8_t
        {
            Graphics,
            Compute
        };

        struct DeviceSpecification
        {
            GraphicsAPI API = GraphicsAPI::None;

            bool EnableValidation = false;
            bool EnableGPUValidation = false;
            // Off records uploads into the frame's commands, not a copy queue or their own submission
            bool EnableCopyQueue = true;
            // Off records compute queue passes into the frame's commands
            bool EnableAsyncCompute = true;

            // In the virtual file system. Empty keeps no pipeline cache between runs
            std::string PipelineCachePath;

            // An XR runtime's adapter, by its LUID. Set, no other adapter is tried
            std::optional<std::uint64_t> AdapterLUID;
            // The D3D_FEATURE_LEVEL an XR runtime needs on D3D12. 0 leaves the engine's own 12_0
            std::uint32_t MinimumFeatureLevel = 0;
        };

        struct DeviceInfo
        {
            GraphicsAPI API = GraphicsAPI::None;
            std::string AdapterName;
            std::uint64_t VideoMemoryBytes = 0;
        };

        // What the device holds now, for checks that what was made and destroyed again left nothing behind
        struct DeviceCounts
        {
            std::size_t Buffers = 0;
            std::size_t Textures = 0;
            std::size_t Pipelines = 0;
            std::size_t Samplers = 0;
            std::size_t QueryPools = 0;
            // Views and bindless indices in use. A destroyed object's are freed once the GPU is done with it
            std::size_t Descriptors = 0;

            [[nodiscard]] bool operator==(const DeviceCounts&) const = default;
        };

        // Without FromDriver the driver reports no budget or use, and only the size is known
        struct MemoryHeapBudget
        {
            std::uint64_t Size = 0;
            std::uint64_t Budget = 0;
            std::uint64_t Usage = 0;
            bool DeviceLocal = false;
            bool FromDriver = false;
        };

        class TRINITY_API Device
        {
        public:
            virtual ~Device() = default;

            Device(const Device&) = delete;
            Device& operator=(const Device&) = delete;

            [[nodiscard]] virtual const DeviceInfo& GetInfo() const = 0;
            // Fetched from the driver once a frame. Null reports none
            [[nodiscard]] virtual std::vector<MemoryHeapBudget> GetMemoryBudget() const = 0;
            [[nodiscard]] virtual DeviceCounts GetCounts() const = 0;

            [[nodiscard]] virtual BufferHandle CreateBuffer(const BufferDescription& description) = 0;
            virtual void DestroyBuffer(BufferHandle buffer) = 0;

            [[nodiscard]] virtual std::span<std::byte> GetMappedData(BufferHandle buffer) = 0;

            // CreateTexture refuses a texture this returns false for, returning an invalid handle
            [[nodiscard]] virtual bool IsFormatSupported(Format format, TextureUsage usage, std::uint32_t sampleCount = 1) const = 0;

            [[nodiscard]] virtual TextureHandle CreateTexture(const TextureDescription& description) = 0;
            virtual void DestroyTexture(TextureHandle texture) = 0;

            [[nodiscard]] virtual std::uint32_t GetShaderResourceIndex(BufferHandle buffer) = 0;
            [[nodiscard]] virtual std::uint32_t GetUnorderedAccessIndex(BufferHandle buffer) = 0;
            [[nodiscard]] virtual std::uint32_t GetShaderResourceIndex(TextureHandle texture) = 0;
            [[nodiscard]] virtual std::uint32_t GetUnorderedAccessIndex(TextureHandle texture) = 0;

            // Every sampler gets an index into the bindless sampler heap, separate from the resource indices
            [[nodiscard]] virtual SamplerHandle CreateSampler(const SamplerDescription& description) = 0;
            virtual void DestroySampler(SamplerHandle sampler) = 0;
            [[nodiscard]] virtual std::uint32_t GetSamplerIndex(SamplerHandle sampler) = 0;

            [[nodiscard]] virtual QueryPoolHandle CreateQueryPool(const QueryPoolDescription& description) = 0;
            virtual void DestroyQueryPool(QueryPoolHandle pool) = 0;

            // Ticks per second. On D3D12 each queue has its own. 0 when the queue has no timestamps
            [[nodiscard]] virtual std::uint64_t GetTimestampFrequency(QueueType queue = QueueType::Graphics) const = 0;

            [[nodiscard]] virtual PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDescription& description) = 0;
            [[nodiscard]] virtual PipelineHandle CreateComputePipeline(const ComputePipelineDescription& description) = 0;
            virtual void DestroyPipeline(PipelineHandle pipeline) = 0;

            [[nodiscard]] virtual Scope<SwapChain> CreateSwapChain(const SwapChainSpecification& specification) = 0;

            // Only between BeginFrame and EndFrame, and valid until that frame has finished on the GPU
            [[nodiscard]] UploadAllocation AllocateUpload(std::uint64_t size, std::uint64_t alignment);
            [[nodiscard]] std::uint64_t GetUploadCapacity() const;

            [[nodiscard]] virtual CommandList& BeginFrame() = 0;

            // The copy queue's list, or the frame's with renderer.copy_queue off. Copies and barriers only
            [[nodiscard]] virtual CommandList& GetUploadCommands() = 0;
            // The frame's commands then wait for the uploads. EndFrame calls it when nothing else did
            virtual void SubmitUploads() = 0;

            // The compute queue's list, or the frame's with renderer.async_compute off
            [[nodiscard]] virtual CommandList& GetComputeCommands() = 0;
            // Moves a texture that keeps its contents to the other queue, from before to after
            virtual void TransferTexture(TextureHandle texture, ResourceState before, ResourceState after, QueueType from) = 0;
            // With afterGraphics the compute work waits for the frame's commands so far too
            virtual void SubmitCompute(bool afterGraphics) = 0;

            virtual void EndFrame() = 0;
            virtual void WaitIdle() = 0;

        protected:
            Device() = default;

            // Logs why when it refuses
            [[nodiscard]] bool CanCreateTexture(const TextureDescription& description) const;

            UploadRing m_UploadRing;
        };

        [[nodiscard]] TRINITY_API Expected<Scope<Device>, std::string> CreateDevice(const DeviceSpecification& specification);
        // As "Video memory: 1.25 GiB of 6.50 GiB budget, 8.00 GiB heap", or the heap's size alone
        [[nodiscard]] TRINITY_API std::string DescribeMemoryHeap(const MemoryHeapBudget& heap);
    }
}