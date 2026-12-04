#pragma once

#include <Trinity.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <vector>

class SandboxLayer final : public Trinity::Layer
{
public:
    SandboxLayer();

    void OnAttach() override;
    void OnDetach() override;
    void OnUpdate(Trinity::Timestep timestep) override;
    void OnEvent(Trinity::Event& event) override;
    void OnPrepareRender(Trinity::RHI::CommandList& commands) override;
    void OnRender(Trinity::RHI::CommandList& commands) override;
    void OnBuildFrameGraph(Trinity::FrameGraph& graph, Trinity::FrameGraphTexture sceneColor) override;
    void OnRenderHeadset(Trinity::RHI::CommandList& commands, std::uint32_t eye, std::uint32_t width, std::uint32_t height) override;

private:
    enum class SpritePhase : std::uint8_t
    {
        Idle,
        Loading,
        Reading,
        Running
    };

    // The meshes load and read back first, then loads and releases run, then the sprites start
    enum class MeshPhase : std::uint8_t
    {
        Idle,
        Loading,
        Reading,
        Churning,
        Settling,
        Done
    };

    // Before the other checks: the focused session's eyes read back, then the session made ten times.
    // The simulated headset then opens its menu, sleeps and wakes
    enum class XRPhase : std::uint8_t
    {
        Off,
        Waiting,
        Capturing,
        Settling,
        Restarting,
        Menu,
        MenuClosing,
        Sleeping,
        Waking,
        Done
    };

    // What a session made and destroyed again must leave as it was
    struct XRCounts
    {
        Trinity::RHI::DeviceCounts Device;
        std::uint32_t Handles = 0;
        std::array<Trinity::MemoryTagStats, static_cast<std::size_t>(Trinity::MemoryTag::Count)> Tags{};
    };

    // The reference document is drawn in a view of its own, copied out a frame later, then read back
    enum class UIPhase : std::uint8_t
    {
        Idle,
        Drawing,
        Copying,
        Reading,
        Done
    };

    struct TestMesh
    {
        std::string_view Name;
        Trinity::UUID ID;
        Trinity::MeshData Data;
        std::vector<std::byte> Cooked;
    };

    struct ChurnRef
    {
        Trinity::AssetRef<Trinity::MeshAsset> Ref;
        std::uint64_t ReleaseFrame = 0;
    };

    bool OnKeyPressed(Trinity::KeyPressedEvent& event);
    void TestCompute();
    void TestLayeredTextures();
    void TestRasterState();
    void TestMultisampling();
    void TestTimestamps();
    void TestFrameGraph();
    void TestToneMapping();
    void CheckRendererGraph();
    void CheckGpuTimes();
    void UpdateResizes();
    void TestMeshRendererScene();
    void CreateTestAssets();
    [[nodiscard]] bool AddTestMeshes(Trinity::MemorySource& cache);
    void UpdateMeshes();
    void AddMeshReadbacks(Trinity::FrameGraph& graph);
    void CheckMeshReadbacks();
    void UpdateMeshChurn(std::uint64_t frame);
    void FinishMeshes();
    void UpdateSprites();
    void AddSpriteReadback(Trinity::FrameGraph& graph);
    void CheckSpriteReadback();
    void ReportSprites();
    void UpdateGameUI();
    void CheckGameUI();
    void EndGameUI();
    void DestroyTestAssets();
    void CreateHeadsetMarkers();
    void CreateHeadsetRoom();
    void SubmitHeadsetRoom();
    // True while the headset's checks hold the others back
    [[nodiscard]] bool UpdateXR(Trinity::Timestep timestep);
    void CheckHeadsetCapture();
    [[nodiscard]] XRCounts TakeXRCounts() const;
    void CheckXRCounts();
    void CheckXRStates();
    void EndXRChecks();

    Trinity::Scope<Trinity::AssetRegistry> m_SpriteRegistry;
    Trinity::Scope<Trinity::Scene> m_SpriteScene;
    Trinity::Scope<Trinity::Scene> m_SpriteReadbackScene;
    std::vector<Trinity::UUID> m_SpriteTextures;
    Trinity::UUID m_GreyTexture;
    SpritePhase m_SpritePhase = SpritePhase::Idle;
    std::uint64_t m_SpritePhaseFrame = 0;
    Trinity::RHI::BufferHandle m_SpriteReadback;
    Trinity::Renderer2D::Statistics m_SpriteReadbackStatistics;
    bool m_SpriteReadbackAdded = false;
    bool m_SpriteReadbackDrawn = false;
    std::uint64_t m_SpriteFrames = 0;
    std::uint64_t m_SpriteBytesAtCheck = 0;
    std::uint64_t m_SpriteBytesLast = 0;
    std::uint64_t m_SpriteBadFrames = 0;
    bool m_SpriteReported = false;
    bool m_SpritesReady = false;

    Trinity::ViewID m_UIView = Trinity::Renderer::c_MainView;
    Trinity::UIDocumentID m_UIDocument = Trinity::GameUI::c_NoDocument;
    Trinity::RHI::BufferHandle m_UIReadback;
    std::uint32_t m_UICommands = 0;
    UIPhase m_UIPhase = UIPhase::Idle;

    std::vector<TestMesh> m_TestMeshes;
    std::vector<Trinity::AssetRef<Trinity::MeshAsset>> m_MeshRefs;
    std::vector<Trinity::RHI::BufferHandle> m_MeshReadbacks;
    std::vector<ChurnRef> m_MeshChurn;
    std::mt19937 m_MeshRandom;
    MeshPhase m_MeshPhase = MeshPhase::Idle;
    std::uint64_t m_MeshPhaseFrame = 0;
    std::uint32_t m_MeshChurnLoads = 0;
    std::uint32_t m_MeshChurnFinished = 0;
    bool m_MeshReadbackAdded = false;
    bool m_RHITested = false;
    bool m_GraphChecked = false;
    bool m_GpuTimesChecked = false;

    std::uint32_t m_Resizes = 0;
    std::uint32_t m_ResizeWidth = 0;
    std::uint32_t m_ResizeHeight = 0;
    std::uint64_t m_ResizeBytesMiddle = 0;

    Trinity::RHI::PipelineHandle m_MarkerPipeline;
    // What both eyes see, and the built-in meshes it is made of, held so the eyes wait for them once
    Trinity::Scope<Trinity::Scene> m_XRRoom;
    std::array<Trinity::AssetRef<Trinity::MeshAsset>, 2> m_XRRoomMeshes;
    XRPhase m_XRPhase = XRPhase::Off;
    std::array<std::optional<Trinity::ViewCapture>, Trinity::Renderer::c_HeadsetEyes> m_XRCaptures{};
    XRCounts m_XRCounts;
    std::uint32_t m_XRRestarts = 0;
    std::uint64_t m_XRPhaseFrame = 0;
    float m_XRSeconds = 0.0f;
    // How long the session has been in its state within this phase
    Trinity::XRSessionState m_XRState = Trinity::XRSessionState::None;
    float m_XRStateSeconds = 0.0f;
    // What the menu and the sleep left: frames shown under the menu, and begun or run while asleep
    std::uint64_t m_XRMenuShown = 0;
    std::uint64_t m_XRSleepBegun = 0;
    std::uint64_t m_XRSleepFrame = 0;
    std::uint64_t m_XRAsleepBegun = 0;
    std::uint64_t m_XRAsleepFrames = 0;

    float m_ClearHue = 0.0f;
    float m_SecondsSinceReport = 0.0f;
    std::uint32_t m_FramesSinceReport = 0;
};