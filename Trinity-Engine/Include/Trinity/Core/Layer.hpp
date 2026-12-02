#pragma once

#include "Trinity/Core/Export.hpp"
#include "Trinity/Core/Timestep.hpp"
#include "Trinity/Events/Event.hpp"
#include "Trinity/Renderer/FrameGraph.hpp"
#include "Trinity/RHI/CommandList.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace Trinity
{
    class TRINITY_API Layer
    {
    public:
        explicit Layer(std::string name = "Layer") : m_Name(std::move(name))
        {

        }

        virtual ~Layer() = default;

        Layer(const Layer&) = delete;
        Layer& operator=(const Layer&) = delete;

        virtual void OnAttach()
        {

        }

        virtual void OnDetach()
        {

        }

        virtual void OnUpdate([[maybe_unused]] Timestep timestep)
        {

        }

        virtual void OnEvent([[maybe_unused]] Event& event)
        {

        }

        virtual void OnPrepareRender([[maybe_unused]] RHI::CommandList& commands)
        {

        }

        virtual void OnRender([[maybe_unused]] RHI::CommandList& commands)
        {

        }

        virtual void OnRenderUI([[maybe_unused]] RHI::CommandList& commands)
        {

        }

        // In each headset eye's pass, after its clear, with a viewport covering the eye. 0 is the left eye
        virtual void OnRenderHeadset([[maybe_unused]] RHI::CommandList& commands, [[maybe_unused]] std::uint32_t eye, [[maybe_unused]] std::uint32_t width, [[maybe_unused]] std::uint32_t height)
        {

        }

        // Passes run after the scene pass and before tonemap. sceneColor is invalid without a scene target
        virtual void OnBuildFrameGraph([[maybe_unused]] FrameGraph& graph, [[maybe_unused]] FrameGraphTexture sceneColor)
        {

        }

        virtual void OnImGuiRender()
        {

        }

        [[nodiscard]] virtual bool OnCloseRequested()
        {
            return true;
        }

        [[nodiscard]] const std::string& GetName() const { return m_Name; }

    private:
        std::string m_Name;
    };
}