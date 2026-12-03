#include "Trinity/Platform/Windows/WindowsWindow.hpp"

#include "Trinity/Core/Assert.hpp"
#include "Trinity/Events/ApplicationEvent.hpp"
#include "Trinity/Events/KeyEvent.hpp"
#include "Trinity/Events/MouseEvent.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace Trinity
{
    namespace
    {
        constexpr const wchar_t* c_WindowClassName = L"TrinityWindow";

        std::uint32_t s_WindowCount = 0;

        constexpr UINT_PTR c_RefreshTimer = 1;

        std::wstring ToWide(std::string_view utf8)
        {
            if (utf8.empty())
            {
                return {};
            }

            const int l_SourceLength = static_cast<int>(utf8.size());
            const int l_Length = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), l_SourceLength, nullptr, 0);
            std::wstring l_Wide(static_cast<std::size_t>(l_Length), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), l_SourceLength, l_Wide.data(), l_Length);

            return l_Wide;
        }

        std::string ToUtf8(const wchar_t* wide)
        {
            const int l_Length = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (l_Length <= 1)
            {
                return {};
            }

            std::string l_Text(static_cast<std::size_t>(l_Length - 1), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, l_Text.data(), l_Length, nullptr, nullptr);

            return l_Text;
        }

        struct MonitorSearch
        {
            std::wstring Name;
            HMONITOR Found = nullptr;
        };

        BOOL CALLBACK MatchMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data)
        {
            MonitorSearch& l_Search = *reinterpret_cast<MonitorSearch*>(data);
            MONITORINFOEXW l_Info{};
            l_Info.cbSize = sizeof(l_Info);
            if (::GetMonitorInfoW(monitor, &l_Info) && l_Search.Name == l_Info.szDevice)
            {
                l_Search.Found = monitor;

                return FALSE;
            }

            return TRUE;
        }

        // The primary when no monitor has the name
        HMONITOR FindMonitor(std::string_view name)
        {
            MonitorSearch l_Search{ ToWide(name) };
            if (!name.empty())
            {
                ::EnumDisplayMonitors(nullptr, nullptr, &MatchMonitor, reinterpret_cast<LPARAM>(&l_Search));
            }

            return l_Search.Found != nullptr ? l_Search.Found : ::MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        }

        KeyCode TranslateKey(WPARAM virtualKey, LPARAM lParam)
        {
            const UINT l_ScanCode = static_cast<UINT>((lParam >> 16) & 0xFF);
            const bool l_Extended = (lParam & (LPARAM{ 1 } << 24)) != 0;

            if ((virtualKey >= '0' && virtualKey <= '9') || (virtualKey >= 'A' && virtualKey <= 'Z'))
            {
                return static_cast<KeyCode>(virtualKey);
            }

            if (virtualKey >= VK_F1 && virtualKey <= VK_F24)
            {
                return static_cast<KeyCode>(std::to_underlying(KeyCode::TR_F1) + (virtualKey - VK_F1));
            }

            if (virtualKey >= VK_NUMPAD0 && virtualKey <= VK_NUMPAD9)
            {
                return static_cast<KeyCode>(std::to_underlying(KeyCode::TR_KP0) + (virtualKey - VK_NUMPAD0));
            }

            switch (virtualKey)
            {
                case VK_SHIFT:
                {
                    return ::MapVirtualKeyW(l_ScanCode, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? KeyCode::TR_RIGHT_SHIFT : KeyCode::TR_LEFT_SHIFT;
                }
                case VK_CONTROL:
                {
                    return l_Extended ? KeyCode::TR_RIGHT_CONTROL : KeyCode::TR_LEFT_CONTROL;
                }
                case VK_MENU:
                {
                    return l_Extended ? KeyCode::TR_RIGHT_ALT : KeyCode::TR_LEFT_ALT;
                }
                case VK_RETURN:
                {
                    return l_Extended ? KeyCode::TR_KP_ENTER : KeyCode::TR_ENTER;
                }
                case VK_LWIN:
                {
                    return KeyCode::TR_LEFT_SUPER;
                }
                case VK_RWIN:
                {
                    return KeyCode::TR_RIGHT_SUPER;
                }
                case VK_APPS:
                {
                    return KeyCode::TR_MENU;
                }
                case VK_SPACE:
                {
                    return KeyCode::TR_SPACE;
                }
                case VK_ESCAPE:
                {
                    return KeyCode::TR_ESCAPE;
                }
                case VK_TAB:
                {
                    return KeyCode::TR_TAB;
                }
                case VK_BACK:
                {
                    return KeyCode::TR_BACKSPACE;
                }
                case VK_INSERT:
                {
                    return KeyCode::TR_INSERT;
                }
                case VK_DELETE:
                {
                    return KeyCode::TR_DELETE;
                }
                case VK_RIGHT:
                {
                    return KeyCode::TR_RIGHT;
                }
                case VK_LEFT:
                {
                    return KeyCode::TR_LEFT;
                }
                case VK_DOWN:
                {
                    return KeyCode::TR_DOWN;
                }
                case VK_UP:
                {
                    return KeyCode::TR_UP;
                }
                case VK_PRIOR:
                {
                    return KeyCode::TR_PAGE_UP;
                }
                case VK_NEXT:
                {
                    return KeyCode::TR_PAGE_DOWN;
                }
                case VK_HOME:
                {
                    return KeyCode::TR_HOME;
                }
                case VK_END:
                {
                    return KeyCode::TR_END;
                }
                case VK_CAPITAL:
                {
                    return KeyCode::TR_CAPS_LOCK;
                }
                case VK_SCROLL:
                {
                    return KeyCode::TR_SCROLL_LOCK;
                }
                case VK_NUMLOCK:
                {
                    return KeyCode::TR_NUM_LOCK;
                }
                case VK_SNAPSHOT:
                {
                    return KeyCode::TR_PRINT_SCREEN;
                }
                case VK_PAUSE:
                {
                    return KeyCode::TR_PAUSE;
                }
                case VK_DECIMAL:
                {
                    return KeyCode::TR_KP_DECIMAL;
                }
                case VK_DIVIDE:
                {
                    return KeyCode::TR_KP_DIVIDE;
                }
                case VK_MULTIPLY:
                {
                    return KeyCode::TR_KP_MULTIPLY;
                }
                case VK_SUBTRACT:
                {
                    return KeyCode::TR_KP_SUBTRACT;
                }
                case VK_ADD:
                {
                    return KeyCode::TR_KP_ADD;
                }
                case VK_OEM_7:
                {
                    return KeyCode::TR_APOSTROPHE;
                }
                case VK_OEM_COMMA:
                {
                    return KeyCode::TR_COMMA;
                }
                case VK_OEM_MINUS:
                {
                    return KeyCode::TR_MINUS;
                }
                case VK_OEM_PERIOD:
                {
                    return KeyCode::TR_PERIOD;
                }
                case VK_OEM_2:
                {
                    return KeyCode::TR_SLASH;
                }
                case VK_OEM_1:
                {
                    return KeyCode::TR_SEMICOLON;
                }
                case VK_OEM_PLUS:
                {
                    return KeyCode::TR_EQUAL;
                }
                case VK_OEM_4:
                {
                    return KeyCode::TR_LEFT_BRACKET;
                }
                case VK_OEM_5:
                {
                    return KeyCode::TR_BACKSLASH;
                }
                case VK_OEM_6:
                {
                    return KeyCode::TR_RIGHT_BRACKET;
                }
                case VK_OEM_3:
                {
                    return KeyCode::TR_GRAVE_ACCENT;
                }
                case VK_OEM_102:
                {
                    return KeyCode::TR_WORLD_2;
                }
                case VK_BROWSER_BACK:
                {
                    return KeyCode::TR_APP_BACK;
                }
                case VK_BROWSER_FORWARD:
                {
                    return KeyCode::TR_APP_FORWARD;
                }
                default:
                {
                    return KeyCode::UNKNOWN;
                }
            }
        }

        LPCWSTR ToCursorName(CursorShape shape)
        {
            switch (shape)
            {
                case CursorShape::TextInput:
                {
                    return IDC_IBEAM;
                }
                case CursorShape::ResizeAll:
                {
                    return IDC_SIZEALL;
                }
                case CursorShape::ResizeNS:
                {
                    return IDC_SIZENS;
                }
                case CursorShape::ResizeEW:
                {
                    return IDC_SIZEWE;
                }
                case CursorShape::ResizeNESW:
                {
                    return IDC_SIZENESW;
                }
                case CursorShape::ResizeNWSE:
                {
                    return IDC_SIZENWSE;
                }
                case CursorShape::Hand:
                {
                    return IDC_HAND;
                }
                case CursorShape::Wait:
                {
                    return IDC_WAIT;
                }
                case CursorShape::Progress:
                {
                    return IDC_APPSTARTING;
                }
                case CursorShape::NotAllowed:
                {
                    return IDC_NO;
                }
                default:
                {
                    return IDC_ARROW;
                }
            }
        }
    }

    WindowsWindow::WindowsWindow(const WindowSpecification& specification) : m_Width(specification.Width), m_Height(specification.Height)
    {
        const HINSTANCE l_Instance = ::GetModuleHandleW(nullptr);

        if (s_WindowCount == 0)
        {
            // A game's executable holds its icon as group 1, as Forge's export writes it
            const auto a_LoadIcon = [l_Instance](int width, int height)
            {
                const HICON l_Icon = static_cast<HICON>(::LoadImageW(l_Instance, MAKEINTRESOURCEW(1), IMAGE_ICON, ::GetSystemMetrics(width), ::GetSystemMetrics(height), LR_SHARED));

                return l_Icon != nullptr ? l_Icon : ::LoadIconW(nullptr, IDI_APPLICATION);
            };

            WNDCLASSEXW l_WindowClass{};
            l_WindowClass.cbSize = sizeof(l_WindowClass);
            l_WindowClass.lpfnWndProc = &WindowsWindow::WindowProcedure;
            l_WindowClass.hInstance = l_Instance;
            l_WindowClass.hIcon = a_LoadIcon(SM_CXICON, SM_CYICON);
            l_WindowClass.hIconSm = a_LoadIcon(SM_CXSMICON, SM_CYSMICON);
            l_WindowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
            l_WindowClass.hbrBackground = static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH));
            l_WindowClass.lpszClassName = c_WindowClassName;

            [[maybe_unused]] const ATOM l_Atom = ::RegisterClassExW(&l_WindowClass);
            TR_CORE_ASSERT(l_Atom != 0, "RegisterClassExW failed with error {}", ::GetLastError());
        }

        // An owned window without a taskbar entry is a tool window, which also leaves Alt+Tab
        DWORD l_Style = specification.Decorated ? WS_OVERLAPPEDWINDOW : WS_POPUP;
        if (specification.Decorated && !specification.Resizable)
        {
            l_Style &= ~static_cast<DWORD>(WS_THICKFRAME | WS_MAXIMIZEBOX);
        }

        DWORD l_ExStyle = specification.TaskbarIcon ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW;
        if (specification.TopMost)
        {
            l_ExStyle |= WS_EX_TOPMOST;
        }

        const LONG l_X = specification.Position ? specification.Position->X : 0;
        const LONG l_Y = specification.Position ? specification.Position->Y : 0;
        RECT l_Rectangle{ l_X, l_Y, l_X + static_cast<LONG>(specification.Width), l_Y + static_cast<LONG>(specification.Height) };
        ::AdjustWindowRectEx(&l_Rectangle, l_Style, FALSE, l_ExStyle);

        int l_Left = specification.Position ? l_Rectangle.left : CW_USEDEFAULT;
        int l_Top = specification.Position ? l_Rectangle.top : CW_USEDEFAULT;

        // A place on a monitor that is gone gives way to the centre of the one named, or the primary
        if (!specification.Monitor.empty() || specification.Fullscreen)
        {
            if (specification.Position && ::MonitorFromRect(&l_Rectangle, MONITOR_DEFAULTTONULL) == nullptr)
            {
                l_Left = CW_USEDEFAULT;
                l_Top = CW_USEDEFAULT;
            }

            MONITORINFO l_Monitor{};
            l_Monitor.cbSize = sizeof(l_Monitor);
            if (l_Left == CW_USEDEFAULT && ::GetMonitorInfoW(FindMonitor(specification.Monitor), &l_Monitor))
            {
                const RECT& l_Work = l_Monitor.rcWork;
                l_Left = std::max(l_Work.left, l_Work.left + (l_Work.right - l_Work.left - (l_Rectangle.right - l_Rectangle.left)) / 2);
                l_Top = std::max(l_Work.top, l_Work.top + (l_Work.bottom - l_Work.top - (l_Rectangle.bottom - l_Rectangle.top)) / 2);
            }
        }

        const HWND l_Owner = specification.Owner != nullptr ? static_cast<HWND>(specification.Owner->GetNativeHandle()) : nullptr;

        m_Handle = ::CreateWindowExW(l_ExStyle, c_WindowClassName, ToWide(specification.Title).c_str(), l_Style, l_Left, l_Top, l_Rectangle.right - l_Rectangle.left, l_Rectangle.bottom - l_Rectangle.top, l_Owner, nullptr, l_Instance, this);

        TR_CORE_ASSERT(m_Handle != nullptr, "CreateWindowExW failed with error {}", ::GetLastError());
        if (m_Handle == nullptr)
        {
            return;
        }

        ++s_WindowCount;
        m_Counted = true;

        // Over its monitor before it first shows, so it never shows framed
        if (specification.Fullscreen)
        {
            SetFullscreen(true);
        }

        if (specification.Visible)
        {
            ::ShowWindow(m_Handle, SW_SHOW);
        }
    }

    // Windows destroys owned windows with their owner, which leaves m_Handle null here
    WindowsWindow::~WindowsWindow()
    {
        if (m_Handle != nullptr)
        {
            // A drag that started here keeps going in the owner, which then gets the button release
            if (::GetCapture() == m_Handle)
            {
                const HWND l_Owner = ::GetWindow(m_Handle, GW_OWNER);
                ::ReleaseCapture();
                if (l_Owner != nullptr)
                {
                    ::SetCapture(l_Owner);
                }
            }

            ::SetWindowLongPtrW(m_Handle, GWLP_USERDATA, 0);
            ::DestroyWindow(m_Handle);
            m_Handle = nullptr;
        }

        if (m_Counted && --s_WindowCount == 0)
        {
            ::UnregisterClassW(c_WindowClassName, ::GetModuleHandleW(nullptr));
        }
    }

    void WindowsWindow::PollEvents()
    {
        MSG l_Message;
        while (::PeekMessageW(&l_Message, nullptr, 0, 0, PM_REMOVE))
        {
            ::TranslateMessage(&l_Message);
            ::DispatchMessageW(&l_Message);
        }
    }

    void WindowsWindow::SetTitle(std::string_view title)
    {
        ::SetWindowTextW(m_Handle, ToWide(title).c_str());
    }

    // Applied at once when the cursor is over this window, and otherwise on the next WM_SETCURSOR
    void WindowsWindow::SetCursorShape(CursorShape shape)
    {
        if (shape == m_CursorShape)
        {
            return;
        }

        m_CursorShape = shape;

        POINT l_Point{};
        if (::GetCursorPos(&l_Point) && ::WindowFromPoint(l_Point) == m_Handle)
        {
            ApplyCursor();
        }
    }

    void WindowsWindow::ApplyCursor() const
    {
        ::SetCursor(m_CursorShape == CursorShape::Hidden ? nullptr : ::LoadCursorW(nullptr, ToCursorName(m_CursorShape)));
    }

    WindowPosition WindowsWindow::GetPosition() const
    {
        POINT l_Point{};
        ::ClientToScreen(m_Handle, &l_Point);

        return { l_Point.x, l_Point.y };
    }

    void WindowsWindow::SetPosition(WindowPosition position)
    {
        const RECT l_Frame = GetFrame({ position.X, position.Y, position.X, position.Y });
        ::SetWindowPos(m_Handle, nullptr, l_Frame.left, l_Frame.top, 0, 0, SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    void WindowsWindow::SetSize(std::uint32_t width, std::uint32_t height)
    {
        const RECT l_Frame = GetFrame({ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) });
        ::SetWindowPos(m_Handle, nullptr, 0, 0, l_Frame.right - l_Frame.left, l_Frame.bottom - l_Frame.top, SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    }

    // As Raymond Chen's fullscreen toggle: the frame's style goes, and comes back with the placement
    void WindowsWindow::SetFullscreen(bool fullscreen)
    {
        if (fullscreen == m_Fullscreen || m_Handle == nullptr)
        {
            return;
        }

        const LONG_PTR l_Style = ::GetWindowLongPtrW(m_Handle, GWL_STYLE);
        if (fullscreen)
        {
            m_WindowedPlacement.length = sizeof(m_WindowedPlacement);
            if (!::GetWindowPlacement(m_Handle, &m_WindowedPlacement))
            {
                return;
            }

            m_WindowedStyle = l_Style;
            m_Fullscreen = true;
            ::SetWindowLongPtrW(m_Handle, GWL_STYLE, l_Style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
            FitToMonitor();

            return;
        }

        m_Fullscreen = false;
        ::SetWindowLongPtrW(m_Handle, GWL_STYLE, (m_WindowedStyle & ~static_cast<LONG_PTR>(WS_VISIBLE)) | (l_Style & WS_VISIBLE));

        WINDOWPLACEMENT l_Placement = m_WindowedPlacement;
        if ((l_Style & WS_VISIBLE) == 0)
        {
            l_Placement.showCmd = SW_HIDE;
        }
        else if (l_Placement.showCmd != SW_SHOWMAXIMIZED)
        {
            l_Placement.showCmd = SW_SHOWNORMAL;
        }

        ::SetWindowPlacement(m_Handle, &l_Placement);
        ::SetWindowPos(m_Handle, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }

    std::string WindowsWindow::GetMonitor() const
    {
        MONITORINFOEXW l_Info{};
        l_Info.cbSize = sizeof(l_Info);
        if (m_Handle == nullptr || !::GetMonitorInfoW(::MonitorFromWindow(m_Handle, MONITOR_DEFAULTTONEAREST), &l_Info))
        {
            return {};
        }

        return ToUtf8(l_Info.szDevice);
    }

    // The whole monitor, taskbar included, which Windows keeps behind a focused window
    void WindowsWindow::FitToMonitor()
    {
        MONITORINFO l_Info{};
        l_Info.cbSize = sizeof(l_Info);
        if (!::GetMonitorInfoW(::MonitorFromWindow(m_Handle, MONITOR_DEFAULTTONEAREST), &l_Info))
        {
            return;
        }

        const RECT& l_Area = l_Info.rcMonitor;
        ::SetWindowPos(m_Handle, HWND_TOP, l_Area.left, l_Area.top, l_Area.right - l_Area.left, l_Area.bottom - l_Area.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }

    // Borders are sized for the monitor the window is on. With its own title bar the frame has nothing above the client area
    RECT WindowsWindow::GetFrame(const RECT& client) const
    {
        RECT l_Frame = client;
        ::AdjustWindowRectExForDpi(&l_Frame, static_cast<DWORD>(::GetWindowLongPtrW(m_Handle, GWL_STYLE)), FALSE, static_cast<DWORD>(::GetWindowLongPtrW(m_Handle, GWL_EXSTYLE)), ::GetDpiForWindow(m_Handle));
        if (m_CustomTitleBar && !m_Fullscreen)
        {
            l_Frame.top = client.top;
        }

        return l_Frame;
    }

    int WindowsWindow::GetFrameEdge() const
    {
        RECT l_Frame{};
        ::AdjustWindowRectExForDpi(&l_Frame, static_cast<DWORD>(::GetWindowLongPtrW(m_Handle, GWL_STYLE)), FALSE, static_cast<DWORD>(::GetWindowLongPtrW(m_Handle, GWL_EXSTYLE)), ::GetDpiForWindow(m_Handle));

        return static_cast<int>(l_Frame.right);
    }

    // Showing an owned window brings its owner forward, even with SW_SHOWNA, so it is detached first
    void WindowsWindow::Show(bool focus)
    {
        const HWND l_Owner = ::GetWindow(m_Handle, GW_OWNER);
        const bool l_Detach = l_Owner != nullptr && (!focus || (::GetWindowLongPtrW(m_Handle, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0);
        if (l_Detach)
        {
            ::SetWindowLongPtrW(m_Handle, GWLP_HWNDPARENT, 0);
        }

        ::ShowWindow(m_Handle, focus ? SW_SHOW : SW_SHOWNA);

        if (l_Detach)
        {
            ::SetWindowLongPtrW(m_Handle, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(l_Owner));
        }
    }

    // Windows can refuse the foreground to a process the user is not using, and flashes its entry
    void WindowsWindow::Focus()
    {
        ::BringWindowToTop(m_Handle);
        ::SetForegroundWindow(m_Handle);
        ::SetFocus(m_Handle);
    }

    bool WindowsWindow::IsFocused() const
    {
        return ::GetForegroundWindow() == m_Handle;
    }

    bool WindowsWindow::IsMinimized() const
    {
        return ::IsIconic(m_Handle) != FALSE;
    }

    bool WindowsWindow::IsMaximized() const
    {
        return ::IsZoomed(m_Handle) != FALSE;
    }

    void WindowsWindow::SetMaximized(bool maximized)
    {
        ::ShowWindow(m_Handle, maximized ? SW_MAXIMIZE : SW_RESTORE);
    }

    void WindowsWindow::Minimize()
    {
        ::ShowWindow(m_Handle, SW_MINIMIZE);
    }

    // Only a framed window has a title bar to give up. The frame is worked out again at once, so the client area has the bar's place before the next frame is drawn
    bool WindowsWindow::SetCustomTitleBar(bool custom)
    {
        const LONG_PTR l_Style = m_Handle != nullptr ? (m_Fullscreen ? m_WindowedStyle : ::GetWindowLongPtrW(m_Handle, GWL_STYLE)) : 0;
        if ((l_Style & WS_CAPTION) != WS_CAPTION)
        {
            return false;
        }

        if (custom != m_CustomTitleBar)
        {
            m_CustomTitleBar = custom;
            m_TitleBarControls.clear();
            ::SetWindowPos(m_Handle, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
        }

        return m_CustomTitleBar;
    }

    // The press was the client area's, which holds the mouse until the button is let go, so it is ended for everything that heard of it. Then the system is told the title bar was pressed, which it hears as the next messages are read, and from there the move is its own
    void WindowsWindow::BeginDrag()
    {
        if (m_Handle == nullptr)
        {
            return;
        }

        if (m_MouseButtonsDown > 0)
        {
            m_MouseButtonsDown = 0;
            ::ReleaseCapture();

            MouseButtonReleasedEvent l_Event(MouseCode::TR_LEFT);
            Dispatch(l_Event);
        }

        POINT l_Cursor{};
        ::GetCursorPos(&l_Cursor);
        ::PostMessageW(m_Handle, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(l_Cursor.x, l_Cursor.y));
    }

    // A layered window only while it is see-through, since layering costs DWM a copy of every frame
    void WindowsWindow::SetOpacity(float opacity)
    {
        const LONG_PTR l_ExStyle = ::GetWindowLongPtrW(m_Handle, GWL_EXSTYLE);
        if (opacity < 1.0f)
        {
            ::SetWindowLongPtrW(m_Handle, GWL_EXSTYLE, l_ExStyle | WS_EX_LAYERED);
            ::SetLayeredWindowAttributes(m_Handle, 0, static_cast<BYTE>(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f)), LWA_ALPHA);
        }
        else if ((l_ExStyle & WS_EX_LAYERED) != 0)
        {
            ::SetWindowLongPtrW(m_Handle, GWL_EXSTYLE, l_ExStyle & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
        }
    }

    void WindowsWindow::SetAcceptsFiles(bool accepts)
    {
        ::DragAcceptFiles(m_Handle, accepts ? TRUE : FALSE);
    }

    void WindowsWindow::SetTopMost(bool topMost)
    {
        const bool l_TopMost = (::GetWindowLongPtrW(m_Handle, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (topMost != l_TopMost)
        {
            ::SetWindowPos(m_Handle, topMost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }

    float WindowsWindow::GetDpiScale() const
    {
        return static_cast<float>(::GetDpiForWindow(m_Handle)) / static_cast<float>(USER_DEFAULT_SCREEN_DPI);
    }

    void WindowsWindow::Dispatch(Event& event)
    {
        if (m_EventCallback)
        {
            m_EventCallback(event);
        }
    }

    // Runs a frame from inside Win32's drag and resize loop, which holds the thread until release.
    // While the callback asks, as a headset pacing the frame does, frames follow until a message waits
    void WindowsWindow::Refresh()
    {
        if (!m_RefreshCallback || m_Refreshing)
        {
            return;
        }

        m_Refreshing = true;
        bool l_Again = false;
        do
        {
            l_Again = m_RefreshCallback() && HIWORD(::GetQueueStatus(QS_INPUT | QS_POSTMESSAGE | QS_SENDMESSAGE | QS_PAINT)) == 0;
        } while (l_Again);

        m_Refreshing = false;
    }

    void WindowsWindow::OnMouseButton(MouseCode button, bool pressed)
    {
        if (pressed)
        {
            if (m_MouseButtonsDown++ == 0)
            {
                ::SetCapture(m_Handle);
            }

            MouseButtonPressedEvent l_Event(button);
            Dispatch(l_Event);
        }
        else
        {
            // Capture handed over from a window that closed mid-drag is released here too
            if (m_MouseButtonsDown > 0)
            {
                --m_MouseButtonsDown;
            }

            if (m_MouseButtonsDown == 0 && ::GetCapture() == m_Handle)
            {
                ::ReleaseCapture();
            }

            MouseButtonReleasedEvent l_Event(button);
            Dispatch(l_Event);
        }
    }

    LRESULT CALLBACK WindowsWindow::WindowProcedure(HWND handle, UINT message, WPARAM wParam, LPARAM lParam)
    {
        WindowsWindow* window = nullptr;

        if (message == WM_NCCREATE)
        {
            const auto* createStruct = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            window = static_cast<WindowsWindow*>(createStruct->lpCreateParams);
            window->m_Handle = handle;
            ::SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
        }
        else
        {
            window = reinterpret_cast<WindowsWindow*>(::GetWindowLongPtrW(handle, GWLP_USERDATA));
        }

        if (window != nullptr)
        {
            return window->HandleMessage(message, wParam, lParam);
        }

        return ::DefWindowProcW(handle, message, wParam, lParam);
    }

    LRESULT WindowsWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message)
        {
            case WM_CLOSE:
            {
                WindowCloseEvent l_Event;
                Dispatch(l_Event);

                return 0;
            }
            case WM_SIZE:
            {
                m_Width = LOWORD(lParam);
                m_Height = HIWORD(lParam);
                WindowResizeEvent l_Event(m_Width, m_Height);
                Dispatch(l_Event);

                if (m_InSizeMove)
                {
                    Refresh();
                }

                return 0;
            }
            case WM_MOVE:
            {
                WindowMovedEvent l_Event(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                Dispatch(l_Event);

                return 0;
            }
            case WM_DISPLAYCHANGE:
            {
                // A fullscreen window follows its monitor to a new resolution
                if (m_Fullscreen)
                {
                    FitToMonitor();
                }

                MonitorsChangedEvent l_Event;
                Dispatch(l_Event);

                break;
            }
            case WM_MOUSEACTIVATE:
            {
                if (!m_FocusOnClick)
                {
                    return MA_NOACTIVATE;
                }

                break;
            }
            case WM_NCCALCSIZE:
            {
                // As Windows Terminal does it: the system takes the frame's left, right and bottom from the client area as ever, and the top it took for the title bar is given back. Maximised, a window hangs off its monitor by the frame's thickness on every side, so the top comes in by as much
                if (m_CustomTitleBar && !m_Fullscreen)
                {
                    RECT& l_Client = wParam == TRUE ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0] : *reinterpret_cast<RECT*>(lParam);
                    const LONG l_Top = l_Client.top;
                    const LRESULT l_Result = ::DefWindowProcW(m_Handle, message, wParam, lParam);
                    l_Client.top = ::IsZoomed(m_Handle) ? l_Top + GetFrameEdge() : l_Top;

                    return l_Result;
                }

                break;
            }
            case WM_NCHITTEST:
            {
                if (m_MousePassthrough)
                {
                    return HTTRANSPARENT;
                }

                // The frame's own edges first, which resize as they always did. Then the top edge, which the frame gave up with its title bar
                if (m_CustomTitleBar && !m_Fullscreen)
                {
                    const LRESULT l_Frame = ::DefWindowProcW(m_Handle, message, wParam, lParam);
                    if (l_Frame != HTCLIENT)
                    {
                        return l_Frame;
                    }

                    POINT l_Point{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                    ::ScreenToClient(m_Handle, &l_Point);
                    const bool l_Resizes = (::GetWindowLongPtrW(m_Handle, GWL_STYLE) & WS_THICKFRAME) != 0 && !::IsZoomed(m_Handle);
                    switch (HitTestTitleBar(m_TitleBarControls, l_Point.x, l_Point.y, static_cast<std::int32_t>(m_Width), l_Resizes ? GetFrameEdge() : 0))
                    {
                        case TitleBarHit::Top:
                        {
                            return HTTOP;
                        }
                        case TitleBarHit::TopLeft:
                        {
                            return HTTOPLEFT;
                        }
                        case TitleBarHit::TopRight:
                        {
                            return HTTOPRIGHT;
                        }
                        default:
                        {
                            return HTCLIENT;
                        }
                    }
                }

                break;
            }
            case WM_NCDESTROY:
            {
                const HWND l_Handle = m_Handle;
                ::SetWindowLongPtrW(l_Handle, GWLP_USERDATA, 0);
                m_Handle = nullptr;

                return ::DefWindowProcW(l_Handle, message, wParam, lParam);
            }
            case WM_ENTERSIZEMOVE:
            {
                m_InSizeMove = true;
                ::SetTimer(m_Handle, c_RefreshTimer, USER_TIMER_MINIMUM, nullptr);

                return 0;
            }
            case WM_EXITSIZEMOVE:
            {
                ::KillTimer(m_Handle, c_RefreshTimer);
                m_InSizeMove = false;

                return 0;
            }
            case WM_TIMER:
            {
                if (wParam == c_RefreshTimer)
                {
                    Refresh();

                    return 0;
                }

                break;
            }
            case WM_DPICHANGED:
            {
                // Windows suggests a size for the new scale, which a fullscreen window ignores
                if (m_Fullscreen)
                {
                    FitToMonitor();
                }
                else
                {
                    const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                    ::SetWindowPos(m_Handle, nullptr, suggested->left, suggested->top, suggested->right - suggested->left, suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                }

                WindowDpiChangedEvent l_Event(static_cast<float>(LOWORD(wParam)) / static_cast<float>(USER_DEFAULT_SCREEN_DPI));
                Dispatch(l_Event);

                return 0;
            }
            case WM_SETFOCUS:
            {
                WindowFocusEvent l_Event;
                Dispatch(l_Event);

                return 0;
            }
            case WM_KILLFOCUS:
            {
                m_MouseButtonsDown = 0;
                ::ReleaseCapture();

                WindowLostFocusEvent l_Event;
                Dispatch(l_Event);

                return 0;
            }
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                const KeyCode key = TranslateKey(wParam, lParam);
                if (key != KeyCode::UNKNOWN)
                {
                    const bool isRepeat = (lParam & (LPARAM{ 1 } << 30)) != 0;
                    KeyPressedEvent l_Event(key, isRepeat);
                    Dispatch(l_Event);
                }

                break;
            }
            case WM_KEYUP:
            case WM_SYSKEYUP:
            {
                const KeyCode key = TranslateKey(wParam, lParam);
                if (key != KeyCode::UNKNOWN)
                {
                    KeyReleasedEvent l_Event(key);
                    Dispatch(l_Event);
                }

                break;
            }
            // Alt+Enter is the application's. Windows would beep for it as a menu key with no menu
            case WM_SYSCHAR:
            {
                if (wParam == VK_RETURN)
                {
                    return 0;
                }

                break;
            }
            case WM_CHAR:
            {
                const auto unit = static_cast<wchar_t>(wParam);
                if (IS_HIGH_SURROGATE(unit))
                {
                    m_HighSurrogate = unit;

                    return 0;
                }

                char32_t codepoint = unit;
                if (IS_LOW_SURROGATE(unit))
                {
                    if (m_HighSurrogate == 0)
                    {
                        return 0;
                    }

                    codepoint = 0x10000u + ((static_cast<char32_t>(m_HighSurrogate) - 0xD800u) << 10) + (static_cast<char32_t>(unit) - 0xDC00u);
                }
                m_HighSurrogate = 0;

                if (codepoint >= 32 && codepoint != 127)
                {
                    KeyTypedEvent l_Event(codepoint);
                    Dispatch(l_Event);
                }

                return 0;
            }
            case WM_SETCURSOR:
            {
                // The borders keep Windows' own resize cursors
                if (LOWORD(lParam) == HTCLIENT)
                {
                    ApplyCursor();

                    return TRUE;
                }

                break;
            }
            case WM_MOUSELEAVE:
            {
                m_TrackingMouse = false;

                MouseLeftEvent l_Event;
                Dispatch(l_Event);

                return 0;
            }
            case WM_MOUSEMOVE:
            {
                if (!m_TrackingMouse)
                {
                    TRACKMOUSEEVENT l_Track{ sizeof(TRACKMOUSEEVENT), TME_LEAVE, m_Handle, 0 };
                    m_TrackingMouse = ::TrackMouseEvent(&l_Track) != FALSE;
                }

                MouseMovedEvent l_Event(static_cast<float>(GET_X_LPARAM(lParam)), static_cast<float>(GET_Y_LPARAM(lParam)));
                Dispatch(l_Event);

                return 0;
            }
            case WM_MOUSEWHEEL:
            {
                MouseScrolledEvent l_Event(0.0f, static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA));
                Dispatch(l_Event);

                return 0;
            }
            case WM_MOUSEHWHEEL:
            {
                MouseScrolledEvent l_Event(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA), 0.0f);
                Dispatch(l_Event);

                return 0;
            }
            case WM_LBUTTONDOWN:
            {
                OnMouseButton(MouseCode::TR_LEFT, true);

                return 0;
            }
            case WM_LBUTTONUP:
            {
                OnMouseButton(MouseCode::TR_LEFT, false);

                return 0;
            }
            case WM_RBUTTONDOWN:
            {
                OnMouseButton(MouseCode::TR_RIGHT, true);

                return 0;
            }
            case WM_RBUTTONUP:
            {
                OnMouseButton(MouseCode::TR_RIGHT, false);

                return 0;
            }
            case WM_MBUTTONDOWN:
            {
                OnMouseButton(MouseCode::TR_MIDDLE, true);

                return 0;
            }
            case WM_MBUTTONUP:
            {
                OnMouseButton(MouseCode::TR_MIDDLE, false);

                return 0;
            }
            case WM_DROPFILES:
            {
                // Only sent once SetAcceptsFiles has asked for it. The handle is the system's to free, whatever is read from it
                const HDROP l_Drop = reinterpret_cast<HDROP>(wParam);
                const UINT l_Count = ::DragQueryFileW(l_Drop, 0xFFFFFFFF, nullptr, 0);
                std::vector<std::filesystem::path> l_Paths;
                for (UINT it_File = 0; it_File < l_Count; ++it_File)
                {
                    std::wstring l_Path(::DragQueryFileW(l_Drop, it_File, nullptr, 0), L'\0');
                    if (!l_Path.empty() && ::DragQueryFileW(l_Drop, it_File, l_Path.data(), static_cast<UINT>(l_Path.size() + 1)) != 0)
                    {
                        l_Paths.emplace_back(std::move(l_Path));
                    }
                }

                ::DragFinish(l_Drop);
                if (!l_Paths.empty())
                {
                    FilesDroppedEvent l_Event(std::move(l_Paths));
                    Dispatch(l_Event);
                }

                return 0;
            }
            case WM_XBUTTONDOWN:
            case WM_XBUTTONUP:
            {
                const MouseCode l_Button = GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? MouseCode::TR_BUTTON_3 : MouseCode::TR_BUTTON_4;
                OnMouseButton(l_Button, message == WM_XBUTTONDOWN);

                return TRUE;
            }
            default:
            {
                break;
            }
        }

        return ::DefWindowProcW(m_Handle, message, wParam, lParam);
    }
}