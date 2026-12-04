#include "Trinity/Renderer/Renderer.hpp"

#include "Trinity/Asset/AssetManager.hpp"
#include "Trinity/Asset/BuiltInMeshes.hpp"
#include "Trinity/Asset/EnvironmentLoader.hpp"
#include "Trinity/Asset/MaterialLoader.hpp"
#include "Trinity/Asset/MeshLoader.hpp"
#include "Trinity/Asset/TextureLoader.hpp"
#include "Trinity/Core/ConsoleVariable.hpp"
#include "Trinity/Core/LayerStack.hpp"
#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Profiler.hpp"
#include "Trinity/Core/Window.hpp"
#include "Trinity/FileSystem/FileSystem.hpp"
#include "Trinity/Renderer/DebugDrawBuffer.hpp"
#include "Trinity/Renderer/GraphicsAPI.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace Trinity
{
    namespace
    {
        ConsoleVariable<bool> s_VSyncVariable("renderer.vsync", true, "Waits for the display's vertical blank before showing each frame");

        constexpr RHI::Format c_SceneFormat = RHI::Format::RGBA16Float;
        constexpr RHI::Format c_DisplayFormat = RHI::Format::RGBA8Unorm;
        // What a headset eye with no scene submitted to its view is cleared to before the layers draw
        constexpr std::array<float, 4> c_HeadsetClearColor{ 0.0f, 0.0f, 0.0f, 1.0f };
        constexpr std::array<std::string_view, Renderer::c_HeadsetEyes> c_HeadsetEyeNames{ "Left eye", "Right eye" };

        // Laid out as Tonemap.slang reads it
        struct TonemapPushData
        {
            std::array<std::uint32_t, 2> Scene{};
            float Exposure = 1.0f;
            std::uint32_t Curve = 0;
            std::uint32_t Linear = 0;
        };

        static_assert(sizeof(TonemapPushData) == 20);

        // A target in one of these formats encodes linear light itself as it is written
        bool IsSrgb(RHI::Format format)
        {
            return format == RHI::Format::RGBA8Srgb || format == RHI::Format::BGRA8Srgb;
        }

        // Laid out as EntityPick.slang reads it
        struct PickPushData
        {
            std::uint32_t Sprites = 0;
            std::uint32_t Meshes = 0;
            std::uint32_t MeshSamples = 0;
            std::uint32_t Padding = 0;
            std::array<std::int32_t, 2> Pixel{};
            std::array<std::uint32_t, 2> Output{};
        };

        static_assert(sizeof(PickPushData) == 32);

        // Laid out as DepthPick.slang reads it
        struct DepthPickPushData
        {
            std::uint32_t Depth = 0;
            std::uint32_t DepthSamples = 0;
            std::array<std::int32_t, 2> Pixel{};
            std::array<std::uint32_t, 2> Output{};
        };

        static_assert(sizeof(DepthPickPushData) == 24);

        // Laid out as SelectionOutline.slang reads it
        struct OutlinePushData
        {
            std::uint32_t Sprites = 0;
            std::uint32_t Meshes = 0;
            std::uint32_t MeshSamples = 0;
            std::uint32_t SelectedCount = 0;
            std::array<std::uint32_t, 2> Selected{};
            std::uint32_t SelectedOffset = 0;
            std::uint32_t Padding = 0;
            std::array<std::int32_t, 2> Size{};
            std::array<std::int32_t, 2> Padding2{};
            std::array<float, 4> Color{};
        };

        static_assert(sizeof(OutlinePushData) == 64);

#if TR_DEBUG_DRAW
        // Laid out as DebugLines.slang reads it
        struct DebugLinePushData
        {
            std::array<glm::vec4, 4> ViewProjection{};
            std::array<std::uint32_t, 2> Vertices{};
            std::uint32_t VertexOffset = 0;
            std::uint32_t Depth = 0;
            std::uint32_t DepthSamples = 0;
        };

        static_assert(sizeof(DebugLinePushData) == 84);
#endif

        // One entity ID, in a buffer of the size a copy is safe with on every backend
        constexpr std::uint64_t c_PickSize = 16;
        // The orange an editor marks its selection with, sRGB-encoded as the display target is
        constexpr std::array<float, 4> c_OutlineColor{ 1.0f, 0.627f, 0.157f, 1.0f };

        // The graph only reads the size of what it imports
        RHI::TextureDescription GetOutputDescription(std::uint32_t width, std::uint32_t height, RHI::Format format)
        {
            RHI::TextureDescription l_Description;
            l_Description.Width = width;
            l_Description.Height = height;
            l_Description.TextureFormat = format;
            l_Description.Usage = RHI::TextureUsage::RenderTarget;
            l_Description.OptimizedClear = false;

            return l_Description;
        }
    }

    Renderer::Renderer(RHI::Device& device, Window& window, std::string_view title) : m_Device(device), m_Window(window), m_Title(title)
    {
        const RHI::DeviceInfo& l_Info = m_Device.GetInfo();
        m_TargetWidth = m_Window.GetWidth();
        m_TargetHeight = m_Window.GetHeight();
        m_VSync = s_VSyncVariable.Get();

        if (m_Window.GetNativeHandle() != nullptr)
        {
            RHI::SwapChainSpecification l_Specification;
            l_Specification.NativeWindow = m_Window.GetNativeHandle();
            l_Specification.Width = m_TargetWidth;
            l_Specification.Height = m_TargetHeight;
            l_Specification.VSync = m_VSync;

            m_SwapChain = m_Device.CreateSwapChain(l_Specification);
            if (!m_SwapChain)
            {
                TR_CORE_ERROR("Renderer: {} cannot present to the window, drawing offscreen instead", ToString(l_Info.API));
            }
        }

        if (!m_SwapChain)
        {
            CreateOffscreenTarget();
        }

        static_cast<void>(AddView(c_MainView, 0, 0));
        m_CopyPipeline = CreateFullscreenPipeline("SceneCopy", GetOutputFormat(), "Renderer scene copy", "the output only shows the clear colour");
        m_TonemapPipeline = CreateFullscreenPipeline("Tonemap", c_DisplayFormat, "Renderer tonemap", "the scene is shown as black");
        CreatePicking();
        const RHI::TextureUsage l_ReadableDepth = RHI::TextureUsage::DepthStencil | RHI::TextureUsage::ShaderResource;
        m_ReadableDepth = { m_Device.IsFormatSupported(Renderer3D::c_DepthFormat, l_ReadableDepth, 1), m_Device.IsFormatSupported(Renderer3D::c_DepthFormat, l_ReadableDepth, Renderer3D::c_SampleCount) };
#if TR_DEBUG_DRAW
        m_DebugLinePipeline = CreateFullscreenPipeline("DebugLines", c_DisplayFormat, "Debug lines", "no debug lines are drawn", true, RHI::PrimitiveTopology::LineList);
#endif

        // The loaders need this device, so they live as long as the renderer. Materials go before textures
        m_TextureLoader = CreateScope<TextureLoader>(m_Device);
        AssetManager::RegisterLoader(*m_TextureLoader);
        m_MaterialLoader = CreateScope<MaterialLoader>(m_Device);
        AssetManager::RegisterLoader(*m_MaterialLoader);
        m_MeshLoader = CreateScope<MeshLoader>(m_Device);
        AssetManager::RegisterLoader(*m_MeshLoader);
        for (const BuiltInMesh it_Mesh : c_BuiltInMeshes)
        {
            AssetManager::RegisterBuiltIn(GetBuiltInMeshID(it_Mesh), MeshAsset::c_AssetType, &CookBuiltInMesh);
        }

        m_EnvironmentLoader = CreateScope<EnvironmentLoader>(m_Device);
        AssetManager::RegisterLoader(*m_EnvironmentLoader);

        // Sprites without a texture, or whose texture is loading, draw with the white placeholder
        const Asset* l_White = m_TextureLoader->GetPlaceholder();
        m_Renderer2D = CreateScope<Renderer2D>(m_Device, l_White != nullptr ? static_cast<const TextureAsset*>(l_White)->GetShaderResourceIndex() : RHI::c_NoBindlessIndex);
        m_Renderer3D = CreateScope<Renderer3D>(m_Device, *m_MaterialLoader);
        m_FrameGraph = CreateScope<FrameGraph>(m_Device);

        m_StartTime = std::chrono::steady_clock::now();
        m_ReportTime = m_StartTime;

        TR_CORE_INFO("Renderer: {} on {}, drawing to {} through a {} scene target tone mapped into {}", ToString(l_Info.API), l_Info.AdapterName, m_SwapChain ? std::format("the window ({}x{})", m_SwapChain->GetWidth(), m_SwapChain->GetHeight()) : std::format("an offscreen {}x{} target", m_Window.GetWidth(), m_Window.GetHeight()), RHI::ToString(c_SceneFormat), RHI::ToString(c_DisplayFormat));
    }

    Renderer::~Renderer()
    {
        const double l_Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_StartTime).count();
        TR_CORE_INFO("Renderer: {} frame(s) on {} at an average of {:.1f} fps", m_FrameCount, ToString(m_Device.GetInfo().API), l_Seconds > 0.0 ? static_cast<double>(m_FrameCount) / l_Seconds : 0.0);

        for (Output& it_Output : m_Outputs)
        {
            DestroyOutput(it_Output);
        }

        m_FrameGraph.reset();
        for (const Scope<View>& it_View : m_Views)
        {
            it_View->Draws.Clear();
        }

        m_Renderer3D.reset();
        m_Renderer2D.reset();
        AssetManager::UnregisterLoader(EnvironmentAsset::c_AssetType);
        m_EnvironmentLoader.reset();
        for (const BuiltInMesh it_Mesh : c_BuiltInMeshes)
        {
            AssetManager::UnregisterBuiltIn(GetBuiltInMeshID(it_Mesh));
        }

        AssetManager::UnregisterLoader(MeshAsset::c_AssetType);
        m_MeshLoader.reset();
        AssetManager::UnregisterLoader(MaterialAsset::c_AssetType);
        m_MaterialLoader.reset();
        AssetManager::UnregisterLoader(TextureAsset::c_AssetType);
        m_TextureLoader.reset();

        m_Outputs.clear();
        m_SwapChain.reset();
        m_Device.DestroyPipeline(m_TonemapPipeline);
        m_Device.DestroyPipeline(m_HeadsetTonemapPipeline);
        m_Device.DestroyPipeline(m_PickPipeline);
        m_Device.DestroyPipeline(m_DepthPickPipeline);
        m_Device.DestroyPipeline(m_OutlinePipeline);
#if TR_DEBUG_DRAW
        m_Device.DestroyPipeline(m_DebugLinePipeline);
        DebugDrawBuffer::Release();
#endif
        for (const Scope<View>& it_View : m_Views)
        {
            DestroyViewResources(*it_View);
        }

        m_Views.clear();
        m_Device.DestroyPipeline(m_CopyPipeline);
        m_Device.DestroyTexture(m_OffscreenTarget);
        for (const HeadsetCapture& it_Capture : m_HeadsetCaptures)
        {
            for (const RHI::BufferHandle it_Readback : it_Capture.Readbacks)
            {
                m_Device.DestroyBuffer(it_Readback);
            }
        }

        m_Device.WaitIdle();
    }

    void Renderer::RenderFrame(LayerStack& layers)
    {
        TR_PROFILE_FUNCTION();

        // A window of no size, as when minimized, skips the frame, unless the headset's eyes still draw
        m_HeadsetDrawn = false;
        const bool l_WindowShown = m_Window.GetWidth() != 0 && m_Window.GetHeight() != 0;
        if (!l_WindowShown && m_HeadsetEyes.empty())
        {
#if TR_DEBUG_DRAW
            DebugDrawBuffer::Clear();
#endif

            return;
        }

        if (l_WindowShown)
        {
            FollowWindow();
        }

        RHI::CommandList& l_Commands = m_Device.BeginFrame();
        for (const Scope<View>& it_View : m_Views)
        {
            ReadPick(*it_View);
            ReadDepthPick(*it_View);
            ReadCapture(*it_View);
        }

        ReadHeadsetCaptures();

        // The loaders' uploads are sent now. The overlay's change every frame, so stay in the frame's list
        {
            RHI::CommandList& l_Uploads = m_Device.GetUploadCommands();
            TR_GPU_LABEL(l_Uploads, "Uploads");
            m_TextureLoader->RecordUploads(l_Uploads);
            m_MaterialLoader->RecordUploads(l_Uploads);
            m_MeshLoader->RecordUploads(l_Uploads);
            m_EnvironmentLoader->RecordUploads(l_Uploads);
        }

        m_Device.SubmitUploads();
        if (m_Overlay != nullptr)
        {
            TR_GPU_LABEL(l_Commands, "Overlay uploads");
            m_Overlay->RecordUploads(l_Commands);
        }

        m_Renderer2D->BeginFrame();
        m_Renderer3D->BeginFrame();

        {
            TR_PROFILE_SCOPE("LayerStack::OnPrepareRender");
            for (const Scope<Layer>& it_Layer : layers)
            {
                TR_GPU_LABEL(l_Commands, it_Layer->GetName());
                it_Layer->OnPrepareRender(l_Commands);
            }
        }

        BuildFrameGraph(layers, l_WindowShown);
#if TR_DEBUG_DRAW
        DebugDrawBuffer::Clear();
#endif
        m_FrameGraph->Execute(l_Commands);
        for (const Scope<View>& it_View : m_Views)
        {
            View& l_View = *it_View;
            if (std::exchange(l_View.Imported, false))
            {
                l_View.SceneState = RHI::ResourceState::ShaderResource;
                l_View.DisplayState = l_View.DisplayTarget ? RHI::ResourceState::ShaderResource : l_View.DisplayState;
            }

            l_View.Submitted = nullptr;
        }

        m_Device.EndFrame();

        if (m_SwapChain)
        {
            m_SwapChain->Present();
        }

        for (Output& it_Output : m_Outputs)
        {
            if (it_Output.SwapChain)
            {
                it_Output.SwapChain->Present();
            }
        }

        ++m_FrameCount;
        ++m_FramesSinceReport;
        ReportFrameRate();
    }

    // World UI documents first, then every view, the output pass, each added output and the eyes.
    // A window of no size has none of its own passes, and the eyes are drawn alone
    void Renderer::BuildFrameGraph(LayerStack& layers, bool windowShown)
    {
        TR_PROFILE_FUNCTION();

        FrameGraph& l_Graph = *m_FrameGraph;
        l_Graph.Reset();
        m_Displays.clear();
#if TR_DEBUG_DRAW
        PrepareDebugLines();
#endif

        if (!windowShown)
        {
            AddHeadsetPasses(layers);

            return;
        }

        if (m_WorldUI != nullptr)
        {
            m_WorldUI->AddWorldPasses(l_Graph);
        }

        FrameGraphTexture l_MainDisplay;
        for (const Scope<View>& it_View : m_Views)
        {
            if (it_View->Headset)
            {
                continue;
            }

            const bool l_Main = it_View->Id == c_MainView;
            const FrameGraphTexture l_Display = AddViewPasses(l_Graph, *it_View, l_Main ? &layers : nullptr);
            l_MainDisplay = l_Main ? l_Display : l_MainDisplay;
            if (l_Display)
            {
                m_Displays.push_back(l_Display);
            }
        }

        const RHI::TextureHandle l_Output = m_SwapChain ? m_SwapChain->AcquireNextTexture() : m_OffscreenTarget;
        if (l_Output)
        {
            AddOutputPass(l_MainDisplay, l_Output, layers);
        }

        AddAddedOutputPasses();
        AddHeadsetPasses(layers);
    }

    // Targets are imported in the state the last frame left them, and end as shader resources
    FrameGraphTexture Renderer::AddViewPasses(FrameGraph& graph, View& view, LayerStack* layers, FrameGraphTexture* scene)
    {
        const bool l_Submitted = view.Submitted != nullptr;
        const ViewOverlay::Needs l_Overlay = m_Overlay != nullptr ? m_Overlay->GetNeeds(view.Id) : ViewOverlay::Needs::Nothing;
        const bool l_Draw = view.SceneTarget && (layers != nullptr || l_Submitted || l_Overlay != ViewOverlay::Needs::Nothing || view.DisplayState == RHI::ResourceState::Undefined);

        FrameGraphTexture l_Scene;
        Renderer3D::Passes l_Passes;
        if (l_Draw)
        {
            const std::array<float, 4> l_Clear{ SrgbToLinear(m_ClearColor[0]), SrgbToLinear(m_ClearColor[1]), SrgbToLinear(m_ClearColor[2]), m_ClearColor[3] };
            l_Scene = graph.ImportTexture("Scene", view.SceneTarget, view.SceneDescription, view.SceneState, RHI::ResourceState::ShaderResource);
            view.Imported = true;
            if (l_Submitted)
            {
                l_Passes = m_Renderer3D->AddPasses(graph, view.Draws, l_Scene, view.SceneDescription, l_Clear, view.Options);
            }

            // A submitted scene was cleared by the opaque pass, and needs this only for sprites or layers
            const bool l_Sprites = l_Submitted && view.Options.Sprites;
            if (layers != nullptr || l_Sprites || !l_Submitted)
            {
                const RHI::LoadOp l_Load = l_Submitted ? RHI::LoadOp::Load : RHI::LoadOp::Clear;
                const std::span<const FrameGraphTexture> l_WorldTextures = m_WorldUI != nullptr && (layers != nullptr || l_Sprites) ? m_WorldUI->GetWorldTextures() : std::span<const FrameGraphTexture>();
                View* l_View = &view;
                graph.AddPass("Scene", FrameGraphPassType::Raster, [l_Scene, l_Clear, l_Load, l_WorldTextures](FrameGraphPassBuilder& builder)
                {
                    builder.AddColorAttachment({ l_Scene, l_Load, l_Clear });
                    for (const FrameGraphTexture it_Texture : l_WorldTextures)
                    {
                        builder.Read(it_Texture, RHI::ResourceState::ShaderResource);
                    }
                }, [this, l_View, l_Sprites, layers](const FrameGraphContext& context)
                {
                    if (l_Sprites)
                    {
                        m_Renderer2D->DrawScene(context.GetCommands(), *l_View->Submitted, l_View->Draws.View.ViewProjection, l_View->SceneDescription.TextureFormat, l_View->SceneDescription.Width, l_View->SceneDescription.Height, l_View->Options.Hidden);
                    }

                    if (layers != nullptr)
                    {
                        TR_PROFILE_SCOPE("LayerStack::OnRender");
                        for (const Scope<Layer>& it_Layer : *layers)
                        {
                            it_Layer->OnRender(context.GetCommands());
                        }
                    }
                });
            }
        }

        const EntityTargets l_Entities = l_Scene && l_Submitted && view.Options.EntityIDs ? AddEntityPasses(graph, view, l_Passes) : EntityTargets{};
        if (l_Passes.Depth)
        {
            AddDepthPickPass(graph, view, l_Passes);
        }

        if (layers != nullptr)
        {
            TR_PROFILE_SCOPE("LayerStack::OnBuildFrameGraph");
            for (const Scope<Layer>& it_Layer : *layers)
            {
                it_Layer->OnBuildFrameGraph(graph, l_Scene);
            }
        }

        FrameGraphTexture l_Display;
        if (l_Scene && view.DisplayTarget)
        {
            l_Display = graph.ImportTexture("Display", view.DisplayTarget, view.DisplayDescription, view.DisplayState, RHI::ResourceState::ShaderResource);
            AddTonemapPass(graph, l_Scene, l_Display, view.Mapping);
            if (l_Entities.Sprites)
            {
                AddOutlinePass(graph, view, l_Entities, l_Display);
            }

#if TR_DEBUG_DRAW
            if (l_Submitted && view.Options.DebugLines)
            {
                AddDebugLinePass(graph, view, l_Display, l_Passes);
            }
#endif

            if (l_Overlay != ViewOverlay::Needs::Nothing)
            {
                AddOverlayPass(graph, view, l_Display, l_Overlay);
            }

            if (l_Submitted && view.CaptureWanted)
            {
                AddCapturePass(graph, view, l_Display);
            }
        }

        if (scene != nullptr)
        {
            *scene = l_Scene;
        }

        return l_Display;
    }

    // Into this frame's readback slot, which the slot's next frame reads and lets go of
    void Renderer::AddCapturePass(FrameGraph& graph, View& view, FrameGraphTexture display)
    {
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        const std::uint32_t l_Width = view.DisplayDescription.Width;
        const std::uint32_t l_Height = view.DisplayDescription.Height;
        const std::uint64_t l_Size = RHI::GetTextureCopySize(view.DisplayDescription.TextureFormat, l_Width, l_Height);
        m_Device.DestroyBuffer(view.CaptureReadbacks[l_Slot]);

        RHI::BufferDescription l_Description;
        l_Description.Size = l_Size;
        l_Description.Memory = RHI::MemoryType::Readback;
        l_Description.DebugName = "View capture readback";
        view.CaptureReadbacks[l_Slot] = m_Device.CreateBuffer(l_Description);
        view.CaptureWanted = false;
        if (!view.CaptureReadbacks[l_Slot])
        {
            TR_CORE_ERROR("Renderer: no readback buffer for view {}, it is not captured", view.Id);

            return;
        }

        view.CaptureSizes[l_Slot] = glm::uvec2(l_Width, l_Height);
        const FrameGraphBuffer l_Readback = graph.ImportBuffer("View capture readback", view.CaptureReadbacks[l_Slot], l_Size, RHI::ResourceState::CopyDestination, RHI::ResourceState::CopyDestination);
        graph.AddPass("View capture", FrameGraphPassType::Copy, [display, l_Readback](FrameGraphPassBuilder& builder)
        {
            builder.Read(display, RHI::ResourceState::CopySource);
            builder.Write(l_Readback, RHI::ResourceState::CopyDestination);
            builder.SetSideEffect();
        }, [display, l_Readback](const FrameGraphContext& context)
        {
            context.GetCommands().CopyTextureToBuffer(context.GetTexture(display), 0, 0, context.GetBuffer(l_Readback), 0);
        });
    }

    void Renderer::SubmitScene(Scene& scene, const RenderView& camera, const SceneOptions& options, ViewID view)
    {
        View* l_View = FindView(view);
        if (l_View == nullptr)
        {
            return;
        }

        m_Renderer3D->Collect(scene, camera, l_View->Draws, options.Hidden);
        l_View->Options = options;
        l_View->Submitted = &scene;
    }

    // Sprites' IDs go into a target of their own. With nothing picked or outlined the graph culls it
    Renderer::EntityTargets Renderer::AddEntityPasses(FrameGraph& graph, View& view, const Renderer3D::Passes& passes)
    {
        const std::uint32_t l_Width = view.SceneDescription.Width;
        const std::uint32_t l_Height = view.SceneDescription.Height;

        EntityTargets l_Targets;
        l_Targets.Meshes = passes.EntityIDs;
        l_Targets.MeshSamples = passes.EntityIDs ? passes.SampleCount : 0;

        RHI::TextureDescription l_Description;
        l_Description.Width = l_Width;
        l_Description.Height = l_Height;
        l_Description.TextureFormat = Renderer3D::c_EntityIDFormat;
        l_Description.ClearColor = { 0.0f, 0.0f, 0.0f, 0.0f };
        l_Description.DebugName = "Sprite entity IDs";
        l_Targets.Sprites = graph.CreateTexture("Sprite entity IDs", l_Description);

        const FrameGraphTexture l_Sprites = l_Targets.Sprites;
        Scene* l_Scene = view.Submitted;
        const glm::mat4 l_ViewProjection = view.Draws.View.ViewProjection;
        graph.AddPass("Sprite entity IDs", FrameGraphPassType::Raster, [l_Sprites](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ l_Sprites, RHI::LoadOp::Clear, { 0.0f, 0.0f, 0.0f, 0.0f } });
        }, [this, l_Scene, l_ViewProjection, l_Width, l_Height, l_Hidden = view.Options.Hidden](const FrameGraphContext& context)
        {
            m_Renderer2D->DrawSceneIDs(context.GetCommands(), *l_Scene, l_ViewProjection, l_Width, l_Height, l_Hidden);
        });

        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        const std::optional<glm::uvec2> l_Pixel = view.Options.PickPixel;
        if (!l_Pixel || l_Pixel->x >= l_Width || l_Pixel->y >= l_Height || !m_PickPipeline || !view.PickReadbacks[l_Slot])
        {
            return l_Targets;
        }

        view.PickPixels[l_Slot] = *l_Pixel;
        const FrameGraphTexture l_Meshes = l_Targets.Meshes;
        const std::uint32_t l_MeshSamples = l_Targets.MeshSamples;
        const FrameGraphBuffer l_Picked = graph.CreateBuffer("Picked entity", c_PickSize);
        const FrameGraphBuffer l_Readback = graph.ImportBuffer("Picked entity readback", view.PickReadbacks[l_Slot], c_PickSize, RHI::ResourceState::CopyDestination, RHI::ResourceState::CopyDestination);
        const RHI::PipelineHandle l_Pipeline = m_PickPipeline;
        graph.AddPass("Entity pick", FrameGraphPassType::Compute, [l_Sprites, l_Meshes, l_Picked](FrameGraphPassBuilder& builder)
        {
            builder.Read(l_Sprites, RHI::ResourceState::ShaderResource);
            if (l_Meshes)
            {
                builder.Read(l_Meshes, RHI::ResourceState::ShaderResource);
            }

            builder.Write(l_Picked, RHI::ResourceState::UnorderedAccess);
        }, [l_Sprites, l_Meshes, l_MeshSamples, l_Picked, l_Pipeline, l_Pixel](const FrameGraphContext& context)
        {
            PickPushData l_Push;
            l_Push.Sprites = context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Sprites));
            l_Push.Meshes = l_Meshes ? context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Meshes)) : 0;
            l_Push.MeshSamples = l_MeshSamples;
            l_Push.Pixel = { static_cast<std::int32_t>(l_Pixel->x), static_cast<std::int32_t>(l_Pixel->y) };
            l_Push.Output = { context.GetDevice().GetUnorderedAccessIndex(context.GetBuffer(l_Picked)), 0 };

            context.GetCommands().SetPipeline(l_Pipeline);
            context.GetCommands().PushConstants(std::as_bytes(std::span(&l_Push, 1)));
            context.GetCommands().Dispatch(1, 1, 1);
        });

        graph.AddPass("Entity pick readback", FrameGraphPassType::Copy, [l_Picked, l_Readback](FrameGraphPassBuilder& builder)
        {
            builder.Read(l_Picked, RHI::ResourceState::CopySource);
            builder.Write(l_Readback, RHI::ResourceState::CopyDestination);
            builder.SetSideEffect();
        }, [l_Picked, l_Readback](const FrameGraphContext& context)
        {
            context.GetCommands().CopyBuffer(context.GetBuffer(l_Picked), 0, context.GetBuffer(l_Readback), 0, c_PickSize);
        });

        return l_Targets;
    }

    // Nothing is asked of a device that cannot read the depth with the passes' samples
    void Renderer::AddDepthPickPass(FrameGraph& graph, View& view, const Renderer3D::Passes& passes)
    {
        const std::optional<glm::uvec2> l_Pixel = std::exchange(view.DepthPixel, std::nullopt);
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        if (!l_Pixel || l_Pixel->x >= view.SceneDescription.Width || l_Pixel->y >= view.SceneDescription.Height || !m_DepthPickPipeline || !view.DepthReadbacks[l_Slot] || !m_ReadableDepth[passes.SampleCount > 1 ? 1 : 0])
        {
            return;
        }

        view.DepthPicks[l_Slot] = DepthPickResult{ *l_Pixel, 0.0f, view.Draws.View.ViewProjection };
        const FrameGraphTexture l_Depth = passes.Depth;
        const std::uint32_t l_Samples = passes.SampleCount;
        const FrameGraphBuffer l_Picked = graph.CreateBuffer("Picked depth", c_PickSize);
        const FrameGraphBuffer l_Readback = graph.ImportBuffer("Picked depth readback", view.DepthReadbacks[l_Slot], c_PickSize, RHI::ResourceState::CopyDestination, RHI::ResourceState::CopyDestination);
        const RHI::PipelineHandle l_Pipeline = m_DepthPickPipeline;
        graph.AddPass("Depth pick", FrameGraphPassType::Compute, [l_Depth, l_Picked](FrameGraphPassBuilder& builder)
        {
            builder.Read(l_Depth, RHI::ResourceState::ShaderResource);
            builder.Write(l_Picked, RHI::ResourceState::UnorderedAccess);
        }, [l_Depth, l_Samples, l_Picked, l_Pipeline, l_Pixel](const FrameGraphContext& context)
        {
            DepthPickPushData l_Push;
            l_Push.Depth = context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Depth));
            l_Push.DepthSamples = l_Samples;
            l_Push.Pixel = { static_cast<std::int32_t>(l_Pixel->x), static_cast<std::int32_t>(l_Pixel->y) };
            l_Push.Output = { context.GetDevice().GetUnorderedAccessIndex(context.GetBuffer(l_Picked)), 0 };

            context.GetCommands().SetPipeline(l_Pipeline);
            context.GetCommands().PushConstants(std::as_bytes(std::span(&l_Push, 1)));
            context.GetCommands().Dispatch(1, 1, 1);
        });

        graph.AddPass("Depth pick readback", FrameGraphPassType::Copy, [l_Picked, l_Readback](FrameGraphPassBuilder& builder)
        {
            builder.Read(l_Picked, RHI::ResourceState::CopySource);
            builder.Write(l_Readback, RHI::ResourceState::CopyDestination);
            builder.SetSideEffect();
        }, [l_Picked, l_Readback](const FrameGraphContext& context)
        {
            context.GetCommands().CopyBuffer(context.GetBuffer(l_Picked), 0, context.GetBuffer(l_Readback), 0, c_PickSize);
        });
    }

    // Over the tonemapped image and under the UI. The IDs are sorted for the shader's binary search
    void Renderer::AddOutlinePass(FrameGraph& graph, const View& view, const EntityTargets& targets, FrameGraphTexture display)
    {
        std::vector<std::uint32_t> l_Outlined(view.Options.Outlined.begin(), view.Options.Outlined.end());
        std::erase(l_Outlined, ToPickID(entt::null));
        std::ranges::sort(l_Outlined);
        l_Outlined.erase(std::ranges::unique(l_Outlined).begin(), l_Outlined.end());
        if (l_Outlined.empty() || !m_OutlinePipeline)
        {
            return;
        }

        const RHI::UploadAllocation l_Upload = m_Device.AllocateUpload(l_Outlined.size() * sizeof(std::uint32_t), 16);
        if (l_Upload.Data.empty() || l_Upload.ShaderResourceIndex == RHI::c_NoBindlessIndex)
        {
            TR_CORE_ERROR("Renderer: no upload memory for {} outlined entities, no outline this frame", l_Outlined.size());

            return;
        }

        std::memcpy(l_Upload.Data.data(), l_Outlined.data(), l_Outlined.size() * sizeof(std::uint32_t));

        OutlinePushData l_Push;
        l_Push.MeshSamples = targets.MeshSamples;
        l_Push.SelectedCount = static_cast<std::uint32_t>(l_Outlined.size());
        l_Push.Selected = { l_Upload.ShaderResourceIndex, 0 };
        l_Push.SelectedOffset = static_cast<std::uint32_t>(l_Upload.Offset);
        l_Push.Size = { static_cast<std::int32_t>(view.SceneDescription.Width), static_cast<std::int32_t>(view.SceneDescription.Height) };
        l_Push.Color = c_OutlineColor;

        const FrameGraphTexture l_Sprites = targets.Sprites;
        const FrameGraphTexture l_Meshes = targets.Meshes;
        const RHI::PipelineHandle l_Pipeline = m_OutlinePipeline;
        graph.AddPass("Selection outline", FrameGraphPassType::Raster, [display, l_Sprites, l_Meshes](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ display, RHI::LoadOp::Load });
            builder.Read(l_Sprites, RHI::ResourceState::ShaderResource);
            if (l_Meshes)
            {
                builder.Read(l_Meshes, RHI::ResourceState::ShaderResource);
            }
        }, [l_Push, l_Sprites, l_Meshes, l_Pipeline](const FrameGraphContext& context)
        {
            OutlinePushData l_Data = l_Push;
            l_Data.Sprites = context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Sprites));
            l_Data.Meshes = l_Meshes ? context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Meshes)) : 0;

            context.GetCommands().SetPipeline(l_Pipeline);
            context.GetCommands().PushConstants(std::as_bytes(std::span(&l_Data, 1)));
            context.GetCommands().Draw(3, 1, 0, 0);
        });
    }

