#include "Trinity/XR/Simulated/SimulatedXRSystem.hpp"

#if !defined(TR_DISTRIBUTION)

#include "Trinity/Core/Log.hpp"
#include "Trinity/Core/Version.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <thread>
#include <utility>

namespace Trinity
{
    namespace
    {
        // Quest 3's aspect, at a size lavapipe draws in reasonable time
        constexpr XRView c_View{ .Width = 960, .Height = 1024, .MaxWidth = 4096, .MaxHeight = 4096, .Samples = 1, .MaxSamples = 4 };
        // 90 Hz, as a PC headset most often runs
        constexpr std::int64_t c_DisplayPeriod = 11111111;
        // Eyes 64 mm apart looking ahead, each seeing further out than in, and further down than up, in
        // degrees, as a headset's lenses do. Their spans match the images' shape
        constexpr float c_EyeOffset = 0.032f;
        constexpr glm::vec4 c_LeftFieldOfView{ -52.0f, 37.0f, 44.0f, -50.0f };
    }

    SimulatedXRSystem::SimulatedXRSystem()
    {
        m_Info.Available = true;
        m_Info.Simulated = true;
        m_Info.Runtime = "Trinity simulated headset";
        m_Info.RuntimeVersion = GetVersionString();
        m_Info.System = "Simulated Headset";
        m_Info.Views = { c_View, c_View };
        m_Info.BlendModes = { "Opaque" };
        m_Info.OrientationTracking = true;
        m_Info.PositionTracking = true;
    }

    Expected<void, std::string> SimulatedXRSystem::RequireDevice(RHI::DeviceSpecification&)
    {
        return {};
    }

    SimulatedXRSystem::~SimulatedXRSystem()
    {
        DestroySession();
    }

    // The eyes' images are the engine's own textures, read back as a runtime's never are
    Expected<void, std::string> SimulatedXRSystem::CreateSession(RHI::Device& device)
    {
        m_Device = &device;
        m_Info.Format = RHI::Format::Unknown;
        std::string l_Offered;
        for (const RHI::Format it_Format : c_ImageFormats)
        {
            l_Offered += std::format("{}{}", l_Offered.empty() ? "" : ", ", RHI::ToString(it_Format));
            if (m_Info.Format == RHI::Format::Unknown && device.IsFormatSupported(it_Format, RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource))
            {
                m_Info.Format = it_Format;
            }
        }

        if (m_Info.Format == RHI::Format::Unknown)
        {
            return Unexpected{ std::format("the device draws to none of {}", l_Offered) };
        }

        RHI::TextureDescription l_Description;
        l_Description.Width = c_View.Width;
        l_Description.Height = c_View.Height;
        l_Description.TextureFormat = m_Info.Format;
        l_Description.Usage = RHI::TextureUsage::RenderTarget | RHI::TextureUsage::CopySource;
        l_Description.OptimizedClear = false;
        l_Description.DebugName = "Simulated headset eye";
        for (Eye& it_Eye : m_Eyes)
        {
            for (RHI::TextureHandle& it_Image : it_Eye.Images)
            {
                it_Image = device.CreateTexture(l_Description);
                if (!it_Image)
                {
                    DestroySession();

                    return Unexpected{ std::string("the device made no image for the simulated headset") };
                }
            }
        }

        m_Info.BlendMode = "Opaque";
        TR_CORE_INFO("XR: image formats {}, using {}", l_Offered, RHI::ToString(m_Info.Format));
        TR_CORE_INFO("XR: blend mode {}", m_Info.BlendMode);
        SetSessionState(XRSessionState::Idle);

        return {};
    }

    void SimulatedXRSystem::DestroySession()
    {
        ReportFrames();
        for (Eye& it_Eye : m_Eyes)
        {
            for (const RHI::TextureHandle it_Image : it_Eye.Images)
            {
                if (it_Image && m_Device != nullptr)
                {
                    m_Device->DestroyTexture(it_Image);
                }
            }

            it_Eye = Eye{};
        }

        m_Index = 0;
        m_Acquired = false;
        m_MenuOpen = false;
        m_Asleep = false;
        SetSessionState(XRSessionState::None);
    }

    // A state further each frame, as a runtime moves a session
    bool SimulatedXRSystem::Update()
    {
        if (m_State != XRSessionState::None)
        {
            SetSessionState(GetNextState());
        }

        if (IsRunning())
        {
            ReportDisplayPeriod(c_DisplayPeriod);
        }

        return true;
    }

