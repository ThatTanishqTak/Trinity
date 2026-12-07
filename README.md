# Trinity

Trinity is a personal C++ game engine with its own editor (Forge), project and version manager (Hub), and standalone player (Runtime). You can write gameplay in C# or C++.

[Build from source](#building-from-source) · [Using Trinity](#using-trinity) · [OpenXR](#openxr) · [Releases](https://github.com/ThatTanishqTak/Trinity/releases)

| Target | Purpose |
| --- | --- |
| `Trinity-Engine` | Engine library. Shared by default in Debug and Release, static in Distribution. |
| `Trinity-Forge` | Scene and project editor. |
| `Trinity-Hub` | Installs engine versions, creates and lists projects, and opens them in Forge. |
| `Trinity-Runtime` | Standalone player for exported games. |
| `Trinity-Sandbox` | Test application for engine features and the default Visual Studio startup project. |
| `Trinity-Tools` | Shared utilities for Forge and Hub, including toolchain discovery and project thumbnails. |
| `Trinity-ScriptCore` | The .NET 10 API used by C# game scripts. |
| `Trinity-ScriptGenerator` | Roslyn source generator that registers C# script classes and checks their fields. |
| `Trinity-InteropGen` | Build-time tool that generates ScriptCore’s native bindings. |

The C# targets are built when a .NET 10 SDK is available. See [Requirements](#requirements).

## Platform status

Windows supports native windows, gamepads and game exports. Linux and macOS have build presets for headless applications. Experimental headset rendering runs on Windows with D3D12 and [OpenXR](#openxr).

## Engine features

| Area | Features |
| --- | --- |
| Rendering | D3D12, Vulkan 1.4 and null backends, a frame graph, bindless resources, sprite rendering, clustered lighting, metallic-roughness PBR, cascaded and spot shadows, image-based lighting, tone mapping, debug drawing and entity picking. The macOS Vulkan path uses MoltenVK. Native Metal is planned. |
| Shaders | Slang shaders compiled to SPIR-V and DXIL at build time. |
| Scenes | EnTT entities and components, prefabs and prefab variants, and YAML scene files. |
| Physics | Jolt for 3D and Box2D for 2D, with rigid bodies, colliders, joints, triggers, character controllers and collision layers. |
| Audio | miniaudio, with mixer groups, snapshots, effects, sound events and streamed clips. |
| UI | RmlUi for screen-space and world-space game UI. Dear ImGui and ImGuizmo for the editor. |
| Input | Keyboard, mouse and Windows gamepads through GameInput. Input action maps, local multiplayer and rebinding. |
| Assets | Imports PNG, JPEG, TGA, BMP, PSD, HDR, glTF/GLB, FBX, OBJ, DAE, WAV, FLAC, MP3, OGG, RML/RCSS, TTF and OTF. Textures use KTX2 with Basis Universal, and meshes are optimised with meshoptimizer. |
| Files | A virtual file system with directory, memory and compressed `.trpak` mounts, plus ZIP reading and writing and a directory watcher. |
| Core | Job system, profiler with Chrome trace captures, console variables, frame allocator, tagged memory tracking and spdlog logging. |
| Scripting | C# on .NET 10 with hot reload in Forge and NativeAOT for exports. C++ game modules also support hot reload. |
| VR | Experimental OpenXR stereo rendering on Windows with D3D12. Sandbox includes a test room for real and simulated headsets. |

## Using Trinity

### Hub

- **Installs** downloads engine versions from GitHub Releases, installs from a local `Trinity-<version>-<platform>-<arch>.zip`, or locates a build you compiled yourself. Hub verifies ZIP archives against their SHA-256 before unpacking them.
- **Projects** shows your projects in a list or thumbnail grid, with favourites first. You can open a project, upgrade it to a newer engine version, run its last export, or reveal its folder. Hub backs up projects before upgrading them.
- **New Project** creates a C# or C++ project from a template and an installed engine version.
- **Settings** controls the theme, UI scale, and default install and project locations.

Hub’s Installs page checks the tools and runtimes available on your machine.

| Requirement | Used for |
| --- | --- |
| .NET 10 SDK | Building C# scripts and exporting C# games with NativeAOT. |
| C++ compiler | Building C++ game modules and players, and linking exported C# games. On Windows, install Visual Studio’s *Desktop development with C++* workload. |
| CMake 3.30+ and Ninja | Building C++ modules and players. Make is also accepted outside Windows. |
| GameInput runtime | Windows gamepad support. The installer is included in the engine version’s `Redist` directory. |
| Vulkan loader | Running the Vulkan backend on Windows. D3D12 remains available without it. |

### Projects

| Template | Starting scene and assets |
| --- | --- |
| Empty | An empty starting scene. |
| 2D | An orthographic camera, a sprite, starter input actions and an audio mixer. |
| 3D | A perspective camera, a sun with shadows, a generated sky, a ground plane and a cube with colliders, starter input actions and an audio mixer. |

The starter input actions have *Gameplay* and *UI* maps. The mixer has *Music*, *SFX* and *UI* groups.

```text
MyGame/
  MyGame.trproj        Project file
  Assets/              Scenes, materials, textures, models, audio and UI
  Scripts/             C# project and scripts, with MyGame.slnx at the project root
  Source/              C++ module source and CMakeLists.txt
  Cache/               Thumbnail, logs, editor lock and last export information
  Build/               Script and module build output
  Builds/              Default game export directory
```

New projects ignore `Cache/`, `Build/`, `Builds/` and `Saved/` in Git.

| Extension | Contents |
| --- | --- |
| `.trproj` | Project settings |
| `.trscene` | Scene |
| `.trprefab` | Prefab or prefab variant |
| `.trmat` | Material |
| `.trinput` | Input actions |
| `.trmixer` | Audio mixer |
| `.trsound` | Sound event |
| `.meta` | Asset ID, importer and import settings |
| `.trpak` | Exported game’s asset pack |
| `.trgame` | Game settings inside the exported pack |

### Forge

| Panel | What you can do |
| --- | --- |
| Scene | Edit in 2D or 3D with transform gizmos, snapping and camera bookmarks. |
| Game | View the scene through its primary camera. |
| Hierarchy | Search, rename, hide and reparent entities, including multiple selected entities at once. |
| Properties | Edit components and asset import settings. Fields with different values show a dash when you select multiple entities. |
| Content Browser | Create, import, reimport and find references to assets. Drag files in from the file manager to import them. |
| Console | Filter logs, inspect console variables and run commands. |
| Build | Choose the target, included scenes and output folder, then build or build and run. |
| Project Settings | Configure the player, window, graphics, audio, physics and collision layers. |
| Input Actions, Audio Mixer, Sound Event | Edit `.trinput`, `.trmixer` and `.trsound` assets. |

Forge supports undo for scene and asset edits. It periodically backs up unsaved scene changes and offers to recover them after a crash. You can save panel arrangements as named layouts. On Windows, Forge can draw a custom title bar with its menus.

Open **Keyboard Shortcuts** with `Ctrl+/` to rebind commands.

| Default keys | Action |
| --- | --- |
| `Ctrl+K` | Open the command palette. |
| `Ctrl+P` / `Ctrl+Shift+P` / `Ctrl+Alt+P` | Play or stop, pause, or step one frame. |
| `Ctrl+S` / `Ctrl+Shift+S` | Save scene or save scene as. |
| `Ctrl+Z` / `Ctrl+Y` | Undo or redo. |
| `Ctrl+D` / `Delete` | Duplicate or delete. |
| `Ctrl+Shift+N` / `Alt+Shift+N` | Create an empty entity or an empty child. |
| `W` / `E` / `R` | Move, rotate or scale. |
| `X` | Toggle between local and world gizmo axes. |
| `F` / `Shift+F` | Frame or frame and follow the selection. |
| `Ctrl+1`–`Ctrl+9` / `1`–`9` | Save or recall a camera bookmark. |
| `Shift+Space` | Maximise or restore the panel under the pointer. |
| `Ctrl+B` / `Ctrl+Shift+B` | Build and run, or open build settings. |
| `Ctrl+,` | Open preferences. |

### OpenXR

Headset rendering is experimental. A physical headset requires Windows, D3D12 and an active OpenXR runtime. Trinity uses the GPU selected by that runtime and renders each eye from its own pose and field of view. Runtime uses the scene’s primary camera as the origin for the headset views.

After a Windows Debug build, start the Sandbox test room from the repository root:

```powershell
.\bin\Debug-Windows-x86_64\Trinity\Trinity-Sandbox.exe --xr=required
```

To run the test with a simulated headset in Debug or Release:

```powershell
.\bin\Debug-Windows-x86_64\Trinity\Trinity-Sandbox.exe --xr=required --set=xr.simulate=true
```

Sandbox logs the XR session state and checks rendering for both eyes. Use `--xr=optional` to allow a desktop fallback if XR is unavailable. Use `--xr=off` to disable XR.

### Scripting in C#

Create a script from **Content Browser → Create → Script**. A script derives from `Trinity.Script`. Forge rebuilds `Scripts/` with `dotnet build` when files change and reloads the scripts in the editor. Public fields and fields marked `[Field]` appear in Properties. Use `[Hide]` to hide a public field.

```csharp
using Trinity;

namespace MyGame
{
    public class Mover : Script
    {
        public float Speed = 3.0f;
        public InputAction Move;

        public override void OnCreate()
        {
            if (Move.Path.Length == 0)
            {
                Move = InputAction.Find("Move");
            }

            Log.Info($"{Entity.Name} is ready");
        }

        public override void OnUpdate(float timestep)
        {
            Vector2 input = Move.ReadVector2();
            Entity.Position += new Vector3(input.X, 0.0f, -input.Y) * Speed * timestep;
        }
    }
}
```

| Callback | When it runs |
| --- | --- |
| `OnCreate`, `OnDestroy` | When the script starts or stops. |
| `OnReloaded` | After a hot reload, in place of `OnCreate`. |
| `OnFixedUpdate(step)` | Once per physics step. |
| `OnUpdate(timestep)`, `OnLateUpdate(timestep)` | Once per frame. |
| `OnContactBegin`, `OnContactStay`, `OnContactEnd`, `OnTriggerEnter`, `OnTriggerExit`, `OnJointBreak`, `OnCharacterHit` | On physics events. |

Use `StartCoroutine` with yields such as `WaitForSeconds`, `WaitForFrames` and `WaitUntil`, or schedule work with `Invoke` and `InvokeRepeating`. Access components with `Entity.Get<T>()`, `TryGet`, `Add` and `Remove`. If a callback throws, the engine logs the exception and stops calling that script.

Forge can open scripts in Visual Studio, Rider, VS Code or the system’s default editor and generate debugger settings.

### Scripting in C++

Forge builds C++ game modules from `Source/` using CMake and Ninja, then reloads the module after a successful build. List editable fields in the class’s `TR_SCRIPT` block. A module needs one `TR_GAME_MODULE()` declaration, which Forge includes when it generates a C++ project.

```cpp
#include <Trinity.hpp>

namespace MyGame
{
    class Mover : public Trinity::Script
    {
    public:
        float Speed = 3.0f;

        void OnUpdate(Trinity::Timestep timestep) override
        {
            GetEntity().Patch<Trinity::TransformComponent>([&](Trinity::TransformComponent& transform)
            {
                transform.Position.x += Speed * timestep;
            });
        }
    };
}

TR_SCRIPT(MyGame::Mover)
{
    TR_FIELD(Speed);
}
```

C++ scripts use the same callbacks as C# scripts. C++ module hot reload requires a shared-engine Debug or Release build.

### Exporting a game

Open the **Build** panel in Forge, select the scenes to include, choose the output folder and click **Build**. A Windows export contains the player executable, `Game.trpak`, compiled shaders, the D3D12 Agility SDK runtime and the GameInput installer. The pack contains game settings and assets referenced by the included scenes, input actions and mixer.

C# exports use NativeAOT and run without a separate .NET installation. A standard export uses the Distribution player and links C++ game code into it. A **Development Build** uses the Release player with the shared engine and game module. Press `F3` for stats and recent logs or `F4` for the RmlUi debugger.

To export from the command line:

```bat
Trinity-Forge --project=MyGame\MyGame.trproj --export=MyGame\Builds\Windows
```

## Building from source

```sh
git clone https://github.com/ThatTanishqTak/Trinity.git
cd Trinity
```

### Requirements

| Platform or tool | Requirement |
| --- | --- |
| Windows 11 | Visual Studio 2026 with the *Desktop development with C++* workload, and Git. |
| Linux | Clang 17+ or GCC 14+, Ninja and Git. |
| macOS | Apple Clang, Ninja and Git. The Vulkan path uses MoltenVK. |
| CMake | 3.30+ for the Ninja presets. The Visual Studio 2026 generator requires 4.2+. |
| Vulkan SDK 1.4.363.0 | Provides `slangc` and `spirv-val`. Set `VULKAN_SDK` to the SDK directory. The build can proceed without `slangc`, with shader compilation skipped. |
| .NET 10 SDK | Version 10.0.100 or a newer .NET 10 feature band, as specified in `global.json`. Optional for engine builds that omit C# scripting. |

CMake requests C++23 with MSVC and C++26 with other compilers. Use the Vulkan SDK version that matches the pinned `Vulkan-Headers`. CMake warns if the headers in `VULKAN_SDK` differ from the pin.

### Windows

To generate a Visual Studio solution:

```bat
Scripts\Setup.bat
```

This runs `Scripts\Bootstrap.ps1` and configures the `windows-vs2026` preset. Open the solution under `out\windows-vs2026` and build. `Trinity-Sandbox` is the default startup project.

To build with Ninja, run these commands in a *Developer PowerShell for VS 2026*:

```powershell
powershell -ExecutionPolicy Bypass -File Scripts\Bootstrap.ps1
cmake --preset windows-ninja
cmake --build --preset windows-ninja-debug
.\bin\Debug-Windows-x86_64\Trinity\Trinity-Sandbox.exe
```

Visual Studio’s *Open Folder* mode can also use the CMake presets.

### Linux

```sh
bash Scripts/Bootstrap.sh
cmake --preset linux-clang
cmake --build --preset linux-clang-debug
./bin/Debug-Linux-x86_64/Trinity/Trinity-Sandbox --frames=3
```

To build with GCC, use `linux-gcc` and `linux-gcc-debug`.

### macOS

```sh
bash Scripts/Bootstrap.sh
cmake --preset macos
cmake --build --preset macos-debug
```

On Apple Silicon, run `./bin/Debug-Darwin-arm64/Trinity/Trinity-Sandbox --frames=3`. On Intel Macs, use `Debug-Darwin-x86_64` in the path. Linux and macOS applications currently run headless.

### Presets and configurations

| Configure preset | Generator and toolchain |
| --- | --- |
| `windows-vs2026` | Visual Studio 2026 solution |
| `windows-ninja` | Ninja Multi-Config with MSVC |
| `linux-clang` | Ninja Multi-Config with Clang |
| `linux-gcc` | Ninja Multi-Config with GCC |
| `macos` | Ninja Multi-Config with Apple Clang |

| Configuration | What it builds |
| --- | --- |
| `Debug` | Unoptimised binaries with assertions and full logging. |
| `Release` | Optimised binaries with assertions, logging and debug symbols. |
| `Distribution` | Shipping binaries with a static engine. Assertions, trace and info logging, and the Windows console window are disabled. |

Build presets follow `<configure-preset>-<configuration>`, for example `windows-vs2026-release`.

Binaries go to `bin/<configuration>-<system>-<architecture>/Trinity/`. CMake files and intermediates go to `out/<configure-preset>/`. Use **Locate** in Hub’s **Installs** page to register a local build.

### CMake options

| Option | Default | Purpose |
| --- | --- | --- |
| `TRINITY_SHARED_ENGINE` | `ON` | Build a shared engine in Debug and Release. Set `OFF` for static linking in all configurations. |
| `TRINITY_ENABLE_DOTNET` | `ON` | Build the C# targets when a .NET 10 SDK is available. |
| `TRINITY_RHI_D3D12`, `TRINITY_RHI_VULKAN` | Platform-dependent | Compile the rendering backends. Windows enables both. Linux and macOS enable Vulkan. |
| `TRINITY_XR` | `ON` on Windows | Build OpenXR support and the loader. Linux can opt in to the code and loader. Physical headset rendering uses D3D12 on Windows. |
| `TRINITY_PHYSICS_AVX2` | `ON` | Build physics libraries for AVX2, FMA, F16C, LZCNT and TZCNT. Trinity checks CPU capabilities at startup. Set `OFF` to build for SSE4.2. |
| `TRINITY_ENABLE_PROFILING` | `ON` | Compile profiling scopes in Debug and Release. |
| `TRINITY_TRACK_GLOBAL_ALLOCATIONS` | `ON` | Track global `new` and `delete` under memory tags. |
| `TRINITY_ENABLE_LTO` | `OFF` | Enable link-time optimisation in Distribution. |
| `TRINITY_WARNINGS_AS_ERRORS` | `OFF` | Treat warnings in Trinity targets as errors. |
| `TRINITY_SLANGC` | Auto-detected | Override the path to `slangc` when needed. |

### Dependencies

The libraries under `Vendor/` are Git submodules that point to forks under `ThatTanishqTak`. `Scripts/Vendor.lock` records the exact commit for each fork. The bootstrap scripts initialise submodules, update changed URLs and check out the pinned revisions.

| Area | Libraries |
| --- | --- |
| Core | spdlog, glm, EnTT, yaml-cpp, simdjson |
| Rendering | Vulkan-Headers, volk, VulkanMemoryAllocator, DirectX-Headers, D3D12MemoryAllocator |
| Physics | JoltPhysics, Box2D |
| Assets | stb, KTX-Software, fastgltf, Assimp, meshoptimizer |
| Audio | miniaudio |
| UI and fonts | Dear ImGui (docking), ImGuizmo, RmlUi, FreeType |
| XR | OpenXR-SDK |

On Windows, `Scripts/Bootstrap.ps1` also downloads two NuGet packages into `Vendor/`.

| Lock file | Package | Behaviour when absent |
| --- | --- | --- |
| `Scripts/AgilitySDK.lock` | `Microsoft.Direct3D.D3D12` | D3D12 uses the Windows runtime. |
| `Scripts/GameInput.lock` | `Microsoft.GameInput` | The build omits gamepad support. |

Both lock files pin a version and SHA-256. The Agility SDK version must match the `DirectX-Headers` pin.

To fetch the committed submodules directly:

```sh
git submodule update --init --depth 1
```

To build the vendor targets after configuring, use a build preset such as `windows-ninja-debug`:

```sh
cmake --build --preset <build-preset> --target Trinity-Vendor
```

#### Adding or upgrading a dependency

1. Fork the library. If you need a commit outside its default branch, clear *Copy the main branch only* when creating the fork.
2. For an existing fork, sync the default branch or fetch and push the branch with the commit you need.
3. Set the fork URL and full commit hash in `Scripts/Vendor.lock`.
4. Run the platform’s bootstrap script, rebuild `Trinity-Vendor`, and commit the lock file, submodule pointer and any `.gitmodules` changes.

#### Test models

Run `Scripts/FetchSamples.sh` or `Scripts/FetchSamples.ps1` to download the glTF models pinned in `Scripts/Samples.lock` into `Trinity-Forge/Tests/Models`. Then run `Trinity-Forge --import-test` to import them.

### Packaging a release

```sh
cmake -P Scripts/Package.cmake
```

The script configures the platform’s preset, builds Release and Distribution from the same commit and writes these files to `out/Packages/`:

- `Trinity-<version>-<platform>-<arch>.zip` contains the engine version that Hub installs.
- `Trinity-<version>-<platform>-<arch>-symbols.zip` contains debug symbols for the Release binaries.
- `TrinityHub-<hub version>-<platform>-<arch>.zip` contains the standalone Hub.

Each archive gets a `.sha256` file. The script prints a `gh release create` command after packaging. Use `-DALLOW_CHANGES=ON` to allow a dirty working tree, `-DPRESET=<name>` to choose another preset, `-DBUILD=OFF` to package existing builds, or `-DOUTPUT=<folder>` to change the output location.

The root `CMakeLists.txt` sets the engine version in `project(VERSION ...)` and the Hub version in `TRINITY_HUB_VERSION`. Linux packaging requires `bsdtar` and `objcopy`.

## Command-line options

| Option | Behaviour |
| --- | --- |
| `--headless` | Run without a window or renderer. |
| `--frames=<n>` | Exit after `n` frames. |
| `--d3d12`, `--vulkan` | Select the rendering backend. |
| `--xr=off\|optional\|required` | Disable XR, allow a desktop fallback, or require XR at startup. |
| `--set=<name>=<value>` | Set a console variable. Repeat to set multiple values. |
| `--log-dir=<path>`, `--saves=<path>`, `--cache-dir=<path>` | Override log, save and cache locations. |
| `--profile` | Log a profiler summary on exit. |
| `--profile-capture[=<path>]`, `--profile-capture-frames=<n>` | Write a Chrome trace. The default capture is 300 frames. |

Logs go to `<executable>.log` in the user’s data directory. On Windows the default is `%LOCALAPPDATA%\Trinity\Logs`. Hub launches Forge with the project’s `Cache/Logs` directory.

### Forge

| Option | Behaviour |
| --- | --- |
| `--project=<file>` | Open a project. |
| `--new-project=<folder> --language=CSharp\|Cpp [--template=<name>]` | Create a project. |
| `--upgrade-project=<file>` | Upgrade an older project. |
| `--export=<folder>` | Export the project. Exit with `0` on success or `1` on failure. |
| `--capture=<png>` | Save a PNG from the scene’s primary camera and exit. |
| `--import-test[=<folder>]` | Import the test models. |

### Runtime

| Option | Behaviour |
| --- | --- |
| `--pack=<path>` | Load a game pack from a different location. |
| `--scene=<path or ID>` | Override the starting scene. |

## Source layout

| Folder | Contents | Extension |
| --- | --- | --- |
| `Include/` | Public headers | `.hpp` |
| `Internal/` | Private headers | `.hpp` |
| `Source/` | Implementation | `.cpp` |

The trees mirror one another. For example, `Include/Trinity/Core/Window.hpp` corresponds to `Source/Trinity/Core/Window.cpp`. Include headers by their path relative to the tree root, such as `#include "Trinity/Core/Window.hpp"`.

Engine consumers can include `Include/`. The engine alone uses `Internal/`. Add a header to the public tree when a consumer needs it and list new files in the target’s `CMakeLists.txt`.

## Writing a standalone application

Games made in Forge use `Trinity-Runtime`. A standalone engine application such as Sandbox derives from `Trinity::Application` and adds its own layers.

```cpp
#include <Trinity.hpp>
#include <Trinity/Core/EntryPoint.hpp> // Include in exactly one source file.

class GameLayer final : public Trinity::Layer
{
public:
    GameLayer()
        : Layer("Game")
    {
    }

    void OnAttach() override { /* ... */ }
    void OnUpdate(Trinity::Timestep timestep) override { /* ... */ }
    void OnEvent(Trinity::Event& event) override { /* ... */ }
    void OnImGuiRender() override { /* ... */ }
};

class Game final : public Trinity::Application
{
public:
    explicit Game(Trinity::ApplicationSpecification specification)
        : Application(std::move(specification))
    {
        PushLayer<GameLayer>();
    }
};

Trinity::Application* Trinity::CreateApplication(ApplicationCommandLineArgs args)
{
    ApplicationSpecification specification;
    specification.Name = "My Game";
    specification.Window.Title = "My Game";
    specification.CommandLineArgs = args;
    return new Game(std::move(specification));
}
```

A layer can draw through `OnRender(RHI::CommandList&)` or add passes in `OnBuildFrameGraph`. `ApplicationSpecification` sets window options, graphics API order, and whether to start .NET, audio and game UI.