#if TR_DEBUG_DRAW
    // Uploaded once for every view that draws them, depth-tested lines first
    void Renderer::PrepareDebugLines()
    {
        m_DebugLines = {};
        const std::span<const DebugVertex> l_Test = DebugDrawBuffer::GetVertices(DebugDepth::Test);
        const std::span<const DebugVertex> l_OnTop = DebugDrawBuffer::GetVertices(DebugDepth::OnTop);
        const bool l_Wanted = std::ranges::any_of(m_Views, [](const Scope<View>& entry) { return entry->Submitted != nullptr && entry->Options.DebugLines; });
        if ((l_Test.empty() && l_OnTop.empty()) || !l_Wanted || !m_DebugLinePipeline)
        {
            return;
        }

        const std::uint64_t l_Size = (l_Test.size() + l_OnTop.size()) * sizeof(DebugVertex);
        const RHI::UploadAllocation l_Upload = m_Device.AllocateUpload(l_Size, 16);
        if (l_Upload.Data.empty() || l_Upload.ShaderResourceIndex == RHI::c_NoBindlessIndex)
        {
            TR_CORE_ERROR("Renderer: no upload memory for {} debug lines, none drawn this frame", (l_Test.size() + l_OnTop.size()) / 2);

            return;
        }

        std::memcpy(l_Upload.Data.data(), l_Test.data(), l_Test.size_bytes());
        std::memcpy(l_Upload.Data.data() + l_Test.size_bytes(), l_OnTop.data(), l_OnTop.size_bytes());
        m_DebugLines.Buffer = l_Upload.ShaderResourceIndex;
        m_DebugLines.TestOffset = static_cast<std::uint32_t>(l_Upload.Offset);
        m_DebugLines.TestVertices = static_cast<std::uint32_t>(l_Test.size());
        m_DebugLines.OnTopOffset = static_cast<std::uint32_t>(l_Upload.Offset + l_Test.size_bytes());
        m_DebugLines.OnTopVertices = static_cast<std::uint32_t>(l_OnTop.size());
    }

    // A device that cannot read the depth draws every line on top
    void Renderer::AddDebugLinePass(FrameGraph& graph, const View& view, FrameGraphTexture display, const Renderer3D::Passes& passes)
    {
        if (m_DebugLines.Buffer == RHI::c_NoBindlessIndex)
        {
            return;
        }

        const bool l_Readable = passes.Depth && m_ReadableDepth[passes.SampleCount > 1 ? 1 : 0];
        if (passes.Depth && !l_Readable && !std::exchange(m_ReportedNoDebugDepth, true))
        {
            TR_CORE_WARN("Renderer: {} cannot read {} depth with {} sample(s), debug lines draw on top", ToString(m_Device.GetInfo().API), RHI::ToString(Renderer3D::c_DepthFormat), passes.SampleCount);
        }

        DebugLinePushData l_Push;
        for (glm::length_t it_Column = 0; it_Column < 4; ++it_Column)
        {
            l_Push.ViewProjection[static_cast<std::size_t>(it_Column)] = view.Draws.View.ViewProjection[it_Column];
        }

        l_Push.Vertices = { m_DebugLines.Buffer, 0 };
        const FrameGraphTexture l_Depth = l_Readable ? passes.Depth : FrameGraphTexture{};
        const std::uint32_t l_Samples = l_Readable ? passes.SampleCount : 0;
        const DebugLines l_Lines = m_DebugLines;
        const RHI::PipelineHandle l_Pipeline = m_DebugLinePipeline;
        graph.AddPass("Debug lines", FrameGraphPassType::Raster, [display, l_Depth](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ display, RHI::LoadOp::Load });
            if (l_Depth)
            {
                builder.Read(l_Depth, RHI::ResourceState::ShaderResource);
            }
        }, [l_Push, l_Depth, l_Samples, l_Lines, l_Pipeline](const FrameGraphContext& context)
        {
            RHI::CommandList& l_Commands = context.GetCommands();
            l_Commands.SetPipeline(l_Pipeline);

            DebugLinePushData l_Data = l_Push;
            if (l_Lines.TestVertices > 0)
            {
                l_Data.VertexOffset = l_Lines.TestOffset;
                l_Data.Depth = l_Depth ? context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Depth)) : 0;
                l_Data.DepthSamples = l_Samples;
                l_Commands.PushConstants(std::as_bytes(std::span(&l_Data, 1)));
                l_Commands.Draw(l_Lines.TestVertices, 1, 0, 0);
            }

            if (l_Lines.OnTopVertices > 0)
            {
                l_Data.VertexOffset = l_Lines.OnTopOffset;
                l_Data.Depth = 0;
                l_Data.DepthSamples = 0;
                l_Commands.PushConstants(std::as_bytes(std::span(&l_Data, 1)));
                l_Commands.Draw(l_Lines.OnTopVertices, 1, 0, 0);
            }
        });
    }