    // Towards Focused, Visible under the menu, or Idle asleep, by the states a runtime passes through
    XRSessionState SimulatedXRSystem::GetNextState() const
    {
        switch (m_State)
        {
            case XRSessionState::Idle:
            {
                return m_Asleep ? XRSessionState::Idle : XRSessionState::Ready;
            }
            case XRSessionState::Ready:
            {
                return XRSessionState::Synchronized;
            }
            case XRSessionState::Synchronized:
            {
                return m_Asleep ? XRSessionState::Stopping : XRSessionState::Visible;
            }
            case XRSessionState::Visible:
            {
                return m_Asleep ? XRSessionState::Synchronized : m_MenuOpen ? XRSessionState::Visible : XRSessionState::Focused;
            }
            case XRSessionState::Focused:
            {
                return m_Asleep || m_MenuOpen ? XRSessionState::Visible : XRSessionState::Focused;
            }
            case XRSessionState::Stopping:
            {
                return XRSessionState::Idle;
            }
            default:
            {
                return m_State;
            }
        }
    }

    // Running from Synchronized, as a begun OpenXR session is, until it stops
    bool SimulatedXRSystem::IsRunning() const
    {
        return m_State >= XRSessionState::Synchronized && m_State <= XRSessionState::Focused;
    }

    // The same every frame, the right eye the left's mirror image
    bool SimulatedXRSystem::LocateEyes(std::span<HeadsetEye> eyes)
    {
        for (std::size_t it_Eye = 0; it_Eye < eyes.size(); ++it_Eye)
        {
            const float l_Side = it_Eye == 0 ? -1.0f : 1.0f;
            const glm::vec4 l_Degrees = it_Eye == 0 ? c_LeftFieldOfView : glm::vec4(-c_LeftFieldOfView.y, -c_LeftFieldOfView.x, c_LeftFieldOfView.z, c_LeftFieldOfView.w);
            eyes[it_Eye].Pose = glm::translate(glm::mat4(1.0f), glm::vec3(l_Side * c_EyeOffset, 0.0f, 0.0f));
            eyes[it_Eye].Tangents = glm::vec4(std::tan(glm::radians(l_Degrees.x)), std::tan(glm::radians(l_Degrees.y)), std::tan(glm::radians(l_Degrees.z)), std::tan(glm::radians(l_Degrees.w)));
        }

        return true;
    }

    bool SimulatedXRSystem::Simulate(XRSimulation simulation)
    {
        switch (simulation)
        {
            case XRSimulation::OpenMenu:
            {
                m_MenuOpen = true;
                TR_CORE_INFO("XR: the simulated headset opens its menu");

                break;
            }
            case XRSimulation::CloseMenu:
            {
                m_MenuOpen = false;
                TR_CORE_INFO("XR: the simulated headset closes its menu");

                break;
            }
            case XRSimulation::Sleep:
            {
                m_Asleep = true;
                TR_CORE_INFO("XR: the simulated headset goes to sleep");

                break;
            }
            case XRSimulation::Wake:
            {
                m_Asleep = false;
                TR_CORE_INFO("XR: the simulated headset wakes");

                break;
            }
        }

        return true;
    }

    // Waits out the display period from the frame before, or from now after a pause, as xrWaitFrame
    // does. Shown from Visible
    XRFrame SimulatedXRSystem::OnBeginFrame()
    {
        XRFrame l_Frame;
        if (!IsRunning())
        {
            return l_Frame;
        }

        const auto l_Now = std::chrono::steady_clock::now();
        if (l_Now < m_NextFrame)
        {
            std::this_thread::sleep_until(m_NextFrame);
        }

        m_NextFrame = std::max(m_NextFrame, l_Now) + std::chrono::nanoseconds(c_DisplayPeriod);
        l_Frame.Begun = true;
        l_Frame.Draw = m_State >= XRSessionState::Visible;
        m_Acquired = l_Frame.Draw;
        for (std::size_t it_Eye = 0; it_Eye < m_Eyes.size() && l_Frame.Draw; ++it_Eye)
        {
            const Eye& l_Eye = m_Eyes[it_Eye];
            l_Frame.Eyes[it_Eye] = { l_Eye.Images[m_Index], c_View.Width, c_View.Height, m_Info.Format, l_Eye.Drawn[m_Index] ? RHI::ResourceState::RenderTarget : RHI::ResourceState::Undefined };
        }

        return l_Frame;
    }

    // The next frame takes the next images, as a swapchain hands them out
    bool SimulatedXRSystem::OnEndFrame(bool drawn)
    {
        if (!std::exchange(m_Acquired, false))
        {
            return true;
        }

        for (Eye& it_Eye : m_Eyes)
        {
            it_Eye.Drawn[m_Index] = it_Eye.Drawn[m_Index] || drawn;
        }

        m_Index = (m_Index + 1) % c_ImageCount;

        return true;
    }
}

#endif