#endif

    // That frame is c_FramesInFlight behind and BeginFrame has waited for it, so reading never stalls
    void Renderer::ReadPick(View& view)
    {
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        const std::optional<glm::uvec2> l_Pixel = std::exchange(view.PickPixels[l_Slot], std::nullopt);
        if (!l_Pixel)
        {
            return;
        }

        const std::span<const std::byte> l_Data = m_Device.GetMappedData(view.PickReadbacks[l_Slot]);
        if (l_Data.size() < sizeof(std::uint32_t))
        {
            return;
        }

        std::uint32_t l_ID = 0;
        std::memcpy(&l_ID, l_Data.data(), sizeof(l_ID));
        view.Pick = PickResult{ *l_Pixel, FromPickID(l_ID) };
    }

    void Renderer::ReadDepthPick(View& view)
    {
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        std::optional<DepthPickResult> l_Pick = std::exchange(view.DepthPicks[l_Slot], std::nullopt);
        const std::span<const std::byte> l_Data = l_Pick ? m_Device.GetMappedData(view.DepthReadbacks[l_Slot]) : std::span<const std::byte>();
        if (l_Data.size() < sizeof(float))
        {
            return;
        }

        std::memcpy(&l_Pick->Depth, l_Data.data(), sizeof(float));
        view.Depth = l_Pick;
    }

    // Rows are packed tight, as the copy left each aligned. The display is always RGBA8Unorm
    void Renderer::ReadCapture(View& view)
    {
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        const std::optional<glm::uvec2> l_Size = std::exchange(view.CaptureSizes[l_Slot], std::nullopt);
        if (!l_Size)
        {
            return;
        }

        const std::span<const std::byte> l_Data = m_Device.GetMappedData(view.CaptureReadbacks[l_Slot]);
        const std::uint64_t l_Pitch = RHI::GetTextureCopyRowPitch(c_DisplayFormat, l_Size->x);
        const std::size_t l_Row = static_cast<std::size_t>(l_Size->x) * 4;
        if (l_Data.size() >= l_Pitch * l_Size->y)
        {
            ViewCapture l_Capture{ l_Size->x, l_Size->y, std::vector<std::byte>(l_Row * l_Size->y) };
            for (std::uint32_t it_Row = 0; it_Row < l_Size->y; ++it_Row)
            {
                std::memcpy(l_Capture.Pixels.data() + l_Row * it_Row, l_Data.data() + l_Pitch * it_Row, l_Row);
            }

            view.Captured = std::move(l_Capture);
        }

        m_Device.DestroyBuffer(view.CaptureReadbacks[l_Slot]);
        view.CaptureReadbacks[l_Slot] = {};
    }

    void Renderer::RequestCapture(ViewID view)
    {
        if (View* l_View = FindView(view))
        {
            l_View->CaptureWanted = true;
        }
    }

    std::optional<ViewCapture> Renderer::TakeCapture(ViewID view)
    {
        View* l_View = FindView(view);

        return l_View != nullptr ? std::exchange(l_View->Captured, std::nullopt) : std::nullopt;
    }

    // Each eye's view is made again at a new size, and the tone map's pipeline for a new format
    void Renderer::SetHeadsetEyes(std::span<const HeadsetEye> eyes)
    {
        m_HeadsetEyes.assign(eyes.begin(), eyes.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(eyes.size(), c_HeadsetEyes)));
        for (std::size_t it_Eye = 0; it_Eye < m_HeadsetEyes.size(); ++it_Eye)
        {
            const HeadsetEye& l_Eye = m_HeadsetEyes[it_Eye];
            ViewID& l_ID = m_HeadsetViews[it_Eye];
            const View* l_View = l_ID != c_MainView ? FindView(l_ID) : nullptr;
            if (l_View != nullptr && l_View->RequestedWidth == l_Eye.Width && l_View->RequestedHeight == l_Eye.Height)
            {
                continue;
            }

            if (l_View != nullptr)
            {
                DestroyView(l_ID);
            }

            l_ID = AddView(m_NextViewId++, l_Eye.Width, l_Eye.Height, true);
        }

        if (!m_HeadsetEyes.empty() && m_HeadsetEyes.front().Format != m_HeadsetTonemapFormat)
        {
            m_Device.DestroyPipeline(m_HeadsetTonemapPipeline);
            m_HeadsetTonemapFormat = m_HeadsetEyes.front().Format;
            m_HeadsetTonemapPipeline = CreateFullscreenPipeline("Tonemap", m_HeadsetTonemapFormat, "Renderer headset tonemap", "the eyes show only what layers draw over them");
        }
    }

    std::span<const ViewID> Renderer::GetHeadsetViews() const
    {
        return std::span<const ViewID>(m_HeadsetViews).first(m_HeadsetEyes.size());
    }

    RenderView Renderer::GetHeadsetRenderView(std::uint32_t eye, const glm::mat4& origin, float nearPlane) const
    {
        TR_CORE_ASSERT(eye < m_HeadsetEyes.size(), "GetHeadsetRenderView for eye {}, while {} eye(s) draw.", eye, m_HeadsetEyes.size());
        if (eye >= m_HeadsetEyes.size())
        {
            return {};
        }

        return RenderView::FromEye(origin * m_HeadsetEyes[eye].Pose, m_HeadsetEyes[eye].Tangents, nearPlane);
    }

    std::optional<ViewCapture> Renderer::TakeHeadsetCapture(std::uint32_t eye)
    {
        return eye < m_HeadsetCaptures.size() ? std::exchange(m_HeadsetCaptures[eye].Captured, std::nullopt) : std::nullopt;
    }

    // The scene submitted to each eye's view is tone mapped into the eye, or else the eye is cleared.
    // Then every layer draws over it. The runtime takes it as a render target
    void Renderer::AddHeadsetPasses(LayerStack& layers)
    {
        m_HeadsetDrawn = !m_HeadsetEyes.empty();
        const bool l_Capture = m_HeadsetDrawn && std::exchange(m_HeadsetCaptureWanted, false);
        FrameGraph& l_Graph = *m_FrameGraph;
        for (std::uint32_t it_Eye = 0; it_Eye < m_HeadsetEyes.size(); ++it_Eye)
        {
            const HeadsetEye& l_Eye = m_HeadsetEyes[it_Eye];
            RHI::TextureDescription l_Description = GetOutputDescription(l_Eye.Width, l_Eye.Height, l_Eye.Format);
            l_Description.Usage = l_Description.Usage | RHI::TextureUsage::CopySource;
            l_Description.DebugName = c_HeadsetEyeNames[it_Eye];

            const FrameGraphTexture l_Target = l_Graph.ImportTexture(c_HeadsetEyeNames[it_Eye], l_Eye.Texture, l_Description, l_Eye.State, RHI::ResourceState::RenderTarget);
            View* l_View = FindView(m_HeadsetViews[it_Eye]);
            FrameGraphTexture l_Scene;
            if (l_View != nullptr && l_View->Headset && l_View->Submitted != nullptr)
            {
                static_cast<void>(AddViewPasses(l_Graph, *l_View, nullptr, &l_Scene));
            }

            if (l_Scene)
            {
                AddTonemapPass(l_Graph, l_Scene, l_Target, l_View->Mapping, m_HeadsetTonemapPipeline, IsSrgb(l_Eye.Format));
            }

            l_Graph.AddPass(c_HeadsetEyeNames[it_Eye], FrameGraphPassType::Raster, [l_Target, l_Load = l_Scene ? RHI::LoadOp::Load : RHI::LoadOp::Clear](FrameGraphPassBuilder& builder)
            {
                builder.AddColorAttachment({ l_Target, l_Load, c_HeadsetClearColor });
            }, [&layers, it_Eye](const FrameGraphContext& context)
            {
                RHI::CommandList& l_Commands = context.GetCommands();
                for (const Scope<Layer>& it_Layer : layers)
                {
                    TR_GPU_LABEL(l_Commands, it_Layer->GetName());
                    it_Layer->OnRenderHeadset(l_Commands, it_Eye, context.GetWidth(), context.GetHeight());
                }
            });

            if (l_Capture)
            {
                AddHeadsetCapturePass(it_Eye, l_Target, l_Description);
            }
        }

        m_HeadsetEyes.clear();
    }

    // As a view's capture, into a readback for this frame's slot, read c_FramesInFlight frames later
    void Renderer::AddHeadsetCapturePass(std::uint32_t eye, FrameGraphTexture target, const RHI::TextureDescription& description)
    {
        HeadsetCapture& l_Capture = m_HeadsetCaptures[eye];
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        const std::uint64_t l_Size = RHI::GetTextureCopySize(description.TextureFormat, description.Width, description.Height);
        m_Device.DestroyBuffer(l_Capture.Readbacks[l_Slot]);

        RHI::BufferDescription l_Description;
        l_Description.Size = l_Size;
        l_Description.Memory = RHI::MemoryType::Readback;
        l_Description.DebugName = "Headset capture readback";
        l_Capture.Readbacks[l_Slot] = m_Device.CreateBuffer(l_Description);
        if (!l_Capture.Readbacks[l_Slot])
        {
            TR_CORE_ERROR("Renderer: no readback buffer for the {}, it is not captured", c_HeadsetEyeNames[eye]);

            return;
        }

        l_Capture.Copied[l_Slot] = description;
        FrameGraph& l_Graph = *m_FrameGraph;
        const FrameGraphBuffer l_Readback = l_Graph.ImportBuffer("Headset capture readback", l_Capture.Readbacks[l_Slot], l_Size, RHI::ResourceState::CopyDestination, RHI::ResourceState::CopyDestination);
        l_Graph.AddPass("Headset capture", FrameGraphPassType::Copy, [target, l_Readback](FrameGraphPassBuilder& builder)
        {
            builder.Read(target, RHI::ResourceState::CopySource);
            builder.Write(l_Readback, RHI::ResourceState::CopyDestination);
            builder.SetSideEffect();
        }, [target, l_Readback](const FrameGraphContext& context)
        {
            context.GetCommands().CopyTextureToBuffer(context.GetTexture(target), 0, 0, context.GetBuffer(l_Readback), 0);
        });
    }

    // The rows as the eye's format stores them, without the copy's padding
    void Renderer::ReadHeadsetCaptures()
    {
        const std::size_t l_Slot = static_cast<std::size_t>(m_FrameCount % RHI::c_FramesInFlight);
        for (HeadsetCapture& it_Capture : m_HeadsetCaptures)
        {
            const std::optional<RHI::TextureDescription> l_Copied = std::exchange(it_Capture.Copied[l_Slot], std::nullopt);
            if (!l_Copied)
            {
                continue;
            }

            const std::span<const std::byte> l_Data = m_Device.GetMappedData(it_Capture.Readbacks[l_Slot]);
            const std::uint64_t l_Pitch = RHI::GetTextureCopyRowPitch(l_Copied->TextureFormat, l_Copied->Width);
            const std::size_t l_Row = static_cast<std::size_t>(l_Copied->Width) * RHI::GetFormatSize(l_Copied->TextureFormat);
            if (l_Data.size() >= l_Pitch * l_Copied->Height)
            {
                ViewCapture l_Capture{ l_Copied->Width, l_Copied->Height, std::vector<std::byte>(l_Row * l_Copied->Height) };
                for (std::uint32_t it_Row = 0; it_Row < l_Copied->Height; ++it_Row)
                {
                    std::memcpy(l_Capture.Pixels.data() + l_Row * it_Row, l_Data.data() + l_Pitch * it_Row, l_Row);
                }

                it_Capture.Captured = std::move(l_Capture);
            }

            m_Device.DestroyBuffer(it_Capture.Readbacks[l_Slot]);
            it_Capture.Readbacks[l_Slot] = {};
        }
    }

    void Renderer::RequestDepthPick(glm::uvec2 pixel, ViewID view)
    {
        if (View* l_View = FindView(view))
        {
            l_View->DepthPixel = pixel;
        }
    }

    std::optional<DepthPickResult> Renderer::TakeDepthPick(ViewID view)
    {
        View* l_View = FindView(view);

        return l_View != nullptr ? std::exchange(l_View->Depth, std::nullopt) : std::nullopt;
    }

    std::optional<PickResult> Renderer::TakePickResult(ViewID view)
    {
        View* l_View = FindView(view);

        return l_View != nullptr ? std::exchange(l_View->Pick, std::nullopt) : std::nullopt;
    }

    void Renderer::AddTonemapPass(FrameGraph& graph, FrameGraphTexture scene, FrameGraphTexture target, const ToneMapping& toneMapping) const
    {
        AddTonemapPass(graph, scene, target, toneMapping, m_TonemapPipeline, false);
    }

    void Renderer::AddTonemapPass(FrameGraph& graph, FrameGraphTexture scene, FrameGraphTexture target, const ToneMapping& toneMapping, RHI::PipelineHandle pipeline, bool linear) const
    {
        const RHI::PipelineHandle l_Pipeline = pipeline;
        const float l_Exposure = GetExposureScale(toneMapping.ExposureEV100);
        const std::uint32_t l_Curve = static_cast<std::uint32_t>(toneMapping.Curve);
        graph.AddPass("Tonemap", FrameGraphPassType::Raster, [scene, target, l_Pipeline](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ target, l_Pipeline ? RHI::LoadOp::DontCare : RHI::LoadOp::Clear });
            builder.Read(scene, RHI::ResourceState::ShaderResource);
        }, [scene, l_Pipeline, l_Exposure, l_Curve, linear](const FrameGraphContext& context)
        {
            if (!l_Pipeline)
            {
                return;
            }

            TonemapPushData l_PushData;
            l_PushData.Scene = { context.GetDevice().GetShaderResourceIndex(context.GetTexture(scene)), 0 };
            l_PushData.Exposure = l_Exposure;
            l_PushData.Curve = l_Curve;
            l_PushData.Linear = linear ? 1 : 0;

            context.GetCommands().SetPipeline(l_Pipeline);
            context.GetCommands().PushConstants(std::as_bytes(std::span(&l_PushData, 1)));
            context.GetCommands().Draw(3, 1, 0, 0);
        });
    }

    // The stencil target comes from the graph's pool, and only for a frame that clips through it
    void Renderer::AddOverlayPass(FrameGraph& graph, const View& view, FrameGraphTexture display, ViewOverlay::Needs needs)
    {
        FrameGraphTexture l_Stencil;
        if (needs == ViewOverlay::Needs::ColorAndStencil)
        {
            RHI::TextureDescription l_Description;
            l_Description.Width = view.Width;
            l_Description.Height = view.Height;
            l_Description.TextureFormat = c_OverlayStencilFormat;
            l_Description.DebugName = "Overlay stencil";
            l_Stencil = graph.CreateTexture("Overlay stencil", l_Description);
        }

        ViewOverlay* l_Overlay = m_Overlay;
        const ViewID l_View = view.Id;
        const std::uint32_t l_Width = view.Width;
        const std::uint32_t l_Height = view.Height;
        graph.AddPass("Overlay", FrameGraphPassType::Raster, [display, l_Stencil](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ display, RHI::LoadOp::Load });
            if (l_Stencil)
            {
                builder.SetDepthAttachment({ l_Stencil, RHI::LoadOp::Clear, 0.0f, 0 });
            }
        }, [l_Overlay, l_View, l_Width, l_Height, l_Stencil](const FrameGraphContext& context)
        {
            TR_GPU_LABEL(context.GetCommands(), "Game UI");
            l_Overlay->Draw(context.GetCommands(), l_View, l_Width, l_Height, static_cast<bool>(l_Stencil));
        });
    }

    // One display texel per output pixel, so the tone mapped scene reaches the output as written
    void Renderer::AddOutputPass(FrameGraphTexture display, RHI::TextureHandle output, LayerStack& layers)
    {
        const std::uint32_t l_Width = GetOutputWidth();
        const std::uint32_t l_Height = GetOutputHeight();

        // A swap chain recreated while acquiring can differ for one frame, which shows the clear colour
        const View& l_Main = *m_Views.front();
        const bool l_Copy = m_SceneCopy && m_CopyPipeline && display && l_Main.Width == l_Width && l_Main.Height == l_Height;

        FrameGraph& l_Graph = *m_FrameGraph;
        const FrameGraphTexture l_Output = l_Graph.ImportTexture("Output", output, GetOutputDescription(l_Width, l_Height, GetOutputFormat()), RHI::ResourceState::Undefined, m_SwapChain ? RHI::ResourceState::Present : RHI::ResourceState::RenderTarget);
        l_Graph.AddPass("Output", FrameGraphPassType::Raster, [this, l_Output, l_Copy](FrameGraphPassBuilder& builder)
        {
            builder.AddColorAttachment({ l_Output, l_Copy ? RHI::LoadOp::DontCare : RHI::LoadOp::Clear, m_ClearColor });
            for (const FrameGraphTexture it_Display : m_Displays)
            {
                builder.Read(it_Display, RHI::ResourceState::ShaderResource);
            }
        }, [this, display, l_Copy, &layers](const FrameGraphContext& context)
        {
            RHI::CommandList& l_Commands = context.GetCommands();
            if (l_Copy)
            {
                const std::array<std::uint32_t, 2> l_PushData{ context.GetDevice().GetShaderResourceIndex(context.GetTexture(display)), 0 };

                l_Commands.SetPipeline(m_CopyPipeline);
                l_Commands.PushConstants(std::as_bytes(std::span(l_PushData)));
                l_Commands.Draw(3, 1, 0, 0);
            }

            TR_PROFILE_SCOPE("LayerStack::OnRenderUI");
            for (const Scope<Layer>& it_Layer : layers)
            {
                TR_GPU_LABEL(l_Commands, it_Layer->GetName());
                it_Layer->OnRenderUI(l_Commands);
            }
        });
    }

    // Minimized and zero-sized windows are skipped. A swap chain left unacquired ignores Present
    void Renderer::AddAddedOutputPasses()
    {
        FrameGraph& l_Graph = *m_FrameGraph;
        for (Output& it_Output : m_Outputs)
        {
            if (it_Output.Target->GetWidth() == 0 || it_Output.Target->GetHeight() == 0 || it_Output.Target->IsMinimized())
            {
                continue;
            }

            const RHI::TextureHandle l_Texture = it_Output.SwapChain ? it_Output.SwapChain->AcquireNextTexture() : it_Output.Offscreen;
            if (!l_Texture)
            {
                continue;
            }

            const std::uint32_t l_Width = it_Output.SwapChain ? it_Output.SwapChain->GetWidth() : it_Output.Width;
            const std::uint32_t l_Height = it_Output.SwapChain ? it_Output.SwapChain->GetHeight() : it_Output.Height;

            const FrameGraphTexture l_Output = l_Graph.ImportTexture("Added output", l_Texture, GetOutputDescription(l_Width, l_Height, GetOutputFormat()), RHI::ResourceState::Undefined, it_Output.SwapChain ? RHI::ResourceState::Present : RHI::ResourceState::RenderTarget);
            const Output* l_Added = &it_Output;
            l_Graph.AddPass("Added output", FrameGraphPassType::Raster, [this, l_Output, l_Added](FrameGraphPassBuilder& builder)
            {
                builder.AddColorAttachment({ l_Output, RHI::LoadOp::Clear, l_Added->ClearColor });
                for (const FrameGraphTexture it_Display : m_Displays)
                {
                    builder.Read(it_Display, RHI::ResourceState::ShaderResource);
                }
            }, [l_Added](const FrameGraphContext& context)
            {
                if (l_Added->Callback)
                {
                    l_Added->Callback(context.GetCommands(), context.GetWidth(), context.GetHeight());
                }
            });
        }
    }

    // Extra windows present without vsync, so only the main window paces the frame
    std::uint32_t Renderer::AddOutput(Window& window, const std::array<float, 4>& clearColor, OutputCallback callback)
    {
        Output l_Output;
        l_Output.Id = m_NextOutputId;
        l_Output.Target = &window;
        l_Output.Width = std::max(window.GetWidth(), 1u);
        l_Output.Height = std::max(window.GetHeight(), 1u);
        l_Output.ClearColor = clearColor;
        l_Output.Callback = std::move(callback);

        if (window.GetNativeHandle() != nullptr)
        {
            RHI::SwapChainSpecification l_Specification;
            l_Specification.NativeWindow = window.GetNativeHandle();
            l_Specification.Width = l_Output.Width;
            l_Specification.Height = l_Output.Height;
            l_Specification.VSync = false;

            l_Output.SwapChain = m_Device.CreateSwapChain(l_Specification);
            if (!l_Output.SwapChain)
            {
                TR_CORE_ERROR("Renderer: {} cannot present to an added window", ToString(m_Device.GetInfo().API));

                return 0;
            }

            // Callbacks draw with pipelines built for the main window's format
            if (l_Output.SwapChain->GetFormat() != GetOutputFormat())
            {
                TR_CORE_ERROR("Renderer: an added window presents {}, but the main window presents {}", RHI::ToString(l_Output.SwapChain->GetFormat()), RHI::ToString(GetOutputFormat()));

                return 0;
            }
        }
        else
        {
            l_Output.Offscreen = CreateOutputTarget(l_Output.Width, l_Output.Height, "Renderer added output");
        }

        if (l_Output.SwapChain)
        {
            l_Output.SwapChain->SetBlocking(!m_HeadsetPaced);
        }

        ++m_NextOutputId;
        m_Outputs.push_back(std::move(l_Output));

        return m_Outputs.back().Id;
    }

    // Between frames only, since a swap chain waits for the GPU as it goes
    void Renderer::RemoveOutput(std::uint32_t output)
    {
        const auto l_Output = std::ranges::find(m_Outputs, output, &Output::Id);
        if (l_Output == m_Outputs.end())
        {
            return;
        }

        DestroyOutput(*l_Output);
        m_Outputs.erase(l_Output);
    }

    void Renderer::DestroyOutput(Output& output)
    {
        output.SwapChain.reset();
        m_Device.DestroyTexture(output.Offscreen);
        output.Offscreen = {};
    }

    ViewID Renderer::CreateView(std::uint32_t width, std::uint32_t height)
    {
        return AddView(m_NextViewId++, width, height);
    }

    void Renderer::DestroyView(ViewID view)
    {
        if (view == c_MainView)
        {
            TR_CORE_ERROR("Renderer: the main view cannot be destroyed");

            return;
        }

        const auto a_View = std::ranges::find(m_Views, view, [](const Scope<View>& entry) { return entry->Id; });
        TR_CORE_ASSERT(a_View != m_Views.end(), "Renderer view {} is destroyed but does not exist.", view);
        if (a_View == m_Views.end())
        {
            return;
        }

        DestroyViewResources(**a_View);
        m_Views.erase(a_View);
    }

    bool Renderer::HasView(ViewID view) const
    {
        return std::ranges::any_of(m_Views, [view](const Scope<View>& entry) { return entry->Id == view; });
    }

    ViewID Renderer::AddView(ViewID id, std::uint32_t width, std::uint32_t height, bool headset)
    {
        Scope<View> l_View = CreateScope<View>();
        l_View->Id = id;
        l_View->Headset = headset;
        l_View->RequestedWidth = width;
        l_View->RequestedHeight = height;
        CreateViewTargets(*l_View);

        RHI::BufferDescription l_Readback;
        l_Readback.Size = c_PickSize;
        l_Readback.Usage = RHI::BufferUsage::CopyDestination;
        l_Readback.Memory = RHI::MemoryType::Readback;
        l_Readback.DebugName = "Picked entity readback";
        for (RHI::BufferHandle& it_Readback : l_View->PickReadbacks)
        {
            it_Readback = m_Device.CreateBuffer(l_Readback);
        }

        l_Readback.DebugName = "Picked depth readback";
        for (RHI::BufferHandle& it_Readback : l_View->DepthReadbacks)
        {
            it_Readback = m_Device.CreateBuffer(l_Readback);
        }

        m_Views.push_back(std::move(l_View));

        return id;
    }

    // Through the release queue, so a frame in flight never loses what it draws with
    void Renderer::DestroyViewResources(View& view)
    {
        view.Draws.Clear();
        m_Device.DestroyTexture(view.SceneTarget);
        m_Device.DestroyTexture(view.DisplayTarget);
        view.SceneTarget = {};
        view.DisplayTarget = {};
        for (RHI::BufferHandle& it_Readback : view.PickReadbacks)
        {
            m_Device.DestroyBuffer(it_Readback);
            it_Readback = {};
        }

        for (RHI::BufferHandle& it_Readback : view.DepthReadbacks)
        {
            m_Device.DestroyBuffer(it_Readback);
            it_Readback = {};
        }

        for (RHI::BufferHandle& it_Readback : view.CaptureReadbacks)
        {
            m_Device.DestroyBuffer(it_Readback);
            it_Readback = {};
        }
    }

    Renderer::View* Renderer::FindView(ViewID view) const
    {
        const auto a_View = std::ranges::find(m_Views, view, [](const Scope<View>& entry) { return entry->Id; });
        TR_CORE_ASSERT(a_View != m_Views.end(), "Renderer view {} does not exist.", view);

        return a_View != m_Views.end() ? a_View->get() : nullptr;
    }

    const SceneDrawList& Renderer::GetSceneDraws(ViewID view) const
    {
        const View* l_View = FindView(view);

        return (l_View != nullptr ? *l_View : *m_Views.front()).Draws;
    }

    void Renderer::SetToneMapping(const ToneMapping& toneMapping, ViewID view)
    {
        if (View* l_View = FindView(view))
        {
            l_View->Mapping = toneMapping;
        }
    }

    const ToneMapping& Renderer::GetToneMapping(ViewID view) const
    {
        const View* l_View = FindView(view);

        return (l_View != nullptr ? *l_View : *m_Views.front()).Mapping;
    }

    RHI::TextureHandle Renderer::GetSceneTarget(ViewID view) const
    {
        const View* l_View = FindView(view);

        return l_View != nullptr ? l_View->SceneTarget : RHI::TextureHandle{};
    }

    RHI::TextureHandle Renderer::GetDisplayTarget(ViewID view) const
    {
        const View* l_View = FindView(view);

        return l_View != nullptr ? l_View->DisplayTarget : RHI::TextureHandle{};
    }

    std::uint32_t Renderer::GetSceneWidth(ViewID view) const
    {
        const View* l_View = FindView(view);

        return l_View != nullptr ? l_View->Width : 0;
    }

    std::uint32_t Renderer::GetSceneHeight(ViewID view) const
    {
        const View* l_View = FindView(view);

        return l_View != nullptr ? l_View->Height : 0;
    }

    void Renderer::SetWorldUISource(WorldUISource* source)
    {
        m_WorldUI = source;
        m_Renderer2D->SetWorldUISource(source);
        m_Renderer3D->SetWorldUISource(source);
    }

    RHI::Format Renderer::GetSceneFormat() const
    {
        return c_SceneFormat;
    }

    RHI::Format Renderer::GetDisplayFormat() const
    {
        return c_DisplayFormat;
    }

    RHI::Format Renderer::GetOutputFormat() const
    {
        return m_SwapChain ? m_SwapChain->GetFormat() : RHI::Format::BGRA8Unorm;
    }

    // Taken between frames. A width and height of 0 make the view follow the output again
    void Renderer::SetSceneSize(std::uint32_t width, std::uint32_t height, ViewID view)
    {
        if (View* l_View = FindView(view))
        {
            l_View->RequestedWidth = width;
            l_View->RequestedHeight = height;
        }
    }

    std::uint32_t Renderer::GetWantedWidth(const View& view) const
    {
        return view.RequestedWidth > 0 && view.RequestedHeight > 0 ? view.RequestedWidth : GetOutputWidth();
    }

    std::uint32_t Renderer::GetWantedHeight(const View& view) const
    {
        return view.RequestedWidth > 0 && view.RequestedHeight > 0 ? view.RequestedHeight : GetOutputHeight();
    }

    std::uint32_t Renderer::GetOutputWidth() const
    {
        return m_SwapChain ? m_SwapChain->GetWidth() : std::max(m_TargetWidth, 1u);
    }

    std::uint32_t Renderer::GetOutputHeight() const
    {
        return m_SwapChain ? m_SwapChain->GetHeight() : std::max(m_TargetHeight, 1u);
    }

    // The headset's display, not the window's, then decides when the next frame starts
    void Renderer::SetHeadsetPaced(bool paced)
    {
        if (paced == m_HeadsetPaced)
        {
            return;
        }

        m_HeadsetPaced = paced;
        if (m_SwapChain)
        {
            m_SwapChain->SetVSync(m_VSync && !paced);
            m_SwapChain->SetBlocking(!paced);
        }

        for (ViewID& it_View : m_HeadsetViews)
        {
            if (!paced && it_View != c_MainView)
            {
                DestroyView(it_View);
                it_View = c_MainView;
            }
        }

        for (const Output& it_Output : m_Outputs)
        {
            if (it_Output.SwapChain)
            {
                it_Output.SwapChain->SetBlocking(!paced);
            }
        }

        TR_CORE_TRACE("Renderer: the {} paces the frame", paced ? "headset" : "window");
    }

    void Renderer::SetVSync(bool enabled)
    {
        s_VSyncVariable.Set(enabled);
    }

    bool Renderer::IsVSync() const
    {
        return s_VSyncVariable.Get();
    }

    // Applied between frames, where nothing in flight uses the old swap chain images
    void Renderer::FollowWindow()
    {
        const bool l_VSync = s_VSyncVariable.Get();
        if (l_VSync != m_VSync)
        {
            m_VSync = l_VSync;
            if (m_SwapChain)
            {
                m_SwapChain->SetVSync(m_VSync && !m_HeadsetPaced);
            }

            TR_CORE_INFO("Renderer: vsync {}", m_VSync ? "on" : "off");
        }

        if (m_Window.GetWidth() != m_TargetWidth || m_Window.GetHeight() != m_TargetHeight)
        {
            m_TargetWidth = m_Window.GetWidth();
            m_TargetHeight = m_Window.GetHeight();

            if (m_SwapChain)
            {
                m_SwapChain->Resize(m_TargetWidth, m_TargetHeight);
            }
            else
            {
                m_Device.DestroyTexture(m_OffscreenTarget);
                CreateOffscreenTarget();
            }
        }

        FollowOutputs();

        // Also catches a swap chain that changed size on its own while acquiring
        for (const Scope<View>& it_View : m_Views)
        {
            View& l_View = *it_View;
            if (l_View.Width != GetWantedWidth(l_View) || l_View.Height != GetWantedHeight(l_View))
            {
                m_Device.DestroyTexture(l_View.SceneTarget);
                m_Device.DestroyTexture(l_View.DisplayTarget);
                CreateViewTargets(l_View);
            }
        }
    }

    // A minimized window keeps its old size until it comes back
    void Renderer::FollowOutputs()
    {
        for (Output& it_Output : m_Outputs)
        {
            const std::uint32_t l_Width = it_Output.Target->GetWidth();
            const std::uint32_t l_Height = it_Output.Target->GetHeight();
            if (l_Width == 0 || l_Height == 0 || (l_Width == it_Output.Width && l_Height == it_Output.Height))
            {
                continue;
            }

            it_Output.Width = l_Width;
            it_Output.Height = l_Height;

            if (it_Output.SwapChain)
            {
                it_Output.SwapChain->Resize(l_Width, l_Height);
            }
            else
            {
                m_Device.DestroyTexture(it_Output.Offscreen);
                it_Output.Offscreen = CreateOutputTarget(l_Width, l_Height, "Renderer added output");
            }
        }
    }

    void Renderer::CreateOffscreenTarget()
    {
        m_OffscreenTarget = CreateOutputTarget(std::max(m_TargetWidth, 1u), std::max(m_TargetHeight, 1u), "Renderer offscreen target");
    }

    RHI::TextureHandle Renderer::CreateOutputTarget(std::uint32_t width, std::uint32_t height, std::string_view debugName)
    {
        RHI::TextureDescription l_Description;
        l_Description.Width = width;
        l_Description.Height = height;
        l_Description.TextureFormat = RHI::Format::BGRA8Unorm;
        l_Description.Usage = RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource;
        l_Description.OptimizedClear = false;
        l_Description.DebugName = debugName;

        return m_Device.CreateTexture(l_Description);
    }

    // Layers can change the clear colour every frame, so the scene target has no optimized clear
    void Renderer::CreateViewTargets(View& view)
    {
        RHI::TextureDescription l_Description;
        l_Description.Width = GetWantedWidth(view);
        l_Description.Height = GetWantedHeight(view);
        l_Description.TextureFormat = c_SceneFormat;
        l_Description.Usage = RHI::TextureUsage::RenderTarget | RHI::TextureUsage::ShaderResource | RHI::TextureUsage::CopySource;
        l_Description.OptimizedClear = false;
        l_Description.DebugName = view.Id == c_MainView ? "Renderer scene target" : view.Headset ? "Renderer eye scene target" : "Renderer view scene target";

        view.SceneTarget = m_Device.CreateTexture(l_Description);
        view.SceneDescription = l_Description;
        view.SceneState = RHI::ResourceState::Undefined;
        view.Width = l_Description.Width;
        view.Height = l_Description.Height;
        if (view.Headset)
        {
            return;
        }

        l_Description.TextureFormat = c_DisplayFormat;
        l_Description.DebugName = view.Id == c_MainView ? "Renderer display target" : "Renderer view display target";
        view.DisplayTarget = m_Device.CreateTexture(l_Description);
        view.DisplayDescription = l_Description;
        view.DisplayState = RHI::ResourceState::Undefined;
    }

    // No vertex input: one triangle over the whole target, or lines, as debug lines are
    RHI::PipelineHandle Renderer::CreateFullscreenPipeline(std::string_view shader, RHI::Format format, std::string_view debugName, std::string_view consequence, bool alphaBlend, RHI::PrimitiveTopology topology)
    {
        const std::string_view l_Extension = m_Device.GetInfo().API == GraphicsAPI::D3D12 ? "dxil" : "spv";
        const Expected<FileBuffer, FileError> l_VertexShader = FileSystem::ReadFile(std::format("/engine/shaders/{}.VertexMain.{}", shader, l_Extension));
        const Expected<FileBuffer, FileError> l_PixelShader = FileSystem::ReadFile(std::format("/engine/shaders/{}.PixelMain.{}", shader, l_Extension));
        if (!l_VertexShader || !l_PixelShader)
        {
            TR_CORE_INFO("Renderer: no {} {} shaders under /engine/shaders, so {}", l_Extension, shader, consequence);

            return {};
        }

        const std::array<RHI::Format, 1> l_ColorFormats{ format };

        RHI::GraphicsPipelineDescription l_Description;
        l_Description.VertexShader = { *l_VertexShader, "VertexMain" };
        l_Description.PixelShader = { *l_PixelShader, "PixelMain" };
        l_Description.ColorFormats = l_ColorFormats;
        l_Description.Topology = topology;
        l_Description.Cull = RHI::CullMode::None;
        l_Description.AlphaBlend = alphaBlend;
        l_Description.DebugName = debugName;

        const RHI::PipelineHandle l_Pipeline = m_Device.CreateGraphicsPipeline(l_Description);
        if (!l_Pipeline)
        {
            TR_CORE_ERROR("Renderer: the {} pipeline could not be created, so {}", debugName, consequence);
        }

        return l_Pipeline;
    }

    // The pick's compute pipeline and the outline's, which every view shares
    void Renderer::CreatePicking()
    {
        const std::string_view l_Extension = m_Device.GetInfo().API == GraphicsAPI::D3D12 ? "dxil" : "spv";
        const Expected<FileBuffer, FileError> l_Pick = FileSystem::ReadFile(std::format("/engine/shaders/EntityPick.PickEntity.{}", l_Extension));
        if (l_Pick)
        {
            RHI::ComputePipelineDescription l_Description;
            l_Description.ComputeShader = { *l_Pick, "PickEntity" };
            l_Description.DebugName = "Entity pick";
            m_PickPipeline = m_Device.CreateComputePipeline(l_Description);
        }

        if (!m_PickPipeline)
        {
            TR_CORE_INFO("Renderer: no {} EntityPick shader under /engine/shaders, picking is off", l_Extension);
        }

        const Expected<FileBuffer, FileError> l_DepthPick = FileSystem::ReadFile(std::format("/engine/shaders/DepthPick.PickDepth.{}", l_Extension));
        if (l_DepthPick)
        {
            RHI::ComputePipelineDescription l_Description;
            l_Description.ComputeShader = { *l_DepthPick, "PickDepth" };
            l_Description.DebugName = "Depth pick";
            m_DepthPickPipeline = m_Device.CreateComputePipeline(l_Description);
        }

        if (!m_DepthPickPipeline)
        {
            TR_CORE_INFO("Renderer: no {} DepthPick shader under /engine/shaders, depth picking is off", l_Extension);
        }

        m_OutlinePipeline = CreateFullscreenPipeline("SelectionOutline", c_DisplayFormat, "Selection outline", "the selection is not outlined", true);
    }


    // The frame rate is added again at the next report
    void Renderer::SetTitle(std::string_view title)
    {
        m_Title = title;
        m_Window.SetTitle(std::format("{} - {}", m_Title, ToString(m_Device.GetInfo().API)));
    }

    // Once a second, in the window title
    void Renderer::ReportFrameRate()
    {
        const auto l_Now = std::chrono::steady_clock::now();
        const double l_Seconds = std::chrono::duration<double>(l_Now - m_ReportTime).count();
        if (l_Seconds < 1.0)
        {
            return;
        }

        m_Window.SetTitle(std::format("{} - {} - {:.0f} fps", m_Title, ToString(m_Device.GetInfo().API), static_cast<double>(m_FramesSinceReport) / l_Seconds));

        m_ReportTime = l_Now;
        m_FramesSinceReport = 0;
    }
}