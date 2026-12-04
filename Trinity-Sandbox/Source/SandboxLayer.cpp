#include "SandboxLayer.hpp"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    // 100,000 sprites over 64 textures, each 16x16 RGBA8 KTX2 written in memory and served from /cache
    constexpr std::string_view c_SpriteTestRoot = "/saves/sandbox/sprites";
    constexpr std::uint32_t c_SpriteTextureCount = 64;
    constexpr std::uint32_t c_SpriteTextureSize = 16;
    constexpr std::uint32_t c_SpriteCount = 100000;
    constexpr std::uint32_t c_SpriteGroupSize = 10;
    constexpr std::uint32_t c_SpriteSeed = 20261008;
    constexpr std::uint64_t c_SpriteCheckFrame = 100;
    constexpr std::uint64_t c_SpriteReportFrame = 1000;
    constexpr std::uint64_t c_SpriteLoadTimeoutFrames = 600;
    constexpr std::uint32_t c_SpriteReadbackSize = 128;

    // The Renderer's display format, which its tonemap pass writes
    constexpr Trinity::RHI::Format c_SpriteReadbackFormat = Trinity::RHI::Format::RGBA8Unorm;
    constexpr std::array<float, 4> c_SpriteReadbackClear{ 0.0f, 0.0f, 0.0f, 1.0f };

    // Exposure 1 and no curve, so unlit sprites reach the readback as they were drawn
    constexpr Trinity::ToneMapping c_SpriteReadbackToneMapping{ Trinity::c_NeutralEV100, Trinity::Tonemapper::None };

    // An sRGB texture of one grey, which must come back from the readback as the same 8-bit value
    constexpr std::string_view c_GreyTextureName = "Grey.png";
    constexpr std::uint8_t c_GreyValue = 128;

    // The Game UI probe's reference document. Every colour is opaque but one half-transparent white
    constexpr std::string_view c_UIProbePath = "/saves/sandbox/ui/Probe.rml";
    constexpr std::uint32_t c_UIProbeSize = 128;
    constexpr std::string_view c_UIProbeDocument = R"(<rml>
<head>
<style>
@font-face { font-family: Probe; src: "/engine/fonts/JetBrainsMonoNLNerdFontPropo-Regular.ttf"; }
body { width: 128px; height: 128px; margin: 0px; background-color: #000000; font-family: Probe; font-size: 24px; color: #ffffff; }
div, img { position: absolute; display: block; }
#text { left: 4px; top: 0px; }
#border { left: 4px; top: 30px; width: 24px; height: 24px; border: 4px #ff0000; background-color: #0000ff; }
#image { left: 40px; top: 30px; width: 32px; height: 32px; }
#grey { left: 76px; top: 30px; width: 16px; height: 16px; }
#half { left: 96px; top: 30px; width: 16px; height: 16px; background-color: #ffffff80; }
#clip { left: 76px; top: 56px; width: 20px; height: 20px; overflow: hidden; }
#turned { left: 20px; top: 80px; width: 32px; height: 32px; transform: rotate(45deg); overflow: hidden; background-color: #ffff00; }
#clip div, #turned div { position: static; width: 60px; height: 60px; }
#clip div { background-color: #00ff00; }
#turned div { background-color: #ff00ff; }
</style>
</head>
<body>
<div id="text">█</div>
<div id="border"></div>
<img id="image" src="../sprites/Sprite00.png"/>
<img id="grey" src="../sprites/Grey.png"/>
<div id="half"></div>
<div id="clip"><div></div></div>
<div id="turned"><div></div></div>
</body>
</rml>)";

    constexpr float c_ClearCycleSeconds = 10.0f;

    // The buffer holds c_ComputeWordCount words from each of two dispatches, and the texture is square
    constexpr std::uint32_t c_ComputeWordCount = 4096;
    constexpr std::uint32_t c_ComputeBufferGroupSize = 64;
    constexpr std::uint32_t c_ComputeTextureSize = 64;
    constexpr std::uint32_t c_ComputeTextureGroupSize = 8;

    // ComputeTest.slang's push constants: two descriptor handles, then the word count and texture size
    struct ComputePushData
    {
        std::array<std::uint32_t, 2> Buffer{};
        std::array<std::uint32_t, 2> Texture{};
        std::uint32_t Count = 0;
        std::uint32_t Size = 0;
    };

    static_assert(sizeof(ComputePushData) == 24);

    // The words FillBuffer and then ReverseBuffer write, as ComputeTest.slang computes them
    std::vector<std::uint32_t> MakeComputeWords()
    {
        std::vector<std::uint32_t> l_Words(std::size_t{ c_ComputeWordCount } * 2);
        for (std::uint32_t it_Index = 0; it_Index < c_ComputeWordCount; ++it_Index)
        {
            l_Words[it_Index] = it_Index * 2654435761u + 0x9E3779B9u;
        }

        for (std::uint32_t it_Index = 0; it_Index < c_ComputeWordCount; ++it_Index)
        {
            const std::uint32_t l_Word = l_Words[c_ComputeWordCount - 1 - it_Index];
            l_Words[c_ComputeWordCount + it_Index] = ((l_Word << 7) | (l_Word >> 25)) ^ it_Index;
        }

        return l_Words;
    }

    // The RGBA8 texel FillTexture writes at a column and row
    std::array<std::uint8_t, 4> MakeComputeTexel(std::uint32_t x, std::uint32_t y)
    {
        return { static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(y), static_cast<std::uint8_t>((x * 3 + y * 5) & 0xFF), 255 };
    }

    // The first word of a readback that differs from the expected words, or nothing when all match
    std::optional<std::size_t> FindWrongWord(std::span<const std::byte> data, std::span<const std::uint32_t> expected)
    {
        for (std::size_t it_Word = 0; it_Word < expected.size(); ++it_Word)
        {
            if ((it_Word + 1) * 4 > data.size() || std::memcmp(data.data() + it_Word * 4, &expected[it_Word], 4) != 0)
            {
                return it_Word;
            }
        }

        return std::nullopt;
    }

    // The first texel of a readback that differs from what FillTexture writes, or nothing if all match
    std::optional<std::array<std::uint32_t, 2>> FindWrongTexel(std::span<const std::byte> data, std::uint64_t rowPitch)
    {
        if (data.size() < rowPitch * c_ComputeTextureSize)
        {
            return std::array<std::uint32_t, 2>{ 0, 0 };
        }

        for (std::uint32_t it_Y = 0; it_Y < c_ComputeTextureSize; ++it_Y)
        {
            for (std::uint32_t it_X = 0; it_X < c_ComputeTextureSize; ++it_X)
            {
                const std::array<std::uint8_t, 4> l_Expected = MakeComputeTexel(it_X, it_Y);
                if (std::memcmp(data.data() + static_cast<std::size_t>(it_Y * rowPitch + it_X * 4), l_Expected.data(), l_Expected.size()) != 0)
                {
                    return std::array<std::uint32_t, 2>{ it_X, it_Y };
                }
            }
        }

        return std::nullopt;
    }

    // A cube and an array, each with two mips, every mip of every layer cleared to its own colour
    constexpr std::uint32_t c_LayeredCubeSize = 16;
    constexpr std::uint32_t c_LayeredArrayWidth = 32;
    constexpr std::uint32_t c_LayeredArrayHeight = 16;
    constexpr std::uint32_t c_LayeredArrayLayers = 4;
    constexpr std::uint32_t c_LayeredMipLevels = 2;

    // LayeredTest.slang's push constants: four descriptor handles, then the mip and layer counts
    struct LayeredPushData
    {
        std::array<std::uint32_t, 2> Cube{};
        std::array<std::uint32_t, 2> Array{};
        std::array<std::uint32_t, 2> Sampler{};
        std::array<std::uint32_t, 2> Output{};
        std::uint32_t MipLevels = 0;
        std::uint32_t ArrayLayers = 0;
    };

    static_assert(sizeof(LayeredPushData) == 40);

    // Red counts layers, green mips, and blue tells the cube from the array, each stored exactly
    std::array<std::uint8_t, 4> MakeLayerColor(bool cube, std::uint32_t layer, std::uint32_t mipLevel)
    {
        return { static_cast<std::uint8_t>((layer + 1) * 32), static_cast<std::uint8_t>((mipLevel + 1) * 64), static_cast<std::uint8_t>(cube ? 0x40 : 0xC0), 255 };
    }

    // Nine 32x32 cells side by side, each drawn through its own viewport with its own pipeline
    constexpr std::uint32_t c_RasterCellSize = 32;
    constexpr std::uint32_t c_RasterCellCount = 9;
    constexpr std::uint32_t c_RasterFloatSize = 4;

    // RasterTest.slang's push constants: a triangle in clip space and its colour
    struct RasterPushData
    {
        std::array<glm::vec4, 3> Positions{};
        glm::vec4 Color{};
    };

    static_assert(sizeof(RasterPushData) == 64);

    // FNV-1a over every byte a check reads back, logged as "Readback: <check> <hash>" as it returns
    class ReadbackHash
    {
    public:
        explicit ReadbackHash(std::string_view check) : m_Check(check)
        {

        }

        ~ReadbackHash()
        {
            if (m_Added)
            {
                TR_INFO("Readback: {} 0x{:016x}", m_Check, m_Hash);
            }
        }

        ReadbackHash(const ReadbackHash&) = delete;
        ReadbackHash& operator=(const ReadbackHash&) = delete;

        void Add(std::span<const std::byte> data)
        {
            for (const std::byte it_Byte : data)
            {
                m_Hash = (m_Hash ^ std::to_integer<std::uint64_t>(it_Byte)) * 1099511628211ull;
            }

            m_Added = true;
        }

        // The texels of each row of a readback from an offset, leaving out the padding after each row
        void AddRows(std::span<const std::byte> data, std::uint64_t rowPitch, std::uint64_t rowSize, std::uint32_t rows, std::uint64_t offset = 0)
        {
            for (std::uint32_t it_Row = 0; it_Row < rows && offset + it_Row * rowPitch + rowSize <= data.size(); ++it_Row)
            {
                Add(data.subspan(static_cast<std::size_t>(offset + it_Row * rowPitch), static_cast<std::size_t>(rowSize)));
            }

            m_Added = true;
        }

        [[nodiscard]] std::uint64_t Get() const { return m_Hash; }

    private:
        std::string_view m_Check;
        std::uint64_t m_Hash = 14695981039346656037ull;
        bool m_Added = false;
    };

    // A hue in [0, 1) at saturation 0.6 and value 0.5, so the window never gets too bright to look at
    std::array<float, 4> HueToColor(float hue)
    {
        const auto a_Channel = [hue](float offset)
        {
            const float l_K = std::fmod(offset + hue * 6.0f, 6.0f);

            return 0.5f - 0.5f * 0.6f * std::clamp(std::min(l_K, 4.0f - l_K), 0.0f, 1.0f);
        };

        return { a_Channel(5.0f), a_Channel(3.0f), a_Channel(1.0f), 1.0f };
    }

    void AppendU32(std::vector<std::byte>& bytes, std::uint32_t value)
    {
        for (std::uint32_t it_Byte = 0; it_Byte < 4; ++it_Byte)
        {
            bytes.push_back(static_cast<std::byte>((value >> (it_Byte * 8)) & 0xFF));
        }
    }

    void AppendU64(std::vector<std::byte>& bytes, std::uint64_t value)
    {
        AppendU32(bytes, static_cast<std::uint32_t>(value & 0xFFFFFFFF));
        AppendU32(bytes, static_cast<std::uint32_t>(value >> 32));
    }

    // A single-mip RGBA8 KTX2 file: header, level index, data format descriptor, filter key, texels
    std::vector<std::byte> MakeSpriteKtx2(std::span<const std::uint8_t> texels, std::uint32_t size, bool nearest, bool srgb)
    {
        constexpr std::uint32_t c_HeaderSize = 80;
        constexpr std::uint32_t c_LevelIndexSize = 24;
        constexpr std::uint32_t c_DfdSize = 92;
        constexpr std::array<std::uint8_t, 12> c_Identifier{ 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };

        std::vector<std::byte> l_KeyValue;
        if (nearest)
        {
            const std::string l_Pair = std::format("{}{}Nearest{}", Trinity::c_TextureFilterKey, '\0', '\0');
            AppendU32(l_KeyValue, static_cast<std::uint32_t>(l_Pair.size()));
            for (const char it_Character : l_Pair)
            {
                l_KeyValue.push_back(static_cast<std::byte>(it_Character));
            }

            while (l_KeyValue.size() % 4 != 0)
            {
                l_KeyValue.push_back(std::byte{ 0 });
            }
        }

        const std::uint32_t l_DfdOffset = c_HeaderSize + c_LevelIndexSize;
        const std::uint32_t l_KeyValueOffset = l_DfdOffset + c_DfdSize;
        const std::uint32_t l_DataOffset = l_KeyValueOffset + static_cast<std::uint32_t>(l_KeyValue.size());

        std::vector<std::byte> l_File;
        for (const std::uint8_t it_Byte : c_Identifier)
        {
            l_File.push_back(static_cast<std::byte>(it_Byte));
        }

        AppendU32(l_File, srgb ? 43 : 37);
        AppendU32(l_File, 1);
        AppendU32(l_File, size);
        AppendU32(l_File, size);
        AppendU32(l_File, 0);
        AppendU32(l_File, 0);
        AppendU32(l_File, 1);
        AppendU32(l_File, 1);
        AppendU32(l_File, 0);
        AppendU32(l_File, l_DfdOffset);
        AppendU32(l_File, c_DfdSize);
        AppendU32(l_File, l_KeyValue.empty() ? 0 : l_KeyValueOffset);
        AppendU32(l_File, static_cast<std::uint32_t>(l_KeyValue.size()));
        AppendU64(l_File, 0);
        AppendU64(l_File, 0);

        AppendU64(l_File, l_DataOffset);
        AppendU64(l_File, texels.size());
        AppendU64(l_File, texels.size());

        // RGBSDA colour model, BT.709 primaries, a linear or sRGB transfer, then R, G, B and linear alpha
        AppendU32(l_File, c_DfdSize);
        AppendU32(l_File, 0);
        AppendU32(l_File, 2 | ((c_DfdSize - 4) << 16));
        AppendU32(l_File, 1 | (1 << 8) | ((srgb ? 2u : 1u) << 16));
        AppendU32(l_File, 0);
        AppendU32(l_File, 4);
        AppendU32(l_File, 0);
        for (std::uint32_t it_Sample = 0; it_Sample < 4; ++it_Sample)
        {
            const std::uint32_t l_Channel = it_Sample < 3 ? it_Sample : (srgb ? 15 | 0x10 : 15);
            AppendU32(l_File, (it_Sample * 8) | (7 << 16) | (l_Channel << 24));
            AppendU32(l_File, 0);
            AppendU32(l_File, 0);
            AppendU32(l_File, 255);
        }

        l_File.insert(l_File.end(), l_KeyValue.begin(), l_KeyValue.end());
        for (const std::uint8_t it_Byte : texels)
        {
            l_File.push_back(static_cast<std::byte>(it_Byte));
        }

        return l_File;
    }

    // Texture 0 has four coloured quadrants, so a flip shows. The rest are a hue with a darker diagonal
    std::vector<std::uint8_t> MakeSpriteTexels(std::uint32_t index)
    {
        std::vector<std::uint8_t> l_Texels(std::size_t{ c_SpriteTextureSize } * c_SpriteTextureSize * 4);
        const std::array<float, 4> l_Hue = HueToColor(static_cast<float>(index) / static_cast<float>(c_SpriteTextureCount));
        for (std::uint32_t it_Y = 0; it_Y < c_SpriteTextureSize; ++it_Y)
        {
            for (std::uint32_t it_X = 0; it_X < c_SpriteTextureSize; ++it_X)
            {
                std::array<std::uint8_t, 4> l_Texel{ 255, 255, 255, 255 };
                if (index == 0)
                {
                    const bool l_Right = it_X >= c_SpriteTextureSize / 2;
                    const bool l_Bottom = it_Y >= c_SpriteTextureSize / 2;
                    l_Texel = !l_Bottom ? (l_Right ? std::array<std::uint8_t, 4>{ 0, 255, 0, 255 } : std::array<std::uint8_t, 4>{ 255, 0, 0, 255 }) : (l_Right ? std::array<std::uint8_t, 4>{ 255, 255, 0, 255 } : std::array<std::uint8_t, 4>{ 0, 0, 255, 255 });
                }
                else
                {
                    const float l_Shade = it_X == it_Y ? 0.5f : 1.0f;
                    for (std::size_t it_Channel = 0; it_Channel < 3; ++it_Channel)
                    {
                        l_Texel[it_Channel] = static_cast<std::uint8_t>(std::lround((1.0f - l_Hue[it_Channel]) * l_Shade * 255.0f));
                    }
                }

                std::memcpy(l_Texels.data() + (std::size_t{ it_Y } * c_SpriteTextureSize + it_X) * 4, l_Texel.data(), 4);
            }
        }

        return l_Texels;
    }

    // Files only. Emptied folders stay, which the registry ignores
    void RemoveFiles(std::string_view directory)
    {
        const Trinity::Expected<std::vector<Trinity::DirectoryEntry>, Trinity::FileError> l_Entries = Trinity::FileSystem::List(directory);
        if (!l_Entries)
        {
            return;
        }

        for (const Trinity::DirectoryEntry& it_Entry : *l_Entries)
        {
            const std::string l_Path = std::format("{}/{}", directory, it_Entry.Name);
            if (it_Entry.Type == Trinity::FileType::Directory)
            {
                RemoveFiles(l_Path);
            }
            else
            {
                static_cast<void>(Trinity::FileSystem::RemoveFile(l_Path));
            }
        }
    }

    Trinity::ConsoleVariable<float> s_ReportInterval("sandbox.report_interval", 1.0f, "Seconds between Sandbox fps reports");
    Trinity::ConsoleVariable<bool> s_ListConsoleVariables("sandbox.list_cvars", false, "Log every console variable when the Sandbox starts", Trinity::ConsoleVariableFlags::ReadOnly);
    Trinity::ConsoleVariable<bool> s_ResizeTest("sandbox.resize_test", false, "Once the sprites run, gives the window a new size every frame for 200 frames and checks that Renderer memory stays flat", Trinity::ConsoleVariableFlags::ReadOnly);

    // Added to the Renderer's graph every frame, writing a texture nobody reads, so the graph culls it
    constexpr std::string_view c_UnusedPassName = "Sandbox unused";

    // The window cycles through 25 sizes, so after 100 and after 200 resizes it has seen the same ones
    constexpr std::uint32_t c_ResizeCount = 200;
    constexpr std::uint32_t c_ResizeCycle = 25;
    constexpr std::uint32_t c_ResizeStep = 16;
    constexpr std::uint32_t c_ResizeBaseWidth = 640;
    constexpr std::uint32_t c_ResizeBaseHeight = 360;

    // The file whose sub-assets are the test meshes, standing in for a model an importer reads
    constexpr std::string_view c_ModelName = "Shapes.model";
    constexpr std::uint32_t c_MeshSeed = 20261015;
    constexpr std::uint32_t c_GridSize = 260;
    constexpr std::uint32_t c_MeshChurnLoads = 1000;
    constexpr std::uint32_t c_MeshChurnPerFrame = 12;
    constexpr std::uint32_t c_MeshChurnMaxLifetime = 3;
    constexpr std::uint64_t c_MeshSettleFrames = 120;
    constexpr float c_MeshDirectionDot = 0.9999f;

    // Six faces of four vertices. The bottom and back have left-handed tangents. Two use slot 1
    Trinity::MeshData MakeCubeMesh()
    {
        struct Face
        {
            glm::vec3 Normal;
            glm::vec3 Tangent;
            float Handedness = 1.0f;
        };

        const std::array<Face, 6> l_Faces
        { {
            { { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, 1.0f },
            { { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, 1.0f },
            { { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, 1.0f },
            { { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, -1.0f },
            { { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f }, 1.0f },
            { { 0.0f, 0.0f, -1.0f }, { -1.0f, 0.0f, 0.0f }, -1.0f }
        } };

        Trinity::MeshData l_Mesh;
        for (const Face& it_Face : l_Faces)
        {
            const std::uint32_t l_Base = static_cast<std::uint32_t>(l_Mesh.Positions.size());
            const glm::vec3 l_Bitangent = glm::cross(it_Face.Normal, it_Face.Tangent) * it_Face.Handedness;
            for (std::uint32_t it_Corner = 0; it_Corner < 4; ++it_Corner)
            {
                const glm::vec2 l_UV(static_cast<float>(it_Corner & 1), static_cast<float>(it_Corner >> 1));
                l_Mesh.Positions.push_back(it_Face.Normal * 0.5f + it_Face.Tangent * (l_UV.x - 0.5f) + l_Bitangent * (l_UV.y - 0.5f));
                l_Mesh.Normals.push_back(it_Face.Normal);
                l_Mesh.Tangents.push_back(glm::vec4(it_Face.Tangent, it_Face.Handedness));
                l_Mesh.TexCoords0.push_back(l_UV);
            }

            for (const std::uint32_t it_Corner : { 0u, 1u, 2u, 2u, 1u, 3u })
            {
                l_Mesh.Indices.push_back(l_Base + it_Corner);
            }
        }

        l_Mesh.Submeshes = { { 0, 24, 0, {} }, { 24, 12, 1, {} } };

        return l_Mesh;
    }

    // A rippled square of more vertices than 16-bit indices can name, with two UV sets and colours
    Trinity::MeshData MakeGridMesh()
    {
        Trinity::MeshData l_Mesh;
        const float l_Last = static_cast<float>(c_GridSize - 1);
        for (std::uint32_t it_Z = 0; it_Z < c_GridSize; ++it_Z)
        {
            for (std::uint32_t it_X = 0; it_X < c_GridSize; ++it_X)
            {
                const glm::vec2 l_Fraction(static_cast<float>(it_X) / l_Last, static_cast<float>(it_Z) / l_Last);
                const float l_Height = 0.1f * std::sin(l_Fraction.x * 12.0f) * std::cos(l_Fraction.y * 9.0f);
                const float l_SlopeX = 0.1f * 12.0f * std::cos(l_Fraction.x * 12.0f) * std::cos(l_Fraction.y * 9.0f) / 10.0f;
                const float l_SlopeZ = -0.1f * 9.0f * std::sin(l_Fraction.x * 12.0f) * std::sin(l_Fraction.y * 9.0f) / 10.0f;

                l_Mesh.Positions.push_back({ l_Fraction.x * 10.0f - 5.0f, l_Height, l_Fraction.y * 10.0f - 5.0f });
                l_Mesh.Normals.push_back(glm::normalize(glm::vec3(-l_SlopeX, 1.0f, -l_SlopeZ)));
                l_Mesh.TexCoords0.push_back(l_Fraction);
                l_Mesh.TexCoords1.push_back({ l_Fraction.x * 2.0f, 1.0f - l_Fraction.y });
                l_Mesh.Colors.push_back({ l_Fraction.x, l_Fraction.y, 0.5f, 1.0f });
            }
        }

        for (std::uint32_t it_Z = 0; it_Z + 1 < c_GridSize; ++it_Z)
        {
            for (std::uint32_t it_X = 0; it_X + 1 < c_GridSize; ++it_X)
            {
                const std::uint32_t l_Corner = it_Z * c_GridSize + it_X;
                for (const std::uint32_t it_Offset : { 0u, c_GridSize, 1u, 1u, c_GridSize, c_GridSize + 1 })
                {
                    l_Mesh.Indices.push_back(l_Corner + it_Offset);
                }
            }
        }

        return l_Mesh;
    }

    // Positions alone
    Trinity::MeshData MakeTriangleMesh()
    {
        Trinity::MeshData l_Mesh;
        l_Mesh.Positions = { { -1.0f, -1.0f, 0.0f }, { 1.0f, -1.0f, 0.0f }, { 0.0f, 1.0f, 2.0f } };
        l_Mesh.Indices = { 0, 1, 2 };

        return l_Mesh;
    }

    template<typename T>
    T LoadBytes(std::span<const std::byte> data, std::uint64_t offset)
    {
        T l_Value{};
        std::memcpy(&l_Value, data.data() + offset, sizeof(T));

        return l_Value;
    }

    // The first difference between a mesh and a GPU buffer in its cooked layout, or nothing
    std::string CompareMesh(const Trinity::MeshData& mesh, const Trinity::MeshLayout& layout, std::span<const std::byte> data)
    {
        if (data.size() < layout.Size || layout.VertexCount != mesh.Positions.size() || layout.IndexCount != mesh.Indices.size())
        {
            return std::format("{} bytes for {} vertices and {} indices, but the mesh has {} and {} in {} bytes", data.size(), layout.VertexCount, layout.IndexCount, mesh.Positions.size(), mesh.Indices.size(), layout.Size);
        }

        for (std::size_t it_Vertex = 0; it_Vertex < mesh.Positions.size(); ++it_Vertex)
        {
            if (LoadBytes<glm::vec3>(data, layout.Positions + it_Vertex * 12) != mesh.Positions[it_Vertex])
            {
                return std::format("position {} differs", it_Vertex);
            }

            if (layout.NormalTangents != Trinity::MeshLayout::c_Absent)
            {
                const std::array<std::int16_t, 4> l_Packed = LoadBytes<std::array<std::int16_t, 4>>(data, layout.NormalTangents + it_Vertex * 8);
                const glm::vec3 l_Normal = Trinity::DecodeOctahedral({ l_Packed[0], l_Packed[1] });
                const glm::vec3 l_Tangent = Trinity::DecodeOctahedral({ l_Packed[2], l_Packed[3] });
                const float l_Handedness = (static_cast<std::uint16_t>(l_Packed[3]) & 1u) != 0 ? -1.0f : 1.0f;
                const glm::vec3 l_SourceNormal = glm::normalize(mesh.Normals[it_Vertex]);
                const bool l_TangentMatches = mesh.Tangents.empty() ? std::abs(glm::dot(l_Tangent, l_Normal)) < 1.0f - c_MeshDirectionDot + 1e-3f : glm::dot(l_Tangent, glm::normalize(glm::vec3(mesh.Tangents[it_Vertex]))) >= c_MeshDirectionDot && l_Handedness == (mesh.Tangents[it_Vertex].w < 0.0f ? -1.0f : 1.0f);
                if (glm::dot(l_Normal, l_SourceNormal) < c_MeshDirectionDot || !l_TangentMatches)
                {
                    return std::format("the normal or tangent of vertex {} differs", it_Vertex);
                }
            }

            if ((layout.TexCoords0 != Trinity::MeshLayout::c_Absent && LoadBytes<glm::vec2>(data, layout.TexCoords0 + it_Vertex * 8) != mesh.TexCoords0[it_Vertex]) || (layout.TexCoords1 != Trinity::MeshLayout::c_Absent && LoadBytes<glm::vec2>(data, layout.TexCoords1 + it_Vertex * 8) != mesh.TexCoords1[it_Vertex]))
            {
                return std::format("a UV of vertex {} differs", it_Vertex);
            }

            if (layout.Colors != Trinity::MeshLayout::c_Absent)
            {
                const std::array<std::uint16_t, 4> l_Packed = LoadBytes<std::array<std::uint16_t, 4>>(data, layout.Colors + it_Vertex * 8);
                for (glm::length_t it_Channel = 0; it_Channel < 4; ++it_Channel)
                {
                    if (std::abs(static_cast<float>(l_Packed[static_cast<std::size_t>(it_Channel)]) / 65535.0f - mesh.Colors[it_Vertex][it_Channel]) > 1.0f / 65535.0f)
                    {
                        return std::format("the colour of vertex {} differs", it_Vertex);
                    }
                }
            }
        }

        for (std::size_t it_Index = 0; it_Index < mesh.Indices.size(); ++it_Index)
        {
            const std::uint32_t l_Index = layout.IndexFormat == Trinity::RHI::IndexFormat::UInt16 ? LoadBytes<std::uint16_t>(data, layout.Indices + it_Index * 2) : LoadBytes<std::uint32_t>(data, layout.Indices + it_Index * 4);
            if (l_Index != mesh.Indices[it_Index])
            {
                return std::format("index {} is {} where {} was cooked", it_Index, l_Index, mesh.Indices[it_Index]);
            }
        }

        return {};
    }

    Trinity::MeshBounds GetPositionBounds(const Trinity::MeshData& mesh, std::span<const std::uint32_t> indices)
    {
        Trinity::MeshBounds l_Bounds{ glm::vec3(std::numeric_limits<float>::max()), glm::vec3(std::numeric_limits<float>::lowest()) };
        for (const std::uint32_t it_Index : indices)
        {
            l_Bounds.Min = glm::min(l_Bounds.Min, mesh.Positions[it_Index]);
            l_Bounds.Max = glm::max(l_Bounds.Max, mesh.Positions[it_Index]);
        }

        return l_Bounds;
    }

    // The left eye gets a red triangle pointing up on its left, the right eye a cyan one pointing down
    // on its right, in clip space with Y up. Each probe, a centroid, is inside with Y up or down
    struct HeadsetMarker
    {
        std::array<glm::vec4, 3> Positions{};
        glm::vec4 Color{};
        glm::vec2 Probe{};
        std::array<std::uint8_t, 3> Expected{};
    };

    constexpr std::array<HeadsetMarker, Trinity::Renderer::c_HeadsetEyes> c_HeadsetMarkers
    { {
        { { glm::vec4(-0.75f, -0.5f, 0.5f, 1.0f), glm::vec4(-0.25f, -0.5f, 0.5f, 1.0f), glm::vec4(-0.5f, 0.5f, 0.5f, 1.0f) }, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), glm::vec2(-0.5f, -1.0f / 6.0f), { 255, 0, 0 } },
        { { glm::vec4(0.25f, 0.5f, 0.5f, 1.0f), glm::vec4(0.75f, 0.5f, 0.5f, 1.0f), glm::vec4(0.5f, -0.5f, 0.5f, 1.0f) }, glm::vec4(0.0f, 1.0f, 1.0f, 1.0f), glm::vec2(0.5f, 1.0f / 6.0f), { 0, 255, 255 } }
    } };

    // The room's near plane, in metres, nearer than its nearest object
    constexpr float c_XRNear = 0.05f;
    // The room, in the headset's space, which starts at the head: lines a metre apart on a floor 1.6 m
    // below, a one-metre cube standing on it, a small sphere near the eyes, and a tall block far off
    constexpr float c_XRFloor = -1.6f;
    constexpr std::int32_t c_XRGridLines = 11;
    constexpr glm::vec3 c_XRCube{ 0.0f, c_XRFloor + 0.5f, -2.5f };
    constexpr glm::vec3 c_XRNearSphere{ 0.12f, -0.08f, -0.4f };
    constexpr float c_XRNearSphereSize = 0.1f;
    constexpr glm::vec3 c_XRFarBlock{ -6.0f, c_XRFloor + 5.0f, -40.0f };
    constexpr glm::vec3 c_XRFarBlockSize{ 2.0f, 10.0f, 2.0f };
    // A drawn room shows at least this many colours in each eye
    constexpr std::size_t c_XRRoomColours = 8;

    // The checks wait this long for a focused session, a capture, or a session made again
    constexpr float c_XRTimeoutSeconds = 30.0f;
    // And start no sooner, once start-up's one-off work, such as the first file scans, is done
    constexpr float c_XRStartSeconds = 3.0f;
    // The allocators' own records grow over the first few, so the counts are taken after them
    constexpr std::uint32_t c_XRWarmUpRestarts = 5;
    constexpr std::uint32_t c_XRRestartCount = 10;
    // Frames a session stays focused before it is counted or ended, so its releases are through
    constexpr std::uint64_t c_XRSettleFrames = Trinity::RHI::c_FramesInFlight + 4;
    // And seconds in that state, so a runtime's own threads and pipes for each session have settled
    // too. The simulated headset's menu and sleep each last as long
    constexpr float c_XRSettleSeconds = 1.0f;

    // What XR found as the Sandbox started, once --xr asks for it
    void ReportXR()
    {
        const Trinity::XRInfo& l_XR = Trinity::Application::Get().GetXRInfo();
        if (l_XR.Mode == Trinity::XRMode::Off)
        {
            return;
        }

        if (!l_XR.Available)
        {
            TR_INFO("XR report: {}, not in use: {}", Trinity::ToString(l_XR.Mode), l_XR.Reason);

            return;
        }

        TR_INFO("XR report: {}, {} through {} {}{}", Trinity::ToString(l_XR.Mode), l_XR.System, l_XR.Runtime, l_XR.RuntimeVersion, l_XR.Simulated ? ", simulated" : "");
        if (!l_XR.Simulated)
        {
            TR_INFO("XR report: OpenXR {}, {}, vendor 0x{:x}", l_XR.APIVersion, l_XR.Binding, l_XR.VendorID);
        }

        for (std::size_t it_Index = 0; it_Index < l_XR.Views.size(); ++it_Index)
        {
            const Trinity::XRView& l_View = l_XR.Views[it_Index];
            TR_INFO("XR report: view {} {}x{}, at most {}x{}, {} of up to {} sample(s)", it_Index, l_View.Width, l_View.Height, l_View.MaxWidth, l_View.MaxHeight, l_View.Samples, l_View.MaxSamples);
        }

        std::string l_Modes;
        for (const std::string& it_Mode : l_XR.BlendModes)
        {
            l_Modes += std::format("{}{}", l_Modes.empty() ? "" : ", ", it_Mode);
        }

        TR_INFO("XR report: blend {}, orientation {}, position {}", l_Modes, l_XR.OrientationTracking ? "tracked" : "not tracked", l_XR.PositionTracking ? "tracked" : "not tracked");
        TR_INFO("XR report: session images {}, blend mode {}", Trinity::RHI::ToString(l_XR.Format), l_XR.BlendMode);
    }
}

SandboxLayer::SandboxLayer() : Layer("Sandbox")
{

}

void SandboxLayer::OnAttach()
{
    TR_INFO("Sandbox attached. Escape closes, M: memory, C: console variables, V: vsync");
    TR_INFO("Reporting fps every {} s (sandbox.report_interval)", s_ReportInterval.Get());
    ReportXR();

    if (s_ListConsoleVariables.Get())
    {
        Trinity::ConsoleVariables::LogAll();
    }

    CreateTestAssets();
    CreateHeadsetMarkers();
    CreateHeadsetRoom();

    Trinity::Memory::LogUsage();
}

void SandboxLayer::OnDetach()
{
    EndGameUI();
    DestroyTestAssets();
    Trinity::Application::Get().GetDevice().DestroyPipeline(m_MarkerPipeline);
    m_XRRoom.reset();
    m_XRRoomMeshes = {};
}

void SandboxLayer::OnUpdate(Trinity::Timestep timestep)
{
    TR_PROFILE_FUNCTION();

    if (!m_RHITested)
    {
        m_RHITested = true;
        TestCompute();
        TestLayeredTextures();
        TestRasterState();
        TestMultisampling();
        TestTimestamps();
        TestFrameGraph();
        TestToneMapping();
        TestMeshRendererScene();
    }

    CheckRendererGraph();
    CheckGpuTimes();
    if (!UpdateXR(timestep))
    {
        UpdateMeshes();
        UpdateSprites();
        UpdateGameUI();
        UpdateResizes();
    }

    // The eyes are cleared with it too, so it holds still until they are read back the same every run
    if (m_XRPhase != XRPhase::Waiting && m_XRPhase != XRPhase::Capturing)
    {
        m_ClearHue = std::fmod(m_ClearHue + timestep.GetSeconds() / c_ClearCycleSeconds, 1.0f);
    }

    Trinity::Application::Get().GetRenderer().SetClearColor(HueToColor(m_ClearHue));

    m_SecondsSinceReport += timestep;
    ++m_FramesSinceReport;

    if (m_SecondsSinceReport >= s_ReportInterval.Get())
    {
        const Trinity::FrameAllocator& l_FrameAllocator = Trinity::Application::Get().GetFrameAllocator();
        TR_TRACE("{:.1f} fps, frame memory {} of {} (peak {})", static_cast<float>(m_FramesSinceReport) / m_SecondsSinceReport, Trinity::Memory::FormatBytes(l_FrameAllocator.GetUsed()), Trinity::Memory::FormatBytes(l_FrameAllocator.GetCapacity()), Trinity::Memory::FormatBytes(l_FrameAllocator.GetPeakUsed()));
        m_SecondsSinceReport = 0.0f;
        m_FramesSinceReport = 0;
    }
}

void SandboxLayer::OnEvent(Trinity::Event& event)
{
    if (event.GetEventType() != Trinity::EventType::MouseMoved)
    {
        TR_TRACE("{}", event);
    }

    Trinity::EventDispatcher l_Dispatcher(event);
    l_Dispatcher.Dispatch<Trinity::KeyPressedEvent>(TR_BIND_EVENT_FN(OnKeyPressed));
}

// The probe's view drew its document the frame before, so it is copied out before it draws again
void SandboxLayer::OnPrepareRender(Trinity::RHI::CommandList& commands)
{
    SubmitHeadsetRoom();
    if (m_UIPhase != UIPhase::Copying)
    {
        return;
    }

    const Trinity::RHI::TextureHandle l_Display = Trinity::Application::Get().GetRenderer().GetDisplayTarget(m_UIView);
    commands.TextureBarrier(l_Display, Trinity::RHI::ResourceState::ShaderResource, Trinity::RHI::ResourceState::CopySource);
    commands.CopyTextureToBuffer(l_Display, 0, 0, m_UIReadback, 0);
    commands.TextureBarrier(l_Display, Trinity::RHI::ResourceState::CopySource, Trinity::RHI::ResourceState::ShaderResource);
    m_UIPhase = UIPhase::Reading;
}

void SandboxLayer::OnRender(Trinity::RHI::CommandList& commands)
{
    // Renderer memory is watched from the first frame after the readback
    if (m_SpritePhase != SpritePhase::Idle)
    {
        Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();
        Trinity::Renderer2D& l_Renderer2D = l_Renderer.GetRenderer2D();
        static_cast<void>(l_Renderer2D.DrawScene(commands, *m_SpriteScene, l_Renderer.GetSceneFormat(), l_Renderer.GetSceneWidth(), l_Renderer.GetSceneHeight()));
        if (m_SpritePhase == SpritePhase::Running && !m_SpriteReported)
        {
            const Trinity::Renderer2D::Statistics& l_Statistics = l_Renderer2D.GetStatistics();
            const bool l_Drawn = l_Statistics.Sprites == c_SpriteCount && (l_Statistics.DrawCalls == 1 || Trinity::Application::Get().GetDevice().GetInfo().API == Trinity::GraphicsAPI::None);
            m_SpriteBadFrames += l_Drawn ? 0 : 1;

            ++m_SpriteFrames;
            m_SpriteBytesLast = Trinity::Memory::GetStats(Trinity::MemoryTag::Renderer).CurrentBytes;
            if (m_SpriteFrames == c_SpriteCheckFrame)
            {
                m_SpriteBytesAtCheck = m_SpriteBytesLast;
            }

            if (m_SpriteFrames == c_SpriteReportFrame)
            {
                ReportSprites();
            }
        }
    }
}

// Every frame adds a pass the graph culls, and when wanted the mesh and sprite readbacks
void SandboxLayer::OnBuildFrameGraph(Trinity::FrameGraph& graph, Trinity::FrameGraphTexture sceneColor)
{
    Trinity::RHI::TextureDescription l_UnusedDescription;
    l_UnusedDescription.Width = 64;
    l_UnusedDescription.Height = 64;

    const Trinity::FrameGraphTexture l_Unused = graph.CreateTexture(c_UnusedPassName, l_UnusedDescription);
    graph.AddPass(c_UnusedPassName, Trinity::FrameGraphPassType::Raster, [l_Unused, sceneColor](Trinity::FrameGraphPassBuilder& builder)
    {
        builder.AddColorAttachment({ l_Unused });
        if (sceneColor)
        {
            builder.Read(sceneColor, Trinity::RHI::ResourceState::ShaderResource);
        }
    }, []([[maybe_unused]] const Trinity::FrameGraphContext& context)
    {

    });

    if (m_MeshPhase == MeshPhase::Reading && !m_MeshReadbackAdded)
    {
        AddMeshReadbacks(graph);
    }

    if (m_SpritePhase == SpritePhase::Reading && !m_SpriteReadbackAdded)
    {
        AddSpriteReadback(graph);
    }
}

void SandboxLayer::OnRenderHeadset(Trinity::RHI::CommandList& commands, std::uint32_t eye, [[maybe_unused]] std::uint32_t width, [[maybe_unused]] std::uint32_t height)
{
    if (!m_MarkerPipeline || eye >= c_HeadsetMarkers.size())
    {
        return;
    }

    const RasterPushData l_Push{ c_HeadsetMarkers[eye].Positions, c_HeadsetMarkers[eye].Color };
    commands.SetPipeline(m_MarkerPipeline);
    commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    commands.Draw(3, 1, 0, 0);
}

bool SandboxLayer::OnKeyPressed(Trinity::KeyPressedEvent& event)
{
    if (event.GetKeyCode() == Trinity::KeyCode::TR_ESCAPE)
    {
        Trinity::Application::Get().Close();

        return true;
    }

    if (event.GetKeyCode() == Trinity::KeyCode::TR_M)
    {
        Trinity::Memory::LogUsage();

        return true;
    }

    if (event.GetKeyCode() == Trinity::KeyCode::TR_C)
    {
        Trinity::ConsoleVariables::LogAll();

        return true;
    }

    if (event.GetKeyCode() == Trinity::KeyCode::TR_V)
    {
        Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();
        l_Renderer.SetVSync(!l_Renderer.IsVSync());

        return true;
    }

    return false;
}

// Three dispatches and a draw in one frame, outside the renderer's, read back byte for byte
void SandboxLayer::TestCompute()
{
    TR_PROFILE_FUNCTION();

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA8Unorm;
    constexpr std::uint64_t c_BufferSize = std::uint64_t{ c_ComputeWordCount } * 2 * 4;

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const auto a_ReadShader = [l_Extension](std::string_view name) { return Trinity::FileSystem::ReadFile(std::format("/engine/shaders/{}.{}", name, l_Extension)); };
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_FillBufferShader = a_ReadShader("ComputeTest.FillBuffer");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_ReverseBufferShader = a_ReadShader("ComputeTest.ReverseBuffer");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_FillTextureShader = a_ReadShader("ComputeTest.FillTexture");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_CopyVertexShader = a_ReadShader("SceneCopy.VertexMain");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_CopyPixelShader = a_ReadShader("SceneCopy.PixelMain");
    if (!l_FillBufferShader || !l_ReverseBufferShader || !l_FillTextureShader || !l_CopyVertexShader || !l_CopyPixelShader)
    {
        TR_ERROR("Compute: could not read the ComputeTest and SceneCopy {} shaders", l_Extension);

        return;
    }

    Trinity::RHI::ComputePipelineDescription l_ComputeDescription;
    l_ComputeDescription.ComputeShader = { *l_FillBufferShader, "FillBuffer" };
    l_ComputeDescription.DebugName = "Sandbox fill buffer";
    const Trinity::RHI::PipelineHandle l_FillBuffer = l_Device.CreateComputePipeline(l_ComputeDescription);

    l_ComputeDescription.ComputeShader = { *l_ReverseBufferShader, "ReverseBuffer" };
    l_ComputeDescription.DebugName = "Sandbox reverse buffer";
    const Trinity::RHI::PipelineHandle l_ReverseBuffer = l_Device.CreateComputePipeline(l_ComputeDescription);

    l_ComputeDescription.ComputeShader = { *l_FillTextureShader, "FillTexture" };
    l_ComputeDescription.DebugName = "Sandbox fill texture";
    const Trinity::RHI::PipelineHandle l_FillTexture = l_Device.CreateComputePipeline(l_ComputeDescription);

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ c_Format };
    Trinity::RHI::GraphicsPipelineDescription l_CopyDescription;
    l_CopyDescription.VertexShader = { *l_CopyVertexShader, "VertexMain" };
    l_CopyDescription.PixelShader = { *l_CopyPixelShader, "PixelMain" };
    l_CopyDescription.ColorFormats = l_ColorFormats;
    l_CopyDescription.Cull = Trinity::RHI::CullMode::None;
    l_CopyDescription.DebugName = "Sandbox compute copy";
    const Trinity::RHI::PipelineHandle l_Copy = l_Device.CreateGraphicsPipeline(l_CopyDescription);

    Trinity::RHI::BufferDescription l_BufferDescription;
    l_BufferDescription.Size = c_BufferSize;
    l_BufferDescription.Usage = Trinity::RHI::BufferUsage::UnorderedAccess | Trinity::RHI::BufferUsage::CopySource;
    l_BufferDescription.DebugName = "Sandbox storage buffer";
    const Trinity::RHI::BufferHandle l_Buffer = l_Device.CreateBuffer(l_BufferDescription);

    Trinity::RHI::TextureDescription l_TextureDescription;
    l_TextureDescription.Width = c_ComputeTextureSize;
    l_TextureDescription.Height = c_ComputeTextureSize;
    l_TextureDescription.TextureFormat = c_Format;
    l_TextureDescription.Usage = Trinity::RHI::TextureUsage::UnorderedAccess | Trinity::RHI::TextureUsage::ShaderResource | Trinity::RHI::TextureUsage::CopySource;
    l_TextureDescription.DebugName = "Sandbox storage texture";
    const Trinity::RHI::TextureHandle l_Texture = l_Device.CreateTexture(l_TextureDescription);

    Trinity::RHI::TextureDescription l_TargetDescription = l_TextureDescription;
    l_TargetDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::CopySource;
    l_TargetDescription.DebugName = "Sandbox compute copy target";
    const Trinity::RHI::TextureHandle l_Target = l_Device.CreateTexture(l_TargetDescription);

    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_Format, c_ComputeTextureSize);

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = c_BufferSize;
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox storage buffer readback";
    const Trinity::RHI::BufferHandle l_BufferReadback = l_Device.CreateBuffer(l_ReadbackDescription);

    l_ReadbackDescription.Size = l_RowPitch * c_ComputeTextureSize;
    l_ReadbackDescription.DebugName = "Sandbox storage texture readback";
    const Trinity::RHI::BufferHandle l_TextureReadback = l_Device.CreateBuffer(l_ReadbackDescription);

    l_ReadbackDescription.DebugName = "Sandbox compute copy readback";
    const Trinity::RHI::BufferHandle l_TargetReadback = l_Device.CreateBuffer(l_ReadbackDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_TargetReadback);
        l_Device.DestroyBuffer(l_TextureReadback);
        l_Device.DestroyBuffer(l_BufferReadback);
        l_Device.DestroyTexture(l_Target);
        l_Device.DestroyTexture(l_Texture);
        l_Device.DestroyBuffer(l_Buffer);
        l_Device.DestroyPipeline(l_Copy);
        l_Device.DestroyPipeline(l_FillTexture);
        l_Device.DestroyPipeline(l_ReverseBuffer);
        l_Device.DestroyPipeline(l_FillBuffer);
    };

    if (!l_FillBuffer || !l_ReverseBuffer || !l_FillTexture || !l_Copy || !l_Buffer || !l_Texture || !l_Target || !l_BufferReadback || !l_TextureReadback || !l_TargetReadback)
    {
        TR_ERROR("Compute: could not create the pipelines, buffer, texture or readbacks");
        a_Destroy();

        return;
    }

    ComputePushData l_Push;
    l_Push.Buffer = { l_Device.GetUnorderedAccessIndex(l_Buffer), 0 };
    l_Push.Texture = { l_Device.GetUnorderedAccessIndex(l_Texture), 0 };
    l_Push.Count = c_ComputeWordCount;
    l_Push.Size = c_ComputeTextureSize;

    Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
    l_Commands.BufferBarrier(l_Buffer, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::UnorderedAccess);
    l_Commands.TextureBarrier(l_Texture, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::UnorderedAccess);

    l_Commands.SetPipeline(l_FillBuffer);
    l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    l_Commands.Dispatch(c_ComputeWordCount / c_ComputeBufferGroupSize, 1, 1);

    l_Commands.BufferBarrier(l_Buffer, Trinity::RHI::ResourceState::UnorderedAccess, Trinity::RHI::ResourceState::UnorderedAccess);
    l_Commands.SetPipeline(l_ReverseBuffer);
    l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    l_Commands.Dispatch(c_ComputeWordCount / c_ComputeBufferGroupSize, 1, 1);

    l_Commands.SetPipeline(l_FillTexture);
    l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    l_Commands.Dispatch(c_ComputeTextureSize / c_ComputeTextureGroupSize, c_ComputeTextureSize / c_ComputeTextureGroupSize, 1);

    l_Commands.BufferBarrier(l_Buffer, Trinity::RHI::ResourceState::UnorderedAccess, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyBuffer(l_Buffer, 0, l_BufferReadback, 0, c_BufferSize);

    l_Commands.TextureBarrier(l_Texture, Trinity::RHI::ResourceState::UnorderedAccess, Trinity::RHI::ResourceState::ShaderResource);
    l_Commands.TextureBarrier(l_Target, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::RenderTarget);

    const std::array<Trinity::RHI::ColorAttachment, 1> l_Attachments{ Trinity::RHI::ColorAttachment{ l_Target, Trinity::RHI::LoadOp::DontCare, Trinity::RHI::StoreOp::Store } };
    Trinity::RHI::RenderingDescription l_Rendering;
    l_Rendering.ColorAttachments = l_Attachments;
    l_Rendering.RenderArea = { 0, 0, c_ComputeTextureSize, c_ComputeTextureSize };
    l_Commands.BeginRendering(l_Rendering);
    l_Commands.SetPipeline(l_Copy);
    l_Commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(c_ComputeTextureSize), static_cast<float>(c_ComputeTextureSize), 0.0f, 1.0f });
    l_Commands.SetScissor({ 0, 0, c_ComputeTextureSize, c_ComputeTextureSize });
    const std::array<std::uint32_t, 2> l_CopyPush{ l_Device.GetShaderResourceIndex(l_Texture), 0 };
    l_Commands.PushConstants(std::as_bytes(std::span(l_CopyPush)));
    l_Commands.Draw(3, 1, 0, 0);
    l_Commands.EndRendering();

    l_Commands.TextureBarrier(l_Texture, Trinity::RHI::ResourceState::ShaderResource, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyTextureToBuffer(l_Texture, 0, 0, l_TextureReadback, 0);
    l_Commands.TextureBarrier(l_Target, Trinity::RHI::ResourceState::RenderTarget, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyTextureToBuffer(l_Target, 0, 0, l_TargetReadback, 0);
    l_Device.EndFrame();
    l_Device.WaitIdle();

    // The null device runs nothing, so only a GPU's readbacks have contents to check
    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Compute: None recorded 3 dispatches and a draw reading the storage texture");
        a_Destroy();

        return;
    }

    const std::vector<std::uint32_t> l_Words = MakeComputeWords();
    const std::span<const std::byte> l_BufferData = l_Device.GetMappedData(l_BufferReadback);
    const std::span<const std::byte> l_TextureData = l_Device.GetMappedData(l_TextureReadback);
    const std::span<const std::byte> l_TargetData = l_Device.GetMappedData(l_TargetReadback);

    ReadbackHash l_Hash("Compute");
    l_Hash.Add(l_BufferData);
    l_Hash.AddRows(l_TextureData, l_RowPitch, std::uint64_t{ c_ComputeTextureSize } * 4, c_ComputeTextureSize);
    l_Hash.AddRows(l_TargetData, l_RowPitch, std::uint64_t{ c_ComputeTextureSize } * 4, c_ComputeTextureSize);

    std::string l_Wrong;
    const auto a_Mismatch = [&l_Wrong](std::string message) { l_Wrong += std::format("{}{}", l_Wrong.empty() ? "" : "; ", message); };
    if (const std::optional<std::size_t> l_Word = FindWrongWord(l_BufferData, l_Words))
    {
        a_Mismatch(std::format("the storage buffer differs at word {}, which {} wrote", *l_Word, *l_Word < c_ComputeWordCount ? "FillBuffer" : "ReverseBuffer"));
    }

    if (const std::optional<std::array<std::uint32_t, 2>> l_Texel = FindWrongTexel(l_TextureData, l_RowPitch))
    {
        a_Mismatch(std::format("the storage texture differs at ({}, {})", (*l_Texel)[0], (*l_Texel)[1]));
    }

    if (const std::optional<std::array<std::uint32_t, 2>> l_Texel = FindWrongTexel(l_TargetData, l_RowPitch))
    {
        a_Mismatch(std::format("the draw reading the storage texture differs at ({}, {})", (*l_Texel)[0], (*l_Texel)[1]));
    }

    a_Destroy();

    if (!l_Wrong.empty())
    {
        TR_ERROR("Compute: the readback differs: {}", l_Wrong);

        return;
    }

    TR_INFO("Compute: {} filled a {} buffer and a {}x{} texture, all {} bytes as expected", Trinity::ToString(l_Info.API), Trinity::Memory::FormatBytes(c_BufferSize), c_ComputeTextureSize, c_ComputeTextureSize, c_BufferSize + 2 * std::uint64_t{ c_ComputeTextureSize } * c_ComputeTextureSize * 4);
}

// Clears every mip of every face and layer to its own colour, and reads each back two ways
void SandboxLayer::TestLayeredTextures()
{
    TR_PROFILE_FUNCTION();

    struct Layered
    {
        bool Cube = false;
        Trinity::RHI::TextureHandle Texture;
        std::uint32_t Width = 0;
        std::uint32_t Height = 0;
        std::uint32_t Layers = 0;
    };

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA8Unorm;
    constexpr std::uint32_t c_WordCount = (Trinity::RHI::c_CubeFaceCount + c_LayeredArrayLayers) * c_LayeredMipLevels;

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_ReadLayersShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/LayeredTest.ReadLayers.{}", l_Extension));
    if (!l_ReadLayersShader)
    {
        TR_ERROR("Layers: the LayeredTest {} shader could not be read from /engine/shaders", l_Extension);

        return;
    }

    Trinity::RHI::ComputePipelineDescription l_PipelineDescription;
    l_PipelineDescription.ComputeShader = { *l_ReadLayersShader, "ReadLayers" };
    l_PipelineDescription.DebugName = "Sandbox read layers";
    const Trinity::RHI::PipelineHandle l_ReadLayers = l_Device.CreateComputePipeline(l_PipelineDescription);

    Trinity::RHI::SamplerDescription l_SamplerDescription;
    l_SamplerDescription.MinFilter = Trinity::RHI::Filter::Nearest;
    l_SamplerDescription.MagFilter = Trinity::RHI::Filter::Nearest;
    l_SamplerDescription.MipFilter = Trinity::RHI::Filter::Nearest;
    l_SamplerDescription.AddressU = Trinity::RHI::AddressMode::ClampToEdge;
    l_SamplerDescription.AddressV = Trinity::RHI::AddressMode::ClampToEdge;
    l_SamplerDescription.AddressW = Trinity::RHI::AddressMode::ClampToEdge;
    l_SamplerDescription.DebugName = "Sandbox layers sampler";
    const Trinity::RHI::SamplerHandle l_Sampler = l_Device.CreateSampler(l_SamplerDescription);

    // Clear colours change from layer to layer, so no single optimized clear value fits
    Trinity::RHI::TextureDescription l_TextureDescription;
    l_TextureDescription.MipLevels = c_LayeredMipLevels;
    l_TextureDescription.TextureFormat = c_Format;
    l_TextureDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::ShaderResource | Trinity::RHI::TextureUsage::CopySource;
    l_TextureDescription.OptimizedClear = false;

    l_TextureDescription.Width = c_LayeredCubeSize;
    l_TextureDescription.Height = c_LayeredCubeSize;
    l_TextureDescription.ArrayLayers = Trinity::RHI::c_CubeFaceCount;
    l_TextureDescription.Dimension = Trinity::RHI::TextureDimension::TextureCube;
    l_TextureDescription.DebugName = "Sandbox cube";
    const Layered l_Cube{ true, l_Device.CreateTexture(l_TextureDescription), c_LayeredCubeSize, c_LayeredCubeSize, Trinity::RHI::c_CubeFaceCount };

    l_TextureDescription.Width = c_LayeredArrayWidth;
    l_TextureDescription.Height = c_LayeredArrayHeight;
    l_TextureDescription.ArrayLayers = c_LayeredArrayLayers;
    l_TextureDescription.Dimension = Trinity::RHI::TextureDimension::Texture2DArray;
    l_TextureDescription.DebugName = "Sandbox array";
    const Layered l_Array{ false, l_Device.CreateTexture(l_TextureDescription), c_LayeredArrayWidth, c_LayeredArrayHeight, c_LayeredArrayLayers };

    // Every mip of every layer gets a slot of the same size, the largest's rounded up to alignment
    const std::uint64_t l_LargestMip = std::max(Trinity::RHI::GetTextureCopySize(c_Format, c_LayeredCubeSize, c_LayeredCubeSize), Trinity::RHI::GetTextureCopySize(c_Format, c_LayeredArrayWidth, c_LayeredArrayHeight));
    const std::uint64_t l_SlotSize = (l_LargestMip + Trinity::RHI::c_TextureCopyOffsetAlignment - 1) / Trinity::RHI::c_TextureCopyOffsetAlignment * Trinity::RHI::c_TextureCopyOffsetAlignment;

    Trinity::RHI::BufferDescription l_BufferDescription;
    l_BufferDescription.Size = l_SlotSize * c_WordCount;
    l_BufferDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_BufferDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_BufferDescription.DebugName = "Sandbox layers readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_BufferDescription);

    l_BufferDescription.Size = std::uint64_t{ c_WordCount } * 4;
    l_BufferDescription.Usage = Trinity::RHI::BufferUsage::UnorderedAccess | Trinity::RHI::BufferUsage::CopySource;
    l_BufferDescription.Memory = Trinity::RHI::MemoryType::GPU;
    l_BufferDescription.DebugName = "Sandbox layers words";
    const Trinity::RHI::BufferHandle l_Words = l_Device.CreateBuffer(l_BufferDescription);

    l_BufferDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_BufferDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_BufferDescription.DebugName = "Sandbox layers words readback";
    const Trinity::RHI::BufferHandle l_WordsReadback = l_Device.CreateBuffer(l_BufferDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_WordsReadback);
        l_Device.DestroyBuffer(l_Words);
        l_Device.DestroyBuffer(l_Readback);
        l_Device.DestroyTexture(l_Array.Texture);
        l_Device.DestroyTexture(l_Cube.Texture);
        l_Device.DestroySampler(l_Sampler);
        l_Device.DestroyPipeline(l_ReadLayers);
    };

    if (!l_ReadLayers || !l_Sampler || !l_Cube.Texture || !l_Array.Texture || !l_Readback || !l_Words || !l_WordsReadback)
    {
        TR_ERROR("Layers: could not create the pipeline, sampler, cube, array or readbacks");
        a_Destroy();

        return;
    }

    const std::array<Layered, 2> l_Textures{ l_Cube, l_Array };

    Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
    std::uint32_t l_Slot = 0;
    for (const Layered& it_Texture : l_Textures)
    {
        for (std::uint32_t it_Layer = 0; it_Layer < it_Texture.Layers; ++it_Layer)
        {
            for (std::uint32_t it_Mip = 0; it_Mip < c_LayeredMipLevels; ++it_Mip)
            {
                const Trinity::RHI::TextureSubresourceRange l_Range{ it_Mip, 1, it_Layer, 1 };
                const std::array<std::uint8_t, 4> l_Color = MakeLayerColor(it_Texture.Cube, it_Layer, it_Mip);

                Trinity::RHI::ColorAttachment l_Attachment{ it_Texture.Texture, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::Store };
                std::ranges::transform(l_Color, l_Attachment.ClearColor.begin(), [](std::uint8_t channel) { return static_cast<float>(channel) / 255.0f; });
                l_Attachment.MipLevel = it_Mip;
                l_Attachment.ArrayLayer = it_Layer;

                Trinity::RHI::RenderingDescription l_Rendering;
                l_Rendering.ColorAttachments = std::span(&l_Attachment, 1);

                l_Commands.TextureBarrier(it_Texture.Texture, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::RenderTarget, l_Range);
                l_Commands.BeginRendering(l_Rendering);
                l_Commands.EndRendering();
                l_Commands.TextureBarrier(it_Texture.Texture, Trinity::RHI::ResourceState::RenderTarget, Trinity::RHI::ResourceState::CopySource, l_Range);
                l_Commands.CopyTextureToBuffer(it_Texture.Texture, it_Mip, it_Layer, l_Readback, l_Slot++ * l_SlotSize);
            }
        }

        l_Commands.TextureBarrier(it_Texture.Texture, Trinity::RHI::ResourceState::CopySource, Trinity::RHI::ResourceState::ShaderResource);
    }

    LayeredPushData l_Push;
    l_Push.Cube = { l_Device.GetShaderResourceIndex(l_Cube.Texture), 0 };
    l_Push.Array = { l_Device.GetShaderResourceIndex(l_Array.Texture), 0 };
    l_Push.Sampler = { l_Device.GetSamplerIndex(l_Sampler), 0 };
    l_Push.Output = { l_Device.GetUnorderedAccessIndex(l_Words), 0 };
    l_Push.MipLevels = c_LayeredMipLevels;
    l_Push.ArrayLayers = c_LayeredArrayLayers;

    l_Commands.BufferBarrier(l_Words, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::UnorderedAccess);
    l_Commands.SetPipeline(l_ReadLayers);
    l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    l_Commands.Dispatch(1, 1, 2);
    l_Commands.BufferBarrier(l_Words, Trinity::RHI::ResourceState::UnorderedAccess, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyBuffer(l_Words, 0, l_WordsReadback, 0, std::uint64_t{ c_WordCount } * 4);
    l_Device.EndFrame();
    l_Device.WaitIdle();

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Layers: None recorded a clear and copy for {} mips of {} faces and {} layers", c_LayeredMipLevels, Trinity::RHI::c_CubeFaceCount, c_LayeredArrayLayers);
        a_Destroy();

        return;
    }

    const std::span<const std::byte> l_Texels = l_Device.GetMappedData(l_Readback);
    const std::span<const std::byte> l_ReadWords = l_Device.GetMappedData(l_WordsReadback);

    ReadbackHash l_Hash("Layers");
    std::string l_Wrong;
    l_Slot = 0;
    for (const Layered& it_Texture : l_Textures)
    {
        for (std::uint32_t it_Layer = 0; it_Layer < it_Texture.Layers; ++it_Layer)
        {
            for (std::uint32_t it_Mip = 0; it_Mip < c_LayeredMipLevels; ++it_Mip)
            {
                const std::array<std::uint8_t, 4> l_Color = MakeLayerColor(it_Texture.Cube, it_Layer, it_Mip);
                const std::uint32_t l_Width = Trinity::RHI::GetMipSize(it_Texture.Width, it_Mip);
                const std::uint32_t l_Height = Trinity::RHI::GetMipSize(it_Texture.Height, it_Mip);
                const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_Format, l_Width);
                const std::uint64_t l_Base = l_Slot * l_SlotSize;
                l_Hash.AddRows(l_Texels, l_RowPitch, std::uint64_t{ l_Width } * 4, l_Height, l_Base);

                bool l_Cleared = l_Texels.size() >= l_Base + l_RowPitch * l_Height;
                for (std::uint32_t it_Y = 0; it_Y < l_Height && l_Cleared; ++it_Y)
                {
                    for (std::uint32_t it_X = 0; it_X < l_Width && l_Cleared; ++it_X)
                    {
                        l_Cleared = std::memcmp(l_Texels.data() + static_cast<std::size_t>(l_Base + it_Y * l_RowPitch + it_X * 4), l_Color.data(), l_Color.size()) == 0;
                    }
                }

                std::uint32_t l_Expected = 0;
                std::memcpy(&l_Expected, l_Color.data(), sizeof(l_Expected));
                const bool l_Read = l_ReadWords.size() >= (std::size_t{ l_Slot } + 1) * 4 && std::memcmp(l_ReadWords.data() + std::size_t{ l_Slot } * 4, &l_Expected, 4) == 0;

                if (!l_Cleared || !l_Read)
                {
                    l_Wrong += std::format("{}{} {} {} mip {}{}", l_Wrong.empty() ? "" : "; ", it_Texture.Cube ? "cube" : "array", it_Texture.Cube ? "face" : "layer", it_Layer, it_Mip, !l_Cleared ? " reads back the wrong texels" : " reads wrong through its shader view");
                }

                ++l_Slot;
            }
        }
    }

    l_Hash.Add(l_ReadWords);
    a_Destroy();

    if (!l_Wrong.empty())
    {
        TR_ERROR("Layers: {}", l_Wrong);

        return;
    }

    TR_INFO("Layers: {} cleared and read back {} mips of {} cube faces and {} array layers", Trinity::ToString(l_Info.API), c_LayeredMipLevels, Trinity::RHI::c_CubeFaceCount, c_LayeredArrayLayers);
}

// Culling, depth bias, depth clamp, then R11G11B10Float and RGBA16Float targets read back exactly
void SandboxLayer::TestRasterState()
{
    TR_PROFILE_FUNCTION();

    enum RasterPipeline : std::uint32_t
    {
        CullBack,
        CullFront,
        CullBackClockwise,
        CullNone,
        DepthPlane,
        Overlay,
        OverlayBiasUp,
        OverlayBiasDown,
        Unclamped,
        Clamped,
        PipelineCount
    };

    struct Probe
    {
        std::string_view Name;
        std::uint32_t Cell = 0;
        std::uint32_t X = 0;
        std::uint32_t Y = 0;
        std::array<std::uint8_t, 3> Expected{};
    };

    constexpr std::array<std::uint8_t, 3> c_Black{ 0, 0, 0 };
    constexpr std::array<std::uint8_t, 3> c_Red{ 255, 0, 0 };
    constexpr std::array<std::uint8_t, 3> c_Green{ 0, 255, 0 };
    constexpr std::array<std::uint8_t, 3> c_Blue{ 0, 0, 255 };
    constexpr std::array<std::uint8_t, 3> c_Yellow{ 255, 255, 0 };

    // The left triangle winds counter-clockwise and the right one clockwise, as seen with Y up
    constexpr std::array<Probe, 18> c_Probes
    { {
        { "back culling keeps the counter-clockwise triangle", 0, 8, 20, c_Red },
        { "back culling drops the clockwise triangle", 0, 24, 20, c_Black },
        { "front culling drops the counter-clockwise triangle", 1, 8, 20, c_Black },
        { "front culling keeps the clockwise triangle", 1, 24, 20, c_Green },
        { "back culling with clockwise front faces drops the counter-clockwise triangle", 2, 8, 20, c_Black },
        { "back culling with clockwise front faces keeps the clockwise triangle", 2, 24, 20, c_Green },
        { "no culling keeps the counter-clockwise triangle", 3, 8, 20, c_Red },
        { "no culling keeps the clockwise triangle", 3, 24, 20, c_Green },
        { "outside both triangles", 3, 16, 2, c_Black },
        { "a coplanar overlay without bias fails a greater test", 4, 16, 16, c_Blue },
        { "a coplanar overlay biased by +16 passes a greater test", 5, 16, 16, c_Green },
        { "a coplanar overlay biased by -16 fails a greater-or-equal test", 6, 16, 16, c_Blue },
        { "a triangle beyond the depth range is clipped without depth clamp", 7, 16, 16, c_Black },
        { "a triangle beyond the depth range is drawn with depth clamp", 8, 16, 16, c_Yellow },
        { "the biased overlay covers its whole cell", 5, 1, 30, c_Green },
        { "the clamped triangle covers its whole cell", 8, 30, 1, c_Yellow },
        { "the first cell's background", 0, 16, 2, c_Black },
        { "the last cell's corner", 8, 31, 31, c_Yellow }
    } };

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA8Unorm;
    constexpr Trinity::RHI::Format c_DepthFormat = Trinity::RHI::Format::D32Float;
    constexpr std::uint32_t c_Width = c_RasterCellSize * c_RasterCellCount;

    // 0.5, 2 and 0.25 as R11G11B10's 6-bit and 5-bit mantissa floats, exponent bias 15, red lowest
    constexpr std::uint32_t c_PackedR11G11B10 = (14u << 6) | ((16u << 6) << 11) | ((13u << 5) << 22);
    constexpr std::array<std::uint16_t, 4> c_HalfRGBA16{ 0x3800, 0x4000, 0x3400, 0x3C00 };
    constexpr std::array<float, 4> c_FloatClear{ 0.5f, 2.0f, 0.25f, 1.0f };

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_VertexShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.VertexMain.{}", l_Extension));
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_PixelShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.PixelMain.{}", l_Extension));
    if (!l_VertexShader || !l_PixelShader)
    {
        TR_ERROR("Raster: the RasterTest {} shaders could not be read from /engine/shaders", l_Extension);

        return;
    }

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ c_Format };
    std::array<Trinity::RHI::GraphicsPipelineDescription, PipelineCount> l_Descriptions{};
    for (Trinity::RHI::GraphicsPipelineDescription& it_Description : l_Descriptions)
    {
        it_Description.VertexShader = { *l_VertexShader, "VertexMain" };
        it_Description.PixelShader = { *l_PixelShader, "PixelMain" };
        it_Description.ColorFormats = l_ColorFormats;
        it_Description.DepthFormat = c_DepthFormat;
        it_Description.Cull = Trinity::RHI::CullMode::None;
        it_Description.DebugName = "Sandbox raster state";
    }

    l_Descriptions[CullBack].Cull = Trinity::RHI::CullMode::Back;
    l_Descriptions[CullFront].Cull = Trinity::RHI::CullMode::Front;
    l_Descriptions[CullBackClockwise].Cull = Trinity::RHI::CullMode::Back;
    l_Descriptions[CullBackClockwise].FrontCounterClockwise = false;

    l_Descriptions[DepthPlane].DepthTest = true;
    l_Descriptions[DepthPlane].DepthWrite = true;
    for (const RasterPipeline it_Overlay : { Overlay, OverlayBiasUp, OverlayBiasDown })
    {
        l_Descriptions[it_Overlay].DepthTest = true;
        l_Descriptions[it_Overlay].DepthCompare = Trinity::RHI::CompareOp::Greater;
    }

    l_Descriptions[OverlayBiasUp].DepthBiasConstant = 16;
    l_Descriptions[OverlayBiasDown].DepthBiasConstant = -16;
    l_Descriptions[OverlayBiasDown].DepthCompare = Trinity::RHI::CompareOp::GreaterOrEqual;
    l_Descriptions[Clamped].DepthClamp = true;

    std::array<Trinity::RHI::PipelineHandle, PipelineCount> l_Pipelines{};
    std::ranges::transform(l_Descriptions, l_Pipelines.begin(), [&l_Device](const Trinity::RHI::GraphicsPipelineDescription& description) { return l_Device.CreateGraphicsPipeline(description); });

    Trinity::RHI::TextureDescription l_TargetDescription;
    l_TargetDescription.Width = c_Width;
    l_TargetDescription.Height = c_RasterCellSize;
    l_TargetDescription.TextureFormat = c_Format;
    l_TargetDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::CopySource;
    l_TargetDescription.DebugName = "Sandbox raster target";
    const Trinity::RHI::TextureHandle l_Target = l_Device.CreateTexture(l_TargetDescription);

    Trinity::RHI::TextureDescription l_DepthDescription = l_TargetDescription;
    l_DepthDescription.TextureFormat = c_DepthFormat;
    l_DepthDescription.Usage = Trinity::RHI::TextureUsage::DepthStencil;
    l_DepthDescription.DebugName = "Sandbox raster depth";
    const Trinity::RHI::TextureHandle l_Depth = l_Device.CreateTexture(l_DepthDescription);

    Trinity::RHI::TextureDescription l_FloatDescription;
    l_FloatDescription.Width = c_RasterFloatSize;
    l_FloatDescription.Height = c_RasterFloatSize;
    l_FloatDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::CopySource;
    l_FloatDescription.ClearColor = c_FloatClear;
    l_FloatDescription.TextureFormat = Trinity::RHI::Format::R11G11B10Float;
    l_FloatDescription.DebugName = "Sandbox R11G11B10Float target";
    const Trinity::RHI::TextureHandle l_SmallFloat = l_Device.CreateTexture(l_FloatDescription);

    l_FloatDescription.TextureFormat = Trinity::RHI::Format::RGBA16Float;
    l_FloatDescription.DebugName = "Sandbox RGBA16Float target";
    const Trinity::RHI::TextureHandle l_HalfFloat = l_Device.CreateTexture(l_FloatDescription);

    // The cells, then each float target, every part starting on the copy offset alignment
    const auto a_Align = [](std::uint64_t size) { return (size + Trinity::RHI::c_TextureCopyOffsetAlignment - 1) / Trinity::RHI::c_TextureCopyOffsetAlignment * Trinity::RHI::c_TextureCopyOffsetAlignment; };
    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_Format, c_Width);
    const std::uint64_t l_SmallFloatOffset = a_Align(Trinity::RHI::GetTextureCopySize(c_Format, c_Width, c_RasterCellSize));
    const std::uint64_t l_HalfFloatOffset = l_SmallFloatOffset + a_Align(Trinity::RHI::GetTextureCopySize(Trinity::RHI::Format::R11G11B10Float, c_RasterFloatSize, c_RasterFloatSize));

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = l_HalfFloatOffset + Trinity::RHI::GetTextureCopySize(Trinity::RHI::Format::RGBA16Float, c_RasterFloatSize, c_RasterFloatSize);
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox raster readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_ReadbackDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_Readback);
        l_Device.DestroyTexture(l_HalfFloat);
        l_Device.DestroyTexture(l_SmallFloat);
        l_Device.DestroyTexture(l_Depth);
        l_Device.DestroyTexture(l_Target);
        for (const Trinity::RHI::PipelineHandle it_Pipeline : l_Pipelines)
        {
            l_Device.DestroyPipeline(it_Pipeline);
        }
    };

    if (!std::ranges::all_of(l_Pipelines, [](Trinity::RHI::PipelineHandle pipeline) { return pipeline.IsValid(); }) || !l_Target || !l_Depth || !l_SmallFloat || !l_HalfFloat || !l_Readback)
    {
        TR_ERROR("Raster: could not create the pipelines, the targets or the readback");
        a_Destroy();

        return;
    }

    Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
    l_Commands.TextureBarrier(l_Target, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::RenderTarget);
    l_Commands.TextureBarrier(l_Depth, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::DepthWrite);

    const std::array<Trinity::RHI::ColorAttachment, 1> l_Attachments{ Trinity::RHI::ColorAttachment{ l_Target, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::Store } };
    Trinity::RHI::RenderingDescription l_Rendering;
    l_Rendering.ColorAttachments = l_Attachments;
    l_Rendering.Depth = { l_Depth, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::DontCare, 0.0f };
    l_Commands.BeginRendering(l_Rendering);

    const auto a_Draw = [&l_Commands, &l_Pipelines](std::uint32_t cell, RasterPipeline pipeline, std::array<glm::vec4, 3> positions, glm::vec4 color)
    {
        const float l_X = static_cast<float>(cell * c_RasterCellSize);
        l_Commands.SetPipeline(l_Pipelines[pipeline]);
        l_Commands.SetViewport({ l_X, 0.0f, static_cast<float>(c_RasterCellSize), static_cast<float>(c_RasterCellSize), 0.0f, 1.0f });
        l_Commands.SetScissor({ static_cast<std::int32_t>(cell * c_RasterCellSize), 0, c_RasterCellSize, c_RasterCellSize });

        const RasterPushData l_Push{ positions, color };
        l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
        l_Commands.Draw(3, 1, 0, 0);
    };

    const std::array<glm::vec4, 3> l_CounterClockwise{ glm::vec4(-0.9f, -0.9f, 0.5f, 1.0f), glm::vec4(-0.1f, -0.9f, 0.5f, 1.0f), glm::vec4(-0.5f, 0.9f, 0.5f, 1.0f) };
    const std::array<glm::vec4, 3> l_Clockwise{ glm::vec4(0.1f, -0.9f, 0.5f, 1.0f), glm::vec4(0.5f, 0.9f, 0.5f, 1.0f), glm::vec4(0.9f, -0.9f, 0.5f, 1.0f) };
    const auto a_Cover = [](float depth) { return std::array<glm::vec4, 3>{ glm::vec4(-1.0f, -1.0f, depth, 1.0f), glm::vec4(3.0f, -1.0f, depth, 1.0f), glm::vec4(-1.0f, 3.0f, depth, 1.0f) }; };
    const glm::vec4 l_Red(1.0f, 0.0f, 0.0f, 1.0f);
    const glm::vec4 l_Green(0.0f, 1.0f, 0.0f, 1.0f);
    const glm::vec4 l_Blue(0.0f, 0.0f, 1.0f, 1.0f);
    const glm::vec4 l_Yellow(1.0f, 1.0f, 0.0f, 1.0f);

    for (const RasterPipeline it_Pipeline : { CullBack, CullFront, CullBackClockwise, CullNone })
    {
        a_Draw(it_Pipeline, it_Pipeline, l_CounterClockwise, l_Red);
        a_Draw(it_Pipeline, it_Pipeline, l_Clockwise, l_Green);
    }

    for (const RasterPipeline it_Overlay : { Overlay, OverlayBiasUp, OverlayBiasDown })
    {
        const std::uint32_t l_Cell = 4 + static_cast<std::uint32_t>(it_Overlay - Overlay);
        a_Draw(l_Cell, DepthPlane, a_Cover(0.5f), l_Blue);
        a_Draw(l_Cell, it_Overlay, a_Cover(0.5f), l_Green);
    }

    a_Draw(7, Unclamped, a_Cover(1.5f), l_Yellow);
    a_Draw(8, Clamped, a_Cover(1.5f), l_Yellow);
    l_Commands.EndRendering();

    l_Commands.TextureBarrier(l_Target, Trinity::RHI::ResourceState::RenderTarget, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyTextureToBuffer(l_Target, 0, 0, l_Readback, 0);

    for (const Trinity::RHI::TextureHandle it_Float : { l_SmallFloat, l_HalfFloat })
    {
        const std::array<Trinity::RHI::ColorAttachment, 1> l_FloatAttachments{ Trinity::RHI::ColorAttachment{ it_Float, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::Store, c_FloatClear } };
        Trinity::RHI::RenderingDescription l_FloatRendering;
        l_FloatRendering.ColorAttachments = l_FloatAttachments;

        l_Commands.TextureBarrier(it_Float, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::RenderTarget);
        l_Commands.BeginRendering(l_FloatRendering);
        l_Commands.EndRendering();
        l_Commands.TextureBarrier(it_Float, Trinity::RHI::ResourceState::RenderTarget, Trinity::RHI::ResourceState::CopySource);
        l_Commands.CopyTextureToBuffer(it_Float, 0, 0, l_Readback, it_Float == l_SmallFloat ? l_SmallFloatOffset : l_HalfFloatOffset);
    }

    l_Device.EndFrame();
    l_Device.WaitIdle();

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Raster: None recorded {} draws through {} pipelines and cleared both targets", 16, static_cast<std::uint32_t>(PipelineCount));
        a_Destroy();

        return;
    }

    const std::span<const std::byte> l_Data = l_Device.GetMappedData(l_Readback);

    ReadbackHash l_Hash("Raster");
    l_Hash.AddRows(l_Data, l_RowPitch, std::uint64_t{ c_Width } * 4, c_RasterCellSize);
    l_Hash.AddRows(l_Data, Trinity::RHI::GetTextureCopyRowPitch(Trinity::RHI::Format::R11G11B10Float, c_RasterFloatSize), std::uint64_t{ c_RasterFloatSize } * 4, c_RasterFloatSize, l_SmallFloatOffset);
    l_Hash.AddRows(l_Data, Trinity::RHI::GetTextureCopyRowPitch(Trinity::RHI::Format::RGBA16Float, c_RasterFloatSize), std::uint64_t{ c_RasterFloatSize } * 8, c_RasterFloatSize, l_HalfFloatOffset);

    std::string l_Wrong;
    for (const Probe& it_Probe : c_Probes)
    {
        const std::size_t l_Offset = static_cast<std::size_t>(it_Probe.Y * l_RowPitch + (it_Probe.Cell * c_RasterCellSize + it_Probe.X) * 4);
        if (l_Offset + 4 > l_Data.size() || std::memcmp(l_Data.data() + l_Offset, it_Probe.Expected.data(), it_Probe.Expected.size()) != 0)
        {
            const auto a_Channel = [&l_Data, l_Offset](std::size_t channel) { return l_Offset + channel < l_Data.size() ? std::to_integer<std::uint32_t>(l_Data[l_Offset + channel]) : 0u; };
            l_Wrong += std::format("{}{} at ({}, {}) is ({}, {}, {}) where ({}, {}, {}) was expected", l_Wrong.empty() ? "" : "; ", it_Probe.Name, it_Probe.Cell * c_RasterCellSize + it_Probe.X, it_Probe.Y, a_Channel(0), a_Channel(1), a_Channel(2), it_Probe.Expected[0], it_Probe.Expected[1], it_Probe.Expected[2]);
        }
    }

    const auto a_Matches = [&l_Data](std::uint64_t offset, std::span<const std::byte> texel)
    {
        const std::uint64_t l_FloatPitch = Trinity::RHI::GetTextureCopyRowPitch(texel.size() == 4 ? Trinity::RHI::Format::R11G11B10Float : Trinity::RHI::Format::RGBA16Float, c_RasterFloatSize);
        for (std::uint32_t it_Y = 0; it_Y < c_RasterFloatSize; ++it_Y)
        {
            for (std::uint32_t it_X = 0; it_X < c_RasterFloatSize; ++it_X)
            {
                const std::uint64_t l_Texel = offset + it_Y * l_FloatPitch + it_X * texel.size();
                if (l_Texel + texel.size() > l_Data.size() || std::memcmp(l_Data.data() + l_Texel, texel.data(), texel.size()) != 0)
                {
                    return false;
                }
            }
        }

        return true;
    };

    if (!a_Matches(l_SmallFloatOffset, std::as_bytes(std::span(&c_PackedR11G11B10, 1))))
    {
        l_Wrong += std::format("{}the R11G11B10Float target does not read back as 0x{:08x}", l_Wrong.empty() ? "" : "; ", c_PackedR11G11B10);
    }

    if (!a_Matches(l_HalfFloatOffset, std::as_bytes(std::span(c_HalfRGBA16))))
    {
        l_Wrong += std::format("{}the RGBA16Float target does not read back as half floats 0.5, 2, 0.25 and 1", l_Wrong.empty() ? "" : "; ");
    }

    a_Destroy();

    if (!l_Wrong.empty())
    {
        TR_ERROR("Raster: {}", l_Wrong);

        return;
    }

    TR_INFO("Raster: {} passed all {} probes for culling, depth bias, clamp and formats", Trinity::ToString(l_Info.API), c_Probes.size());
}

// A white triangle drawn with 4x MSAA and resolved. Edge pixels must be a quarter, half or three
void SandboxLayer::TestMultisampling()
{
    TR_PROFILE_FUNCTION();

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA8Unorm;
    constexpr Trinity::RHI::Format c_DepthFormat = Trinity::RHI::Format::D32Float;
    constexpr std::uint32_t c_Size = 16;
    constexpr std::uint32_t c_SampleCount = 4;
    constexpr std::int32_t c_Tolerance = 2;

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();

    if (!l_Device.IsFormatSupported(c_Format, Trinity::RHI::TextureUsage::RenderTarget, c_SampleCount) || !l_Device.IsFormatSupported(c_DepthFormat, Trinity::RHI::TextureUsage::DepthStencil, c_SampleCount))
    {
        TR_ERROR("Multisampling: {} cannot render {} or {} with {} samples", Trinity::ToString(l_Info.API), Trinity::RHI::ToString(c_Format), Trinity::RHI::ToString(c_DepthFormat), c_SampleCount);

        return;
    }

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_VertexShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.VertexMain.{}", l_Extension));
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_PixelShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.PixelMain.{}", l_Extension));
    if (!l_VertexShader || !l_PixelShader)
    {
        TR_ERROR("Multisampling: the RasterTest {} shaders could not be read from /engine/shaders", l_Extension);

        return;
    }

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ c_Format };
    Trinity::RHI::GraphicsPipelineDescription l_PipelineDescription;
    l_PipelineDescription.VertexShader = { *l_VertexShader, "VertexMain" };
    l_PipelineDescription.PixelShader = { *l_PixelShader, "PixelMain" };
    l_PipelineDescription.ColorFormats = l_ColorFormats;
    l_PipelineDescription.DepthFormat = c_DepthFormat;
    l_PipelineDescription.SampleCount = c_SampleCount;
    l_PipelineDescription.Cull = Trinity::RHI::CullMode::None;
    l_PipelineDescription.DepthTest = true;
    l_PipelineDescription.DepthWrite = true;
    l_PipelineDescription.DebugName = "Sandbox multisampled triangle";
    const Trinity::RHI::PipelineHandle l_Pipeline = l_Device.CreateGraphicsPipeline(l_PipelineDescription);

    Trinity::RHI::TextureDescription l_TextureDescription;
    l_TextureDescription.Width = c_Size;
    l_TextureDescription.Height = c_Size;
    l_TextureDescription.TextureFormat = c_Format;
    l_TextureDescription.SampleCount = c_SampleCount;
    l_TextureDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget;
    l_TextureDescription.DebugName = "Sandbox multisampled target";
    const Trinity::RHI::TextureHandle l_Multisampled = l_Device.CreateTexture(l_TextureDescription);

    l_TextureDescription.TextureFormat = c_DepthFormat;
    l_TextureDescription.Usage = Trinity::RHI::TextureUsage::DepthStencil;
    l_TextureDescription.DebugName = "Sandbox multisampled depth";
    const Trinity::RHI::TextureHandle l_Depth = l_Device.CreateTexture(l_TextureDescription);

    l_TextureDescription.TextureFormat = c_Format;
    l_TextureDescription.SampleCount = 1;
    l_TextureDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::CopySource;
    l_TextureDescription.DebugName = "Sandbox resolved target";
    const Trinity::RHI::TextureHandle l_Resolved = l_Device.CreateTexture(l_TextureDescription);

    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_Format, c_Size);

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = l_RowPitch * c_Size;
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox resolved readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_ReadbackDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_Readback);
        l_Device.DestroyTexture(l_Resolved);
        l_Device.DestroyTexture(l_Depth);
        l_Device.DestroyTexture(l_Multisampled);
        l_Device.DestroyPipeline(l_Pipeline);
    };

    if (!l_Pipeline || !l_Multisampled || !l_Depth || !l_Resolved || !l_Readback)
    {
        TR_ERROR("Multisampling: could not create the pipeline, the targets or the readback");
        a_Destroy();

        return;
    }

    Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
    l_Commands.TextureBarrier(l_Multisampled, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::RenderTarget);
    l_Commands.TextureBarrier(l_Depth, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::DepthWrite);
    l_Commands.TextureBarrier(l_Resolved, Trinity::RHI::ResourceState::Undefined, Trinity::RHI::ResourceState::ResolveDestination);

    // The multisampled target is only resolved, never stored
    Trinity::RHI::ColorAttachment l_Attachment{ l_Multisampled, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::DontCare };
    l_Attachment.ResolveTexture = l_Resolved;

    Trinity::RHI::RenderingDescription l_Rendering;
    l_Rendering.ColorAttachments = std::span(&l_Attachment, 1);
    l_Rendering.Depth = { l_Depth, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::DontCare, 0.0f };
    l_Commands.BeginRendering(l_Rendering);
    l_Commands.SetPipeline(l_Pipeline);
    l_Commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(c_Size), static_cast<float>(c_Size), 0.0f, 1.0f });
    l_Commands.SetScissor({ 0, 0, c_Size, c_Size });

    // The long edge runs from the bottom right to two-thirds up the left, crossing at many offsets
    const RasterPushData l_Push{ { glm::vec4(-1.0f, -1.0f, 0.5f, 1.0f), glm::vec4(1.0f, -1.0f, 0.5f, 1.0f), glm::vec4(-1.0f, 0.6f, 0.5f, 1.0f) }, glm::vec4(1.0f) };
    l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
    l_Commands.Draw(3, 1, 0, 0);
    l_Commands.EndRendering();

    l_Commands.TextureBarrier(l_Resolved, Trinity::RHI::ResourceState::ResolveDestination, Trinity::RHI::ResourceState::CopySource);
    l_Commands.CopyTextureToBuffer(l_Resolved, 0, 0, l_Readback, 0);
    l_Device.EndFrame();
    l_Device.WaitIdle();

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Multisampling: None recorded a draw into {}x {} colour and depth, resolved", c_SampleCount, c_Size);
        a_Destroy();

        return;
    }

    const std::span<const std::byte> l_Data = l_Device.GetMappedData(l_Readback);
    ReadbackHash l_Hash("Multisampling");
    l_Hash.AddRows(l_Data, l_RowPitch, std::uint64_t{ c_Size } * 4, c_Size);

    const auto a_Channel = [&l_Data, l_RowPitch](std::uint32_t x, std::uint32_t y, std::uint32_t channel) { return std::to_integer<std::int32_t>(l_Data[static_cast<std::size_t>(y * l_RowPitch + x * 4 + channel)]); };

    std::string l_Wrong;
    std::uint32_t l_Partial = 0;
    for (std::uint32_t it_Y = 0; it_Y < c_Size && l_Data.size() >= l_RowPitch * c_Size; ++it_Y)
    {
        for (std::uint32_t it_X = 0; it_X < c_Size; ++it_X)
        {
            const std::int32_t l_Value = a_Channel(it_X, it_Y, 0);
            const bool l_Grey = a_Channel(it_X, it_Y, 1) == l_Value && a_Channel(it_X, it_Y, 2) == l_Value && a_Channel(it_X, it_Y, 3) == 255;
            const std::int32_t l_Quarters = (l_Value * static_cast<std::int32_t>(c_SampleCount) + 127) / 255;
            const bool l_Covered = std::abs(l_Value - (l_Quarters * 255 + 2) / 4) <= c_Tolerance;
            if (!l_Grey || !l_Covered)
            {
                l_Wrong += std::format("{}({}, {}) is ({}, {}, {}, {})", l_Wrong.empty() ? "" : ", ", it_X, it_Y, l_Value, a_Channel(it_X, it_Y, 1), a_Channel(it_X, it_Y, 2), a_Channel(it_X, it_Y, 3));
            }

            l_Partial += l_Value > c_Tolerance && l_Value < 255 - c_Tolerance ? 1 : 0;
        }
    }

    const bool l_Solid = l_Data.size() >= l_RowPitch * c_Size && a_Channel(1, c_Size - 2, 0) == 255 && a_Channel(c_Size - 2, 1, 0) == 0;
    a_Destroy();

    if (!l_Wrong.empty() || !l_Solid || l_Partial == 0)
    {
        TR_ERROR("Multisampling: the resolved triangle {}{}{}", l_Partial == 0 ? "has no in-between pixels along its edge" : std::format("has {} in-between pixel(s)", l_Partial), l_Solid ? "" : ", and is not white inside and black outside", l_Wrong.empty() ? "" : std::format(", and these are not black, white or a quarter step of grey: {}", l_Wrong));

        return;
    }

    TR_INFO("Multisampling: {} resolved a {}x triangle with {} part-covered edge pixel(s)", Trinity::ToString(l_Info.API), c_SampleCount, l_Partial);
}

// Two frames each write four timestamps into one pool. All must be non-zero and in order
void SandboxLayer::TestTimestamps()
{
    TR_PROFILE_FUNCTION();

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA16Float;
    constexpr std::uint32_t c_Size = 1024;
    constexpr std::uint32_t c_TimestampCount = 4;
    constexpr std::uint32_t c_FrameCount = 2;

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();
    const std::uint64_t l_Frequency = l_Device.GetTimestampFrequency();

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_VertexShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.VertexMain.{}", l_Extension));
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_PixelShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.PixelMain.{}", l_Extension));
    if (!l_VertexShader || !l_PixelShader || l_Frequency == 0)
    {
        TR_ERROR("Timestamps: {}", l_Frequency == 0 ? "the device reports no timestamp frequency" : std::format("the RasterTest {} shaders could not be read from /engine/shaders", l_Extension));

        return;
    }

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ c_Format };
    Trinity::RHI::GraphicsPipelineDescription l_PipelineDescription;
    l_PipelineDescription.VertexShader = { *l_VertexShader, "VertexMain" };
    l_PipelineDescription.PixelShader = { *l_PixelShader, "PixelMain" };
    l_PipelineDescription.ColorFormats = l_ColorFormats;
    l_PipelineDescription.Cull = Trinity::RHI::CullMode::None;
    l_PipelineDescription.DebugName = "Sandbox timed fill";
    const Trinity::RHI::PipelineHandle l_Pipeline = l_Device.CreateGraphicsPipeline(l_PipelineDescription);

    Trinity::RHI::TextureDescription l_TargetDescription;
    l_TargetDescription.Width = c_Size;
    l_TargetDescription.Height = c_Size;
    l_TargetDescription.TextureFormat = c_Format;
    l_TargetDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget;
    l_TargetDescription.DebugName = "Sandbox timed target";
    const Trinity::RHI::TextureHandle l_Target = l_Device.CreateTexture(l_TargetDescription);

    const Trinity::RHI::QueryPoolHandle l_Pool = l_Device.CreateQueryPool({ c_TimestampCount, "Sandbox timestamps" });

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = std::uint64_t{ c_TimestampCount } * c_FrameCount * 8;
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox timestamp readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_ReadbackDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_Readback);
        l_Device.DestroyQueryPool(l_Pool);
        l_Device.DestroyTexture(l_Target);
        l_Device.DestroyPipeline(l_Pipeline);
    };

    if (!l_Pipeline || !l_Target || !l_Pool || !l_Readback)
    {
        TR_ERROR("Timestamps: could not create the pipeline, target, query pool or readback");
        a_Destroy();

        return;
    }

    const RasterPushData l_Push{ { glm::vec4(-1.0f, -1.0f, 0.5f, 1.0f), glm::vec4(3.0f, -1.0f, 0.5f, 1.0f), glm::vec4(-1.0f, 3.0f, 0.5f, 1.0f) }, glm::vec4(0.25f, 0.5f, 0.75f, 1.0f) };
    const std::array<Trinity::RHI::ColorAttachment, 1> l_Attachments{ Trinity::RHI::ColorAttachment{ l_Target, Trinity::RHI::LoadOp::Clear, Trinity::RHI::StoreOp::Store } };
    Trinity::RHI::RenderingDescription l_Rendering;
    l_Rendering.ColorAttachments = l_Attachments;

    // Timestamps before the pass, inside it before and after the draw, and after it
    for (std::uint32_t it_Frame = 0; it_Frame < c_FrameCount; ++it_Frame)
    {
        Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
        l_Commands.TextureBarrier(l_Target, it_Frame == 0 ? Trinity::RHI::ResourceState::Undefined : Trinity::RHI::ResourceState::RenderTarget, Trinity::RHI::ResourceState::RenderTarget);
        l_Commands.WriteTimestamp(l_Pool, 0);
        l_Commands.BeginRendering(l_Rendering);
        l_Commands.WriteTimestamp(l_Pool, 1);
        l_Commands.SetPipeline(l_Pipeline);
        l_Commands.SetViewport({ 0.0f, 0.0f, static_cast<float>(c_Size), static_cast<float>(c_Size), 0.0f, 1.0f });
        l_Commands.SetScissor({ 0, 0, c_Size, c_Size });
        l_Commands.PushConstants(std::as_bytes(std::span(&l_Push, 1)));
        l_Commands.Draw(3, 1, 0, 0);
        l_Commands.WriteTimestamp(l_Pool, 2);
        l_Commands.EndRendering();
        l_Commands.WriteTimestamp(l_Pool, 3);
        l_Commands.ResolveTimestamps(l_Pool, 0, c_TimestampCount, l_Readback, std::uint64_t{ it_Frame } * c_TimestampCount * 8);
        l_Device.EndFrame();
    }

    l_Device.WaitIdle();

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Timestamps: None recorded {} timestamps in each of {} frames and resolved them", c_TimestampCount, c_FrameCount);
        a_Destroy();

        return;
    }

    std::array < std::uint64_t, std::size_t{ c_TimestampCount }* c_FrameCount > l_Ticks{};
    const std::span<const std::byte> l_Data = l_Device.GetMappedData(l_Readback);
    if (l_Data.size() >= sizeof(l_Ticks))
    {
        std::memcpy(l_Ticks.data(), l_Data.data(), sizeof(l_Ticks));
    }

    a_Destroy();

    const bool l_NonZero = std::ranges::none_of(l_Ticks, [](std::uint64_t ticks) { return ticks == 0; });
    const bool l_InOrder = std::ranges::is_sorted(l_Ticks);
    if (!l_NonZero || !l_InOrder || l_Ticks.back() == l_Ticks.front())
    {
        std::string l_Values;
        for (const std::uint64_t it_Ticks : l_Ticks)
        {
            l_Values += std::format("{}{}", l_Values.empty() ? "" : ", ", it_Ticks);
        }

        TR_ERROR("Timestamps: {} read back {}, which are not all non-zero and in order", Trinity::ToString(l_Info.API), l_Values);

        return;
    }

    const auto a_Microseconds = [l_Frequency](std::uint64_t ticks) { return static_cast<double>(ticks) * 1000000.0 / static_cast<double>(l_Frequency); };
    TR_INFO("Timestamps: {} wrote {} in order in {} frames, {} ticks/s, {}x{} pass {:.1f} us", Trinity::ToString(l_Info.API), l_Ticks.size(), c_FrameCount, l_Frequency, c_Size, c_Size, a_Microseconds(l_Ticks[7] - l_Ticks[4]));
}

// Four passes over four frames. The unread one must be culled, and transients come from the pool
void SandboxLayer::TestFrameGraph()
{
    TR_PROFILE_FUNCTION();

    struct Probe
    {
        std::uint32_t X = 0;
        std::uint32_t Y = 0;
        std::array<std::uint8_t, 4> Expected{};
    };

    constexpr Trinity::RHI::Format c_Format = Trinity::RHI::Format::RGBA8Unorm;
    constexpr std::uint32_t c_Size = 64;
    constexpr std::uint32_t c_SampleCount = 4;
    constexpr std::uint32_t c_FrameCount = 4;
    constexpr std::array<std::uint8_t, 4> c_Yellow{ 255, 255, 0, 255 };

    // The triangle covers the lower-left quadrant below its diagonal. Elsewhere shows the pattern
    const std::array<Probe, 6> l_Probes
    { {
        { 40, 10, MakeComputeTexel(40, 10) },
        { 10, 20, MakeComputeTexel(10, 20) },
        { 60, 60, MakeComputeTexel(60, 60) },
        { 20, 50, MakeComputeTexel(20, 50) },
        { 4, 59, c_Yellow },
        { 2, 40, c_Yellow }
    } };

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();

    const std::string_view l_Extension = l_Info.API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const auto a_ReadShader = [l_Extension](std::string_view name) { return Trinity::FileSystem::ReadFile(std::format("/engine/shaders/{}.{}", name, l_Extension)); };
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_FillShader = a_ReadShader("ComputeTest.FillTexture");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_CopyVertexShader = a_ReadShader("SceneCopy.VertexMain");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_CopyPixelShader = a_ReadShader("SceneCopy.PixelMain");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_TriangleVertexShader = a_ReadShader("RasterTest.VertexMain");
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_TrianglePixelShader = a_ReadShader("RasterTest.PixelMain");
    if (!l_FillShader || !l_CopyVertexShader || !l_CopyPixelShader || !l_TriangleVertexShader || !l_TrianglePixelShader)
    {
        TR_ERROR("Frame graph: could not read the ComputeTest, SceneCopy and RasterTest {} shaders", l_Extension);

        return;
    }

    Trinity::RHI::ComputePipelineDescription l_FillDescription;
    l_FillDescription.ComputeShader = { *l_FillShader, "FillTexture" };
    l_FillDescription.DebugName = "Sandbox graph pattern";
    const Trinity::RHI::PipelineHandle l_Fill = l_Device.CreateComputePipeline(l_FillDescription);

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ c_Format };
    Trinity::RHI::GraphicsPipelineDescription l_CopyDescription;
    l_CopyDescription.VertexShader = { *l_CopyVertexShader, "VertexMain" };
    l_CopyDescription.PixelShader = { *l_CopyPixelShader, "PixelMain" };
    l_CopyDescription.ColorFormats = l_ColorFormats;
    l_CopyDescription.SampleCount = c_SampleCount;
    l_CopyDescription.Cull = Trinity::RHI::CullMode::None;
    l_CopyDescription.DebugName = "Sandbox graph copy";
    const Trinity::RHI::PipelineHandle l_Copy = l_Device.CreateGraphicsPipeline(l_CopyDescription);

    Trinity::RHI::GraphicsPipelineDescription l_TriangleDescription = l_CopyDescription;
    l_TriangleDescription.VertexShader = { *l_TriangleVertexShader, "VertexMain" };
    l_TriangleDescription.PixelShader = { *l_TrianglePixelShader, "PixelMain" };
    l_TriangleDescription.DebugName = "Sandbox graph triangle";
    const Trinity::RHI::PipelineHandle l_Triangle = l_Device.CreateGraphicsPipeline(l_TriangleDescription);

    Trinity::RHI::TextureDescription l_OutputDescription;
    l_OutputDescription.Width = c_Size;
    l_OutputDescription.Height = c_Size;
    l_OutputDescription.TextureFormat = c_Format;
    l_OutputDescription.Usage = Trinity::RHI::TextureUsage::RenderTarget | Trinity::RHI::TextureUsage::CopySource;
    l_OutputDescription.DebugName = "Sandbox graph output";
    const Trinity::RHI::TextureHandle l_Output = l_Device.CreateTexture(l_OutputDescription);

    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_Format, c_Size);

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = l_RowPitch * c_Size;
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox graph readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_ReadbackDescription);

    const auto a_Destroy = [&]()
    {
        l_Device.DestroyBuffer(l_Readback);
        l_Device.DestroyTexture(l_Output);
        l_Device.DestroyPipeline(l_Triangle);
        l_Device.DestroyPipeline(l_Copy);
        l_Device.DestroyPipeline(l_Fill);
    };

    if (!l_Fill || !l_Copy || !l_Triangle || !l_Output || !l_Readback)
    {
        TR_ERROR("Frame graph: could not create the pipelines, the output texture or the readback");
        a_Destroy();

        return;
    }

    Trinity::RHI::TextureDescription l_PatternDescription;
    l_PatternDescription.Width = c_Size;
    l_PatternDescription.Height = c_Size;
    l_PatternDescription.TextureFormat = c_Format;

    Trinity::RHI::TextureDescription l_MultisampledDescription = l_PatternDescription;
    l_MultisampledDescription.SampleCount = c_SampleCount;

    Trinity::FrameGraph::Statistics l_First;
    std::array<std::uint64_t, c_FrameCount> l_RendererBytes{};
    {
        Trinity::FrameGraph l_Graph(l_Device);
        for (std::uint32_t it_Frame = 0; it_Frame < c_FrameCount; ++it_Frame)
        {
            l_Graph.Reset();

            const Trinity::FrameGraphTexture l_GraphOutput = l_Graph.ImportTexture("Output", l_Output, l_OutputDescription, it_Frame == 0 ? Trinity::RHI::ResourceState::Undefined : Trinity::RHI::ResourceState::CopySource, Trinity::RHI::ResourceState::CopySource);
            const Trinity::FrameGraphBuffer l_GraphReadback = l_Graph.ImportBuffer("Readback", l_Readback, l_ReadbackDescription.Size, Trinity::RHI::ResourceState::CopyDestination, Trinity::RHI::ResourceState::CopyDestination);
            const Trinity::FrameGraphTexture l_Pattern = l_Graph.CreateTexture("Pattern", l_PatternDescription);
            const Trinity::FrameGraphTexture l_Multisampled = l_Graph.CreateTexture("Multisampled", l_MultisampledDescription);
            const Trinity::FrameGraphTexture l_Unused = l_Graph.CreateTexture("Unused", l_PatternDescription);

            l_Graph.AddPass("Pattern", Trinity::FrameGraphPassType::Compute, [l_Pattern](Trinity::FrameGraphPassBuilder& builder) { builder.Write(l_Pattern, Trinity::RHI::ResourceState::UnorderedAccess); }, [l_Pattern, l_Fill](const Trinity::FrameGraphContext& context)
            {
                ComputePushData l_Push;
                l_Push.Texture = { context.GetDevice().GetUnorderedAccessIndex(context.GetTexture(l_Pattern)), 0 };
                l_Push.Size = c_Size;

                context.GetCommands().SetPipeline(l_Fill);
                context.GetCommands().PushConstants(std::as_bytes(std::span(&l_Push, 1)));
                context.GetCommands().Dispatch(c_Size / c_ComputeTextureGroupSize, c_Size / c_ComputeTextureGroupSize, 1);
            });

            l_Graph.AddPass("Unused", Trinity::FrameGraphPassType::Raster, [l_Unused](Trinity::FrameGraphPassBuilder& builder) { builder.AddColorAttachment({ l_Unused }); }, []([[maybe_unused]] const Trinity::FrameGraphContext& context)
            {

            });

            l_Graph.AddPass("Composite", Trinity::FrameGraphPassType::Raster, [l_Multisampled, l_GraphOutput, l_Pattern](Trinity::FrameGraphPassBuilder& builder)
            {
                Trinity::FrameGraphColorAttachment l_Attachment{ l_Multisampled };
                l_Attachment.Resolve = l_GraphOutput;
                builder.AddColorAttachment(l_Attachment);
                builder.Read(l_Pattern, Trinity::RHI::ResourceState::ShaderResource);
            }, [l_Pattern, l_Copy, l_Triangle](const Trinity::FrameGraphContext& context)
            {
                const std::array<std::uint32_t, 2> l_CopyPush{ context.GetDevice().GetShaderResourceIndex(context.GetTexture(l_Pattern)), 0 };
                context.GetCommands().SetPipeline(l_Copy);
                context.GetCommands().PushConstants(std::as_bytes(std::span(l_CopyPush)));
                context.GetCommands().Draw(3, 1, 0, 0);

                const RasterPushData l_TrianglePush{ { glm::vec4(-1.0f, -1.0f, 0.5f, 1.0f), glm::vec4(0.0f, -1.0f, 0.5f, 1.0f), glm::vec4(-1.0f, 0.0f, 0.5f, 1.0f) }, glm::vec4(1.0f, 1.0f, 0.0f, 1.0f) };
                context.GetCommands().SetPipeline(l_Triangle);
                context.GetCommands().PushConstants(std::as_bytes(std::span(&l_TrianglePush, 1)));
                context.GetCommands().Draw(3, 1, 0, 0);
            });

            l_Graph.AddPass("Readback", Trinity::FrameGraphPassType::Copy, [l_GraphOutput, l_GraphReadback](Trinity::FrameGraphPassBuilder& builder)
            {
                builder.Read(l_GraphOutput, Trinity::RHI::ResourceState::CopySource);
                builder.Write(l_GraphReadback, Trinity::RHI::ResourceState::CopyDestination);
            }, [l_GraphOutput, l_GraphReadback](const Trinity::FrameGraphContext& context)
            {
                context.GetCommands().CopyTextureToBuffer(context.GetTexture(l_GraphOutput), 0, 0, context.GetBuffer(l_GraphReadback), 0);
            });

            Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();
            l_Graph.Execute(l_Commands);
            l_Device.EndFrame();

            l_First = it_Frame == 0 ? l_Graph.GetStatistics() : l_First;
            l_RendererBytes[it_Frame] = Trinity::Memory::GetStats(Trinity::MemoryTag::Renderer).CurrentBytes;
        }

        const Trinity::FrameGraph::Statistics& l_Last = l_Graph.GetStatistics();
        const bool l_Shape = l_First.Passes == 4 && l_First.CulledPasses == 1 && !l_Graph.IsPassCulled(0) && l_Graph.IsPassCulled(1) && !l_Graph.IsPassCulled(2) && !l_Graph.IsPassCulled(3);
        const bool l_Pooled = l_First.TransientTextures == 2 && l_First.PooledTextures == 2 && l_Last.TransientTextures == 2 && l_Last.PooledTextures == 2;
        if (!l_Shape || !l_Pooled || l_RendererBytes[2] != l_RendererBytes[3])
        {
            TR_ERROR("Frame graph: {} passes, {} culled, {}/{} textures, last {}/{}, Renderer {} to {}", l_First.Passes, l_First.CulledPasses, l_First.TransientTextures, l_First.PooledTextures, l_Last.TransientTextures, l_Last.PooledTextures, Trinity::Memory::FormatBytes(l_RendererBytes[2]), Trinity::Memory::FormatBytes(l_RendererBytes[3]));
            l_Device.WaitIdle();
            a_Destroy();

            return;
        }

        l_Device.WaitIdle();
    }

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Frame graph: None ran 3 of 4 passes and reused 2 pooled textures over {} frames", c_FrameCount);
        a_Destroy();

        return;
    }

    const std::span<const std::byte> l_Data = l_Device.GetMappedData(l_Readback);
    ReadbackHash l_Hash("Frame graph");
    l_Hash.AddRows(l_Data, l_RowPitch, std::uint64_t{ c_Size } * 4, c_Size);

    std::string l_Wrong;
    for (const Probe& it_Probe : l_Probes)
    {
        const std::size_t l_Offset = static_cast<std::size_t>(it_Probe.Y * l_RowPitch + it_Probe.X * 4);
        if (l_Offset + 4 > l_Data.size() || std::memcmp(l_Data.data() + l_Offset, it_Probe.Expected.data(), it_Probe.Expected.size()) != 0)
        {
            const auto a_Channel = [&l_Data, l_Offset](std::size_t channel) { return l_Offset + channel < l_Data.size() ? std::to_integer<std::uint32_t>(l_Data[l_Offset + channel]) : 0u; };
            l_Wrong += std::format("{}({}, {}) is ({}, {}, {}, {}) where ({}, {}, {}, {}) was expected", l_Wrong.empty() ? "" : "; ", it_Probe.X, it_Probe.Y, a_Channel(0), a_Channel(1), a_Channel(2), a_Channel(3), it_Probe.Expected[0], it_Probe.Expected[1], it_Probe.Expected[2], it_Probe.Expected[3]);
        }
    }

    a_Destroy();

    if (!l_Wrong.empty())
    {
        TR_ERROR("Frame graph: the readback differs: {}", l_Wrong);

        return;
    }

    TR_INFO("Frame graph: {} ran 3/4 passes, {} barriers, {} frames, Renderer {}, {} probes", Trinity::ToString(l_Info.API), l_First.Barriers, c_FrameCount, Trinity::Memory::FormatBytes(l_RendererBytes[3]), l_Probes.size());
}

// Linear colours go through the tonemap pass three ways, each within one 8-bit step of the CPU's
void SandboxLayer::TestToneMapping()
{
    TR_PROFILE_FUNCTION();

    constexpr std::array<glm::vec3, 24> c_Colors
    { {
        { 0.0f, 0.0f, 0.0f }, { 0.001f, 0.001f, 0.001f }, { 0.003f, 0.003f, 0.003f }, { 0.01f, 0.01f, 0.01f },
        { 0.05f, 0.05f, 0.05f }, { 0.1f, 0.1f, 0.1f }, { 0.18f, 0.18f, 0.18f }, { 0.2159f, 0.2159f, 0.2159f },
        { 0.5f, 0.5f, 0.5f }, { 0.75f, 0.75f, 0.75f }, { 0.9f, 0.9f, 0.9f }, { 1.0f, 1.0f, 1.0f },
        { 1.5f, 1.5f, 1.5f }, { 2.0f, 2.0f, 2.0f }, { 4.0f, 4.0f, 4.0f }, { 16.0f, 16.0f, 16.0f },
        { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 2.0f, 0.5f, 0.1f },
        { 0.2f, 0.6f, 1.2f }, { 0.05f, 0.03f, 0.01f }, { 10.0f, 5.0f, 1.0f }, { 0.5f, 0.25f, 0.125f }
    } };

    constexpr std::size_t c_MidGrey = 6;
    constexpr std::uint32_t c_Width = static_cast<std::uint32_t>(c_Colors.size());
    constexpr Trinity::RHI::Format c_InputFormat = Trinity::RHI::Format::RGBA16Float;
    constexpr Trinity::RHI::Format c_OutputFormat = Trinity::RHI::Format::RGBA8Unorm;

    // No change, half the light with no curve, and four times the light through the curve
    constexpr std::array<Trinity::ToneMapping, 3> c_Settings
    { {
        { Trinity::c_NeutralEV100, Trinity::Tonemapper::PBRNeutral },
        { Trinity::c_NeutralEV100 + 1.0f, Trinity::Tonemapper::None },
        { Trinity::c_NeutralEV100 - 2.0f, Trinity::Tonemapper::PBRNeutral }
    } };

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();
    const Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();

    const std::uint64_t l_InputPitch = Trinity::RHI::GetTextureCopyRowPitch(c_InputFormat, c_Width);
    const std::uint64_t l_OutputStride = (Trinity::RHI::GetTextureCopyRowPitch(c_OutputFormat, c_Width) + Trinity::RHI::c_TextureCopyOffsetAlignment - 1) / Trinity::RHI::c_TextureCopyOffsetAlignment * Trinity::RHI::c_TextureCopyOffsetAlignment;

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = l_OutputStride * c_Settings.size();
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox tone mapping readback";
    const Trinity::RHI::BufferHandle l_Readback = l_Device.CreateBuffer(l_ReadbackDescription);
    if (!l_Readback)
    {
        TR_ERROR("Tone mapping: could not create the readback");

        return;
    }

    // The CPU reference starts from the colours as the half floats hold them
    std::array<glm::vec3, c_Colors.size()> l_Inputs{};
    {
        Trinity::FrameGraph l_Graph(l_Device);
        Trinity::RHI::CommandList& l_Commands = l_Device.BeginFrame();

        const Trinity::RHI::UploadAllocation l_Upload = l_Device.AllocateUpload(l_InputPitch, Trinity::RHI::c_TextureCopyOffsetAlignment);
        for (std::size_t it_Color = 0; it_Color < c_Colors.size(); ++it_Color)
        {
            const glm::vec4 l_Color(c_Colors[it_Color], 1.0f);
            std::array<std::uint16_t, 4> l_Halves{};
            for (glm::length_t it_Channel = 0; it_Channel < 4; ++it_Channel)
            {
                l_Halves[static_cast<std::size_t>(it_Channel)] = glm::packHalf1x16(l_Color[it_Channel]);
                if (it_Channel < 3)
                {
                    l_Inputs[it_Color][it_Channel] = glm::unpackHalf1x16(l_Halves[static_cast<std::size_t>(it_Channel)]);
                }
            }

            if (l_Upload.Data.size() >= (it_Color + 1) * sizeof(l_Halves))
            {
                std::memcpy(l_Upload.Data.data() + it_Color * sizeof(l_Halves), l_Halves.data(), sizeof(l_Halves));
            }
        }

        Trinity::RHI::TextureDescription l_InputDescription;
        l_InputDescription.Width = c_Width;
        l_InputDescription.Height = 1;
        l_InputDescription.TextureFormat = c_InputFormat;

        Trinity::RHI::TextureDescription l_OutputDescription = l_InputDescription;
        l_OutputDescription.TextureFormat = c_OutputFormat;

        const Trinity::FrameGraphTexture l_Input = l_Graph.CreateTexture("Tone mapping input", l_InputDescription);
        const Trinity::FrameGraphBuffer l_GraphUpload = l_Graph.ImportBuffer("Tone mapping upload", l_Upload.Buffer, l_Upload.Offset + l_InputPitch, Trinity::RHI::ResourceState::CopySource, Trinity::RHI::ResourceState::CopySource);
        const Trinity::FrameGraphBuffer l_GraphReadback = l_Graph.ImportBuffer("Tone mapping readback", l_Readback, l_ReadbackDescription.Size, Trinity::RHI::ResourceState::CopyDestination, Trinity::RHI::ResourceState::CopyDestination);

        const std::uint64_t l_UploadOffset = l_Upload.Offset;
        l_Graph.AddPass("Tone mapping upload", Trinity::FrameGraphPassType::Copy, [l_Input, l_GraphUpload](Trinity::FrameGraphPassBuilder& builder)
        {
            builder.Read(l_GraphUpload, Trinity::RHI::ResourceState::CopySource);
            builder.Write(l_Input, Trinity::RHI::ResourceState::CopyDestination);
        }, [l_Input, l_GraphUpload, l_UploadOffset](const Trinity::FrameGraphContext& context)
        {
            context.GetCommands().CopyBufferToTexture(context.GetBuffer(l_GraphUpload), l_UploadOffset, context.GetTexture(l_Input), 0, 0, { 0, 0, c_Width, 1 });
        });

        std::array<Trinity::FrameGraphTexture, c_Settings.size()> l_Outputs{};
        for (std::size_t it_Setting = 0; it_Setting < c_Settings.size(); ++it_Setting)
        {
            l_Outputs[it_Setting] = l_Graph.CreateTexture("Tone mapping output", l_OutputDescription);
            l_Renderer.AddTonemapPass(l_Graph, l_Input, l_Outputs[it_Setting], c_Settings[it_Setting]);
        }

        l_Graph.AddPass("Tone mapping readback", Trinity::FrameGraphPassType::Copy, [l_Outputs, l_GraphReadback](Trinity::FrameGraphPassBuilder& builder)
        {
            for (const Trinity::FrameGraphTexture it_Output : l_Outputs)
            {
                builder.Read(it_Output, Trinity::RHI::ResourceState::CopySource);
            }

            builder.Write(l_GraphReadback, Trinity::RHI::ResourceState::CopyDestination);
        }, [l_Outputs, l_GraphReadback, l_OutputStride](const Trinity::FrameGraphContext& context)
        {
            for (std::size_t it_Output = 0; it_Output < l_Outputs.size(); ++it_Output)
            {
                context.GetCommands().CopyTextureToBuffer(context.GetTexture(l_Outputs[it_Output]), 0, 0, context.GetBuffer(l_GraphReadback), it_Output * l_OutputStride);
            }
        });

        l_Graph.Execute(l_Commands);
        l_Device.EndFrame();
        l_Device.WaitIdle();
    }

    if (l_Info.API == Trinity::GraphicsAPI::None)
    {
        TR_INFO("Tone mapping: None ran {} colours through the tonemap pass {} ways", c_Colors.size(), c_Settings.size());
        l_Device.DestroyBuffer(l_Readback);

        return;
    }

    const std::span<const std::byte> l_Data = l_Device.GetMappedData(l_Readback);
    ReadbackHash l_Hash("Tone mapping");
    l_Hash.AddRows(l_Data, l_OutputStride, std::uint64_t{ c_Width } * 4, static_cast<std::uint32_t>(c_Settings.size()));

    std::string l_Wrong;
    std::uint32_t l_MidGrey = 0;
    for (std::size_t it_Setting = 0; it_Setting < c_Settings.size(); ++it_Setting)
    {
        for (std::size_t it_Color = 0; it_Color < c_Colors.size(); ++it_Color)
        {
            const glm::vec3 l_Expected = glm::round(Trinity::ApplyToneMapping(l_Inputs[it_Color], c_Settings[it_Setting]) * 255.0f);
            const std::size_t l_Offset = static_cast<std::size_t>(it_Setting * l_OutputStride + it_Color * 4);
            const auto a_Channel = [&l_Data, l_Offset](std::size_t channel) { return l_Offset + channel < l_Data.size() ? std::to_integer<std::int32_t>(l_Data[l_Offset + channel]) : -1; };

            bool l_Matches = true;
            for (glm::length_t it_Channel = 0; it_Channel < 3; ++it_Channel)
            {
                l_Matches = l_Matches && std::abs(a_Channel(static_cast<std::size_t>(it_Channel)) - static_cast<std::int32_t>(l_Expected[it_Channel])) <= 1;
            }

            if (!l_Matches)
            {
                l_Wrong += std::format("{}setting {} colour ({}, {}, {}) is ({}, {}, {}) where ({}, {}, {}) was expected", l_Wrong.empty() ? "" : "; ", it_Setting, c_Colors[it_Color].r, c_Colors[it_Color].g, c_Colors[it_Color].b, a_Channel(0), a_Channel(1), a_Channel(2), l_Expected.r, l_Expected.g, l_Expected.b);
            }

            l_MidGrey = it_Setting == 0 && it_Color == c_MidGrey ? static_cast<std::uint32_t>(std::max(a_Channel(0), 0)) : l_MidGrey;
        }
    }

    l_Device.DestroyBuffer(l_Readback);

    if (!l_Wrong.empty())
    {
        TR_ERROR("Tone mapping: the tonemap pass differs from the CPU reference: {}", l_Wrong);

        return;
    }

    TR_INFO("Tone mapping: {} matched the CPU reference for {} colours, 0.18 maps to {}", Trinity::ToString(l_Info.API), c_Colors.size(), l_MidGrey);
}
void SandboxLayer::CheckRendererGraph()
{
    const Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();
    const Trinity::FrameGraph& l_Graph = l_Renderer.GetFrameGraph();
    if (m_GraphChecked || l_Graph.GetPassCount() == 0)
    {
        return;
    }

    m_GraphChecked = true;

    std::string l_Passes;
    bool l_Scene = false;
    bool l_Output = false;
    bool l_UnusedCulled = false;
    for (std::uint32_t it_Pass = 0; it_Pass < l_Graph.GetPassCount(); ++it_Pass)
    {
        const std::string_view l_Name = l_Graph.GetPassName(it_Pass);
        const bool l_Culled = l_Graph.IsPassCulled(it_Pass);
        l_Passes += std::format("{}{}{}", l_Passes.empty() ? "" : ", ", l_Name, l_Culled ? " (culled)" : "");

        l_Scene = l_Scene || (l_Name == "Scene" && !l_Culled);
        l_Output = l_Output || (l_Name == "Output" && !l_Culled);
        l_UnusedCulled = l_UnusedCulled || (l_Name == c_UnusedPassName && l_Culled);
    }

    const Trinity::FrameGraph::Statistics& l_Statistics = l_Graph.GetStatistics();

    // The graph's own shape, the passes in order with those culled and its barriers, as on any GPU
    const std::string l_Shape = std::format("{}; {} barriers", l_Passes, l_Statistics.Barriers);
    ReadbackHash l_Hash("Renderer graph");
    l_Hash.Add(std::as_bytes(std::span(l_Shape)));

    if (!l_Scene || !l_Output || !l_UnusedCulled || l_Statistics.CulledPasses != 1)
    {
        TR_ERROR("Renderer graph: the first frame ran {}, where only {} should be culled", l_Passes, c_UnusedPassName);

        return;
    }

    TR_INFO("Renderer graph: {} ran {} with {} barriers", Trinity::ToString(Trinity::Application::Get().GetDevice().GetInfo().API), l_Passes, l_Statistics.Barriers);
}

// Scene and Output were timed, and no pass took less than nothing or longer than the whole
void SandboxLayer::CheckGpuTimes()
{
    const Trinity::FrameGraph& l_Graph = Trinity::Application::Get().GetRenderer().GetFrameGraph();
    const std::span<const Trinity::FrameGraph::PassTime> l_Times = l_Graph.GetPassTimes();
    if (m_GpuTimesChecked || l_Times.empty())
    {
        return;
    }

    m_GpuTimesChecked = true;

    const Trinity::GraphicsAPI l_API = Trinity::Application::Get().GetDevice().GetInfo().API;
    const float l_Total = l_Graph.GetGpuMilliseconds();

    std::string l_Passes;
    float l_Sum = 0.0f;
    bool l_Scene = false;
    bool l_Output = false;
    bool l_InRange = true;
    for (const Trinity::FrameGraph::PassTime& it_Time : l_Times)
    {
        l_Passes += std::format("{}{} {:.3f} ms", l_Passes.empty() ? "" : ", ", it_Time.Name, it_Time.Milliseconds);
        l_Sum += it_Time.Milliseconds;
        l_Scene = l_Scene || it_Time.Name == "Scene";
        l_Output = l_Output || it_Time.Name == "Output";
        l_InRange = l_InRange && it_Time.Milliseconds >= 0.0f && it_Time.Milliseconds <= l_Total * 1.001f + 0.001f;
    }

    const bool l_Timed = l_API == Trinity::GraphicsAPI::None ? l_Total == 0.0f : l_Total > 0.0f;
    if (!l_Scene || !l_Output || !l_InRange || !l_Timed)
    {
        TR_ERROR("GPU times: {} timed {} with {:.3f} ms in all, outside what is expected", Trinity::ToString(l_API), l_Passes, l_Total);

        return;
    }

    TR_INFO("GPU times: {} averaged over 30 frames {}, {:.3f} ms of {:.3f} ms in all", Trinity::ToString(l_API), l_Passes, l_Sum, l_Total);
}

// Each resize recreates the targets. Renderer memory after 100 resizes must match that after 200
void SandboxLayer::UpdateResizes()
{
    if (!s_ResizeTest.Get() || m_SpritePhase != SpritePhase::Running || m_Resizes > c_ResizeCount)
    {
        return;
    }

    Trinity::Window& l_Window = Trinity::Application::Get().GetWindow();
    if (m_Resizes == 0)
    {
        m_ResizeWidth = l_Window.GetWidth();
        m_ResizeHeight = l_Window.GetHeight();
    }

    const std::uint64_t l_Bytes = Trinity::Memory::GetStats(Trinity::MemoryTag::Renderer).CurrentBytes;
    if (m_Resizes == c_ResizeCount / 2)
    {
        m_ResizeBytesMiddle = l_Bytes;
    }

    if (m_Resizes == c_ResizeCount)
    {
        ++m_Resizes;
        l_Window.SetSize(m_ResizeWidth, m_ResizeHeight);
        if (l_Bytes != m_ResizeBytesMiddle)
        {
            TR_ERROR("Resizes: Renderer went from {} after {} resizes to {} after {}", Trinity::Memory::FormatBytes(m_ResizeBytesMiddle), c_ResizeCount / 2, Trinity::Memory::FormatBytes(l_Bytes), c_ResizeCount);

            return;
        }

        TR_INFO("Resizes: {} resized the window {} times, Renderer holding {} after {} and {}", Trinity::ToString(Trinity::Application::Get().GetDevice().GetInfo().API), c_ResizeCount, Trinity::Memory::FormatBytes(l_Bytes), c_ResizeCount / 2, c_ResizeCount);

        return;
    }

    const std::uint32_t l_Step = m_Resizes % c_ResizeCycle;
    l_Window.SetSize(c_ResizeBaseWidth + l_Step * c_ResizeStep, c_ResizeBaseHeight + (l_Step * 7 % c_ResizeCycle) * c_ResizeStep);
    ++m_Resizes;
}

// MeshRenderers saved, loaded and saved again: both files match. UUIDs come from c_MeshSeed
void SandboxLayer::TestMeshRendererScene()
{
    TR_PROFILE_FUNCTION();

    constexpr std::uint32_t c_EntityCount = 12;
    constexpr std::string_view c_FirstPath = "/saves/sandbox/meshes/MeshRenderers.trscene";
    constexpr std::string_view c_SecondPath = "/saves/sandbox/meshes/MeshRenderers.Again.trscene";

    Trinity::Scene l_Scene;
    std::mt19937 l_Random(c_MeshSeed);
    std::uniform_real_distribution<float> l_Position(-10.0f, 10.0f);
    // The UUIDs come from the seed too. mt19937_64 gives the same numbers in every standard library
    std::mt19937_64 l_IDs(c_MeshSeed);
    std::vector<Trinity::UUID> l_Entities;
    Trinity::Entity l_Parent;
    for (std::uint32_t it_Entity = 0; it_Entity < c_EntityCount; ++it_Entity)
    {
        Trinity::Entity l_Entity = l_Scene.CreateEntityWithUUID(Trinity::UUID(l_IDs()));
        l_Entity.Add<Trinity::TagComponent>().Tag = std::format("Mesh {}", it_Entity);
        if (it_Entity % 4 == 1)
        {
            static_cast<void>(l_Scene.SetParent(l_Entity, l_Parent, false));
        }

        l_Entity.Get<Trinity::TransformComponent>().Position = { l_Position(l_Random), l_Position(l_Random), l_Position(l_Random) };

        Trinity::MeshRendererComponent& l_Renderer = l_Entity.Add<Trinity::MeshRendererComponent>();
        l_Renderer.Mesh = it_Entity % 5 == 4 ? Trinity::UUID() : Trinity::UUID(l_IDs());
        for (std::uint32_t it_Material = 0; it_Material < it_Entity % 4; ++it_Material)
        {
            l_Renderer.Materials.push_back(it_Material == 1 ? Trinity::UUID() : Trinity::UUID(l_IDs()));
        }

        l_Renderer.CastShadows = it_Entity % 3 != 0;
        l_Entities.push_back(l_Entity.GetUUID());
        l_Parent = l_Entity;
    }

    Trinity::Scene l_Loaded;
    const Trinity::Expected<void, std::string> l_Saved = Trinity::SceneSerializer::Save(l_Scene, c_FirstPath);
    const Trinity::Expected<void, std::string> l_Read = l_Saved ? Trinity::SceneSerializer::Load(l_Loaded, c_FirstPath) : l_Saved;
    const Trinity::Expected<void, std::string> l_SavedAgain = l_Read ? Trinity::SceneSerializer::Save(l_Loaded, c_SecondPath) : l_Read;
    if (!l_SavedAgain)
    {
        TR_ERROR("Mesh scene: {}", l_SavedAgain.GetError());

        return;
    }

    const Trinity::Expected<std::string, Trinity::FileError> l_First = Trinity::FileSystem::ReadText(c_FirstPath);
    const Trinity::Expected<std::string, Trinity::FileError> l_Second = Trinity::FileSystem::ReadText(c_SecondPath);
    const bool l_Same = l_First && l_Second && *l_First == *l_Second;

    ReadbackHash l_Hash("Mesh scene");
    if (l_First)
    {
        l_Hash.Add(std::as_bytes(std::span(*l_First)));
    }

    const std::size_t l_Equal = static_cast<std::size_t>(std::ranges::count_if(l_Entities, [&l_Scene, &l_Loaded](Trinity::UUID id)
    {
        const Trinity::Entity l_Original = l_Scene.FindEntityByUUID(id);
        const Trinity::Entity l_Copy = l_Loaded.FindEntityByUUID(id);

        return l_Copy && l_Copy.Has<Trinity::MeshRendererComponent>() && l_Copy.Get<Trinity::MeshRendererComponent>() == l_Original.Get<Trinity::MeshRendererComponent>();
    }));

    if (!l_Same || l_Equal != l_Entities.size())
    {
        TR_ERROR("Mesh scene: the second save {} the first, {} of {} MeshRenderers came back equal", l_Same ? "matched" : "differed from", l_Equal, l_Entities.size());

        return;
    }

    TR_INFO("Mesh scene: {} MeshRenderers saved, loaded and saved again equal, {} bytes each", l_Entities.size(), l_First->size());
}

// The model stands in for an imported file. Listing or scanning again must find the same UUIDs
bool SandboxLayer::AddTestMeshes(Trinity::MemorySource& cache)
{
    const std::string l_ModelPath = std::format("{}/{}", c_SpriteTestRoot, c_ModelName);
    const Trinity::AssetRecord* l_Model = m_SpriteRegistry->FindByPath(l_ModelPath);
    if (l_Model == nullptr)
    {
        TR_ERROR("Meshes: the registry has no record for {}", l_ModelPath);

        return false;
    }

    const Trinity::UUID l_ModelID = l_Model->ID;
    std::vector<std::pair<std::string_view, Trinity::MeshData>> l_Meshes;
    l_Meshes.emplace_back("Cube", MakeCubeMesh());
    l_Meshes.emplace_back("Grid", MakeGridMesh());
    l_Meshes.emplace_back("Triangle", MakeTriangleMesh());

    std::vector<Trinity::SubAsset> l_SubAssets;
    for (const auto& [it_Name, it_Data] : l_Meshes)
    {
        l_SubAssets.push_back({ std::string(it_Name), std::string(Trinity::MeshAsset::c_AssetType), {} });
    }

    if (!m_SpriteRegistry->SetSubAssets(l_ModelID, l_SubAssets))
    {
        TR_ERROR("Meshes: the sub-assets of {} could not be recorded", l_ModelPath);

        return false;
    }

    const std::vector<Trinity::SubAsset> l_First = m_SpriteRegistry->Find(l_ModelID)->SubAssets;
    std::ranges::reverse(l_SubAssets);
    bool l_Kept = m_SpriteRegistry->SetSubAssets(l_ModelID, l_SubAssets);

    Trinity::AssetRegistry l_Rescan(c_SpriteTestRoot);
    static_cast<void>(l_Rescan.Scan());
    for (const Trinity::SubAsset& it_SubAsset : l_First)
    {
        const Trinity::AssetRecord* l_Child = m_SpriteRegistry->Find(it_SubAsset.ID);
        const Trinity::AssetRecord* l_Rescanned = l_Rescan.Find(it_SubAsset.ID);
        l_Kept = l_Kept && l_Child != nullptr && l_Child->Parent == l_ModelID && l_Child->Importer == Trinity::MeshAsset::c_AssetType && l_Child->Path == std::format("{}#{}", l_ModelPath, it_SubAsset.Key) && l_Rescanned != nullptr && l_Rescanned->Path == l_Child->Path && l_Rescanned->Parent == l_ModelID;
    }

    if (!l_Kept)
    {
        TR_ERROR("Meshes: the sub-assets of {} changed UUID when listed or scanned again", l_ModelPath);

        return false;
    }

    for (auto& [it_Name, it_Data] : l_Meshes)
    {
        Trinity::Expected<std::vector<std::byte>, std::string> l_Cooked = Trinity::CookMesh(it_Data);
        if (!l_Cooked)
        {
            TR_ERROR("Meshes: {} could not be cooked: {}", it_Name, l_Cooked.GetError());

            return false;
        }

        const Trinity::UUID l_ID = std::ranges::find(l_First, std::string(it_Name), &Trinity::SubAsset::Key)->ID;
        const std::string l_Path = Trinity::GetCookedMeshPath(l_ID);
        static_cast<void>(cache.AddFile(std::string_view(l_Path).substr(Trinity::Project::c_CacheMount.size() + 1), *l_Cooked));
        m_TestMeshes.push_back({ it_Name, l_ID, std::move(it_Data), std::move(*l_Cooked) });
    }

    TR_INFO("Meshes: {} recorded {} mesh sub-assets, with UUIDs that held on a second scan", c_ModelName, m_TestMeshes.size());

    return true;
}

// Loads the test meshes and reads them back, runs the churn, then starts the sprites
void SandboxLayer::UpdateMeshes()
{
    const std::uint64_t l_Frame = Trinity::Application::Get().GetFrameCount();
    if (m_MeshPhase == MeshPhase::Loading)
    {
        if (m_MeshRefs.empty())
        {
            for (const TestMesh& it_Mesh : m_TestMeshes)
            {
                m_MeshRefs.emplace_back(it_Mesh.ID);
            }
        }

        const bool l_Failed = std::ranges::any_of(m_MeshRefs, [](const Trinity::AssetRef<Trinity::MeshAsset>& mesh) { return mesh.GetState() == Trinity::AssetState::Failed; });
        const bool l_Ready = std::ranges::all_of(m_MeshRefs, [](const Trinity::AssetRef<Trinity::MeshAsset>& mesh) { return mesh.IsReady(); });
        if (l_Failed || (!l_Ready && l_Frame - m_MeshPhaseFrame > c_SpriteLoadTimeoutFrames))
        {
            TR_ERROR("Meshes: the {} test meshes {}", m_TestMeshes.size(), l_Failed ? "did not all load" : std::format("were not all loaded after {} frames", c_SpriteLoadTimeoutFrames));
            FinishMeshes();

            return;
        }

        if (!l_Ready)
        {
            return;
        }

        // Uploaded at the start of this frame, then copied out by a pass in the Renderer's graph
        for (const Trinity::AssetRef<Trinity::MeshAsset>& it_Mesh : m_MeshRefs)
        {
            Trinity::RHI::BufferDescription l_Description;
            l_Description.Size = it_Mesh.Get()->GetLayout().Size;
            l_Description.Usage = Trinity::RHI::BufferUsage::CopyDestination;
            l_Description.Memory = Trinity::RHI::MemoryType::Readback;
            l_Description.DebugName = "Sandbox mesh readback";
            m_MeshReadbacks.push_back(Trinity::Application::Get().GetDevice().CreateBuffer(l_Description));
        }

        if (std::ranges::any_of(m_MeshReadbacks, [](Trinity::RHI::BufferHandle readback) { return !readback; }))
        {
            TR_ERROR("Meshes: could not create the readback buffers");
            FinishMeshes();

            return;
        }

        m_MeshPhase = MeshPhase::Reading;

        return;
    }

    if (m_MeshPhase == MeshPhase::Reading)
    {
        if (m_MeshReadbackAdded)
        {
            CheckMeshReadbacks();
            m_MeshRefs.clear();
            m_MeshRandom.seed(c_MeshSeed);
            m_MeshPhase = MeshPhase::Churning;
            m_MeshPhaseFrame = l_Frame;
        }

        return;
    }

    if (m_MeshPhase == MeshPhase::Churning)
    {
        UpdateMeshChurn(l_Frame);

        return;
    }

    if (m_MeshPhase == MeshPhase::Settling)
    {
        // Reads cancelled on release and decodes still running let go of their memory as they finish
        const std::uint64_t l_Bytes = Trinity::Memory::GetStats(Trinity::MemoryTag::Assets).CurrentBytes;
        if (l_Bytes == 0 && Trinity::AssetManager::GetEntryCount() == 0)
        {
            TR_INFO("Meshes: {} loads, {} released once loaded, left Assets at 0 B in {} frame(s)", m_MeshChurnLoads, m_MeshChurnFinished, l_Frame - m_MeshPhaseFrame);
            FinishMeshes();
        }
        else if (l_Frame - m_MeshPhaseFrame > c_MeshSettleFrames)
        {
            TR_ERROR("Meshes: Assets still held {} in {} entries {} frames after the last of {} loads", Trinity::Memory::FormatBytes(l_Bytes), Trinity::AssetManager::GetEntryCount(), c_MeshSettleFrames, m_MeshChurnLoads);
            FinishMeshes();
        }
    }
}

// One pass copies every mesh's buffer into its readback buffer, by way of CopySource
void SandboxLayer::AddMeshReadbacks(Trinity::FrameGraph& graph)
{
    m_MeshReadbackAdded = true;

    std::vector<std::pair<Trinity::FrameGraphBuffer, Trinity::FrameGraphBuffer>> l_Copies;
    for (std::size_t it_Mesh = 0; it_Mesh < m_MeshRefs.size(); ++it_Mesh)
    {
        const Trinity::MeshAsset* l_Mesh = m_MeshRefs[it_Mesh].Get();
        const std::uint64_t l_Size = l_Mesh->GetLayout().Size;
        l_Copies.emplace_back(graph.ImportBuffer("Sandbox mesh", l_Mesh->GetBuffer(), l_Size, Trinity::RHI::ResourceState::Geometry, Trinity::RHI::ResourceState::Geometry), graph.ImportBuffer("Sandbox mesh readback", m_MeshReadbacks[it_Mesh], l_Size, Trinity::RHI::ResourceState::CopyDestination, Trinity::RHI::ResourceState::CopyDestination));
    }

    std::vector<std::uint64_t> l_Sizes;
    for (const Trinity::AssetRef<Trinity::MeshAsset>& it_Mesh : m_MeshRefs)
    {
        l_Sizes.push_back(it_Mesh.Get()->GetLayout().Size);
    }

    graph.AddPass("Sandbox mesh readback", Trinity::FrameGraphPassType::Copy, [&l_Copies](Trinity::FrameGraphPassBuilder& builder)
    {
        for (const auto& [it_Mesh, it_Readback] : l_Copies)
        {
            builder.Read(it_Mesh, Trinity::RHI::ResourceState::CopySource);
            builder.Write(it_Readback, Trinity::RHI::ResourceState::CopyDestination);
        }
    }, [l_Copies, l_Sizes](const Trinity::FrameGraphContext& context)
    {
        for (std::size_t it_Copy = 0; it_Copy < l_Copies.size(); ++it_Copy)
        {
            context.GetCommands().CopyBuffer(context.GetBuffer(l_Copies[it_Copy].first), 0, context.GetBuffer(l_Copies[it_Copy].second), 0, l_Sizes[it_Copy]);
        }
    });
}

// Each mesh must hold what its file held, and its GPU buffer must read back as the cooked bytes
void SandboxLayer::CheckMeshReadbacks()
{
    TR_PROFILE_FUNCTION();

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    l_Device.WaitIdle();

    const Trinity::GraphicsAPI l_API = l_Device.GetInfo().API;
    ReadbackHash l_Hash("Meshes");
    std::string l_Wrong;
    std::uint64_t l_Vertices = 0;
    std::uint64_t l_Indices = 0;
    std::string l_Summary;
    for (std::size_t it_Mesh = 0; it_Mesh < m_TestMeshes.size() && l_Wrong.empty(); ++it_Mesh)
    {
        const TestMesh& l_Test = m_TestMeshes[it_Mesh];
        const Trinity::MeshAsset* l_Mesh = m_MeshRefs[it_Mesh].Get();
        const Trinity::Expected<Trinity::MeshFile, std::string> l_File = Trinity::ReadMeshFile(l_Test.Cooked);
        if (!l_File)
        {
            l_Wrong = std::format("{}'s cooked file does not read back: {}", l_Test.Name, l_File.GetError());

            break;
        }

        const std::vector<Trinity::Submesh> l_Submeshes(l_Mesh->GetSubmeshes().begin(), l_Mesh->GetSubmeshes().end());
        const bool l_Matches = l_Mesh->GetLayout() == l_File->Layout && l_Mesh->GetBounds() == l_File->Bounds && l_Submeshes == l_File->Submeshes;
        bool l_Bounds = l_Mesh->GetBounds() == GetPositionBounds(l_Test.Data, l_Test.Data.Indices);
        for (const Trinity::Submesh& it_Submesh : l_Submeshes)
        {
            l_Bounds = l_Bounds && it_Submesh.Bounds == GetPositionBounds(l_Test.Data, std::span(l_Test.Data.Indices).subspan(it_Submesh.FirstIndex, it_Submesh.IndexCount));
        }

        const std::span<const std::byte> l_Gpu = l_Device.GetMappedData(m_MeshReadbacks[it_Mesh]);
        if (l_API != Trinity::GraphicsAPI::None)
        {
            l_Hash.Add(l_Gpu);
        }

        const bool l_ReadBack = l_API == Trinity::GraphicsAPI::None || (l_Gpu.size() >= l_File->Data.size() && std::memcmp(l_Gpu.data(), l_File->Data.data(), l_File->Data.size()) == 0);
        const std::string l_Decoded = CompareMesh(l_Test.Data, l_File->Layout, l_API == Trinity::GraphicsAPI::None ? l_File->Data : l_Gpu);
        if (!l_Matches || !l_Bounds || !l_ReadBack || !l_Decoded.empty())
        {
            l_Wrong = std::format("{} {}", l_Test.Name, !l_Matches ? "loaded with a layout, bounds or submeshes other than its file's" : !l_Bounds ? "has bounds other than its positions'" : !l_ReadBack ? "read back from the GPU other than as cooked" : l_Decoded);

            break;
        }

        l_Vertices += l_File->Layout.VertexCount;
        l_Indices += l_File->Layout.IndexCount;
        l_Summary += std::format("{}{} with {} vertices, {}-bit indices and {} submesh(es)", l_Summary.empty() ? "" : ", ", l_Test.Name, l_File->Layout.VertexCount, Trinity::RHI::GetIndexSize(l_File->Layout.IndexFormat) * 8, l_Submeshes.size());
    }

    for (const Trinity::RHI::BufferHandle it_Readback : m_MeshReadbacks)
    {
        l_Device.DestroyBuffer(it_Readback);
    }

    m_MeshReadbacks.clear();

    if (!l_Wrong.empty())
    {
        TR_ERROR("Meshes: {}", l_Wrong);

        return;
    }

    TR_INFO("Meshes: {} loaded {} ({} vertices, {} indices), all {} as cooked", Trinity::ToString(l_API), l_Summary, l_Vertices, l_Indices, l_API == Trinity::GraphicsAPI::None ? "decoded" : "read back from the GPU");
}

// Meshes are acquired at random each frame. A quarter are released at once, cancelling their reads
void SandboxLayer::UpdateMeshChurn(std::uint64_t frame)
{
    std::erase_if(m_MeshChurn, [this, frame](const ChurnRef& churn)
    {
        if (churn.ReleaseFrame > frame)
        {
            return false;
        }

        m_MeshChurnFinished += churn.Ref.IsReady() ? 1 : 0;

        return true;
    });

    std::uniform_int_distribution<std::size_t> l_Mesh(0, m_TestMeshes.size() - 1);
    std::uniform_int_distribution<std::uint32_t> l_Lifetimes(0, c_MeshChurnMaxLifetime);
    for (std::uint32_t it_Acquire = 0; it_Acquire < c_MeshChurnPerFrame && m_MeshChurnLoads < c_MeshChurnLoads; ++it_Acquire)
    {
        const Trinity::UUID l_ID = m_TestMeshes[l_Mesh(m_MeshRandom)].ID;
        const std::uint32_t l_Lifetime = l_Lifetimes(m_MeshRandom);
        m_MeshChurnLoads += Trinity::AssetManager::GetState(l_ID) == Trinity::AssetState::None ? 1 : 0;
        if (l_Lifetime == 0)
        {
            const Trinity::AssetRef<Trinity::MeshAsset> l_Released(l_ID);

            continue;
        }

        m_MeshChurn.push_back({ Trinity::AssetRef<Trinity::MeshAsset>(l_ID), frame + l_Lifetime });
    }

    if (m_MeshChurnLoads >= c_MeshChurnLoads)
    {
        m_MeshChurn.clear();
        m_MeshPhase = MeshPhase::Settling;
        m_MeshPhaseFrame = frame;
    }
}

// Lets go of everything the mesh test held, and starts the sprites
void SandboxLayer::FinishMeshes()
{
    m_MeshChurn.clear();
    m_MeshRefs.clear();
    for (const Trinity::RHI::BufferHandle it_Readback : m_MeshReadbacks)
    {
        Trinity::Application::Get().GetDevice().DestroyBuffer(it_Readback);
    }

    m_MeshReadbacks.clear();
    m_MeshPhase = MeshPhase::Done;
    if (m_SpritesReady)
    {
        m_SpritePhase = SpritePhase::Loading;
        m_SpritePhaseFrame = Trinity::Application::Get().GetFrameCount();
    }
}

// 64 placeholder files give the registry 64 textures, and a memory source serves /cache
void SandboxLayer::CreateTestAssets()
{
    TR_PROFILE_FUNCTION();

    RemoveFiles(c_SpriteTestRoot);
    for (std::uint32_t it_Index = 0; it_Index < c_SpriteTextureCount; ++it_Index)
    {
        if (!Trinity::FileSystem::WriteText(std::format("{}/Sprite{:02}.png", c_SpriteTestRoot, it_Index), std::format("Sprite texture {}; the cooked KTX2 is made in memory", it_Index)))
        {
            TR_ERROR("Sprites: the source files under {} could not be written", c_SpriteTestRoot);

            return;
        }
    }

    if (!Trinity::FileSystem::WriteText(std::format("{}/{}", c_SpriteTestRoot, c_GreyTextureName), "A grey sRGB texture; the cooked KTX2 is made in memory") || !Trinity::FileSystem::WriteText(std::format("{}/{}", c_SpriteTestRoot, c_ModelName), "A model; its meshes are made in memory"))
    {
        TR_ERROR("Sprites: the source files under {} could not be written", c_SpriteTestRoot);

        return;
    }

    m_SpriteRegistry = Trinity::CreateScope<Trinity::AssetRegistry>(c_SpriteTestRoot);
    static_cast<void>(m_SpriteRegistry->Scan());

    Trinity::Scope<Trinity::MemorySource> l_Cache = Trinity::CreateScope<Trinity::MemorySource>("Sandbox sprite textures");
    for (std::uint32_t it_Index = 0; it_Index < c_SpriteTextureCount; ++it_Index)
    {
        const Trinity::AssetRecord* l_Record = m_SpriteRegistry->FindByPath(std::format("{}/Sprite{:02}.png", c_SpriteTestRoot, it_Index));
        if (l_Record == nullptr)
        {
            TR_ERROR("Sprites: the registry has no record for texture {}", it_Index);

            return;
        }

        const std::vector<std::uint8_t> l_Texels = MakeSpriteTexels(it_Index);
        const std::vector<std::byte> l_File = MakeSpriteKtx2(l_Texels, c_SpriteTextureSize, it_Index == 0, false);
        const std::string l_Path = Trinity::GetCookedTexturePath(l_Record->ID);
        static_cast<void>(l_Cache->AddFile(std::string_view(l_Path).substr(Trinity::Project::c_CacheMount.size() + 1), l_File));
        m_SpriteTextures.push_back(l_Record->ID);
    }

    const Trinity::AssetRecord* l_GreyRecord = m_SpriteRegistry->FindByPath(std::format("{}/{}", c_SpriteTestRoot, c_GreyTextureName));
    if (l_GreyRecord == nullptr)
    {
        TR_ERROR("Sprites: the registry has no record for the grey texture");

        return;
    }

    std::vector<std::uint8_t> l_GreyTexels(std::size_t{ c_SpriteTextureSize } * c_SpriteTextureSize * 4, c_GreyValue);
    for (std::size_t it_Alpha = 3; it_Alpha < l_GreyTexels.size(); it_Alpha += 4)
    {
        l_GreyTexels[it_Alpha] = 255;
    }

    const std::string l_GreyPath = Trinity::GetCookedTexturePath(l_GreyRecord->ID);
    static_cast<void>(l_Cache->AddFile(std::string_view(l_GreyPath).substr(Trinity::Project::c_CacheMount.size() + 1), MakeSpriteKtx2(l_GreyTexels, c_SpriteTextureSize, true, true)));
    m_GreyTexture = l_GreyRecord->ID;

    if (!AddTestMeshes(*l_Cache))
    {
        m_TestMeshes.clear();
    }

    if (!Trinity::FileSystem::Mount(Trinity::Project::c_CacheMount, std::move(l_Cache)))
    {
        TR_ERROR("Sprites: the textures could not be mounted at {}", Trinity::Project::c_CacheMount);

        return;
    }

    // Groups of ten: a root and nine children, so world transforms and hierarchy order both take part
    std::mt19937 l_Random(c_SpriteSeed);
    std::uniform_real_distribution<float> l_X(-75.0f, 75.0f);
    std::uniform_real_distribution<float> l_Y(-42.0f, 42.0f);
    std::uniform_real_distribution<float> l_Offset(-3.0f, 3.0f);
    std::uniform_real_distribution<float> l_Size(0.4f, 2.5f);
    std::uniform_real_distribution<float> l_Angle(0.0f, 2.0f * std::numbers::pi_v<float>);
    std::uniform_real_distribution<float> l_Tint(0.6f, 1.0f);
    std::uniform_int_distribution<std::uint32_t> l_Texture(0, c_SpriteTextureCount - 1);
    std::uniform_int_distribution<std::int32_t> l_Layer(0, 3);
    std::uniform_int_distribution<std::int32_t> l_Order(-5, 5);

    m_SpriteScene = Trinity::CreateScope<Trinity::Scene>();
    Trinity::Entity l_Camera = m_SpriteScene->CreateEntity("Camera");
    l_Camera.Add<Trinity::CameraComponent>().OrthographicSize = 90.0f;

    Trinity::Entity l_Group;
    for (std::uint32_t it_Sprite = 0; it_Sprite < c_SpriteCount; ++it_Sprite)
    {
        const bool l_Root = it_Sprite % c_SpriteGroupSize == 0;
        Trinity::Entity l_Entity = l_Root ? m_SpriteScene->CreateEntity("Sprite") : m_SpriteScene->CreateEntity("Sprite", l_Group);
        Trinity::TransformComponent& l_Transform = l_Entity.Get<Trinity::TransformComponent>();
        l_Transform.Position = l_Root ? glm::vec3(l_X(l_Random), l_Y(l_Random), 0.0f) : glm::vec3(l_Offset(l_Random), l_Offset(l_Random), 0.0f);
        l_Transform.Rotation = glm::angleAxis(l_Angle(l_Random), glm::vec3(0.0f, 0.0f, 1.0f));
        l_Transform.Scale = l_Root ? glm::vec3(l_Size(l_Random), l_Size(l_Random), 1.0f) : glm::vec3(1.0f);

        Trinity::SpriteRendererComponent& l_Sprite = l_Entity.Add<Trinity::SpriteRendererComponent>();
        l_Sprite.Texture = m_SpriteTextures[l_Texture(l_Random)];
        l_Sprite.Tint = glm::vec4(l_Tint(l_Random), l_Tint(l_Random), l_Tint(l_Random), 1.0f);
        l_Sprite.SortingLayer = l_Layer(l_Random);
        l_Sprite.OrderInLayer = l_Order(l_Random);
        l_Sprite.FlipX = it_Sprite % 3 == 0;

        if (l_Root)
        {
            l_Group = l_Entity;
        }
    }

    m_SpriteScene->UpdateWorldTransforms();

    // One unit is one pixel of the 128x128 readback target, centred on the origin
    m_SpriteReadbackScene = Trinity::CreateScope<Trinity::Scene>();
    Trinity::Scene& l_Scene = *m_SpriteReadbackScene;
    Trinity::CameraComponent& l_ReadbackCamera = l_Scene.CreateEntity("Camera").Add<Trinity::CameraComponent>();
    l_ReadbackCamera.OrthographicSize = static_cast<float>(c_SpriteReadbackSize);
    l_ReadbackCamera.ExposureEV100 = c_SpriteReadbackToneMapping.ExposureEV100;
    l_ReadbackCamera.Tonemap = c_SpriteReadbackToneMapping.Curve;

    const auto a_Sprite = [&l_Scene](std::string_view name, glm::vec2 position, glm::vec2 size, glm::vec4 tint, std::int32_t layer, std::int32_t order, Trinity::Entity parent = {})
    {
        Trinity::Entity l_Entity = parent ? l_Scene.CreateEntity(name, parent) : l_Scene.CreateEntity(name);
        l_Entity.Get<Trinity::TransformComponent>().Position = glm::vec3(position, 0.0f);
        l_Entity.Get<Trinity::TransformComponent>().Scale = glm::vec3(size, 1.0f);
        Trinity::SpriteRendererComponent& l_Sprite = l_Entity.Add<Trinity::SpriteRendererComponent>();
        l_Sprite.Tint = tint;
        l_Sprite.SortingLayer = layer;
        l_Sprite.OrderInLayer = order;

        return l_Entity;
    };

    static_cast<void>(a_Sprite("Red", { -32.0f, 32.0f }, { 40.0f, 40.0f }, { 1.0f, 0.0f, 0.0f, 1.0f }, 0, 0));
    static_cast<void>(a_Sprite("Green", { -20.0f, 20.0f }, { 40.0f, 40.0f }, { 0.0f, 1.0f, 0.0f, 1.0f }, 0, 1));
    static_cast<void>(a_Sprite("Blue below", { -10.0f, 10.0f }, { 40.0f, 40.0f }, { 0.0f, 0.0f, 1.0f, 1.0f }, -1, 9));
    static_cast<void>(a_Sprite("Half blue", { -20.0f, 46.0f }, { 6.0f, 6.0f }, { 0.0f, 0.0f, 1.0f, 0.5f }, 5, 0));

    // Created yellow first, then moved after cyan, so only hierarchy order puts yellow on top
    Trinity::Entity l_Yellow = a_Sprite("Yellow", { 30.0f, 30.0f }, { 30.0f, 30.0f }, { 1.0f, 1.0f, 0.0f, 1.0f }, 2, 0);
    Trinity::Entity l_Cyan = a_Sprite("Cyan", { 38.0f, 38.0f }, { 30.0f, 30.0f }, { 0.0f, 1.0f, 1.0f, 1.0f }, 2, 0);
    static_cast<void>(l_Scene.MoveBefore(l_Cyan, l_Yellow));

    Trinity::Entity l_Pivot = l_Scene.CreateEntity("Pivot");
    l_Pivot.Get<Trinity::TransformComponent>().Position = glm::vec3(30.0f, -30.0f, 0.0f);
    l_Pivot.Get<Trinity::TransformComponent>().Rotation = glm::angleAxis(std::numbers::pi_v<float> *0.25f, glm::vec3(0.0f, 0.0f, 1.0f));
    static_cast<void>(a_Sprite("Magenta bar", { 0.0f, 0.0f }, { 40.0f, 6.0f }, { 1.0f, 0.0f, 1.0f, 1.0f }, 0, 0, l_Pivot));

    Trinity::Entity l_Quadrants = a_Sprite("Quadrants", { -30.0f, -30.0f }, { 32.0f, 32.0f }, glm::vec4(1.0f), 0, 0);
    l_Quadrants.Get<Trinity::SpriteRendererComponent>().Texture = m_SpriteTextures[0];
    l_Quadrants.Get<Trinity::SpriteRendererComponent>().FlipX = true;

    Trinity::Entity l_Grey = a_Sprite("Grey", { -55.0f, -55.0f }, { 10.0f, 10.0f }, glm::vec4(1.0f), 0, 0);
    l_Grey.Get<Trinity::SpriteRendererComponent>().Texture = m_GreyTexture;

    l_Scene.UpdateWorldTransforms();

    Trinity::AssetManager::SetRegistry(m_SpriteRegistry.get());
    m_SpritesReady = true;
    m_MeshPhase = MeshPhase::Loading;
    m_MeshPhaseFrame = Trinity::Application::Get().GetFrameCount();
    if (m_TestMeshes.empty())
    {
        FinishMeshes();
    }
}

// Waits for every texture to load, reads a frame's readback, then watches Renderer memory
void SandboxLayer::UpdateSprites()
{
    // The readback passes went into a frame that has been submitted since
    if (m_SpritePhase == SpritePhase::Reading)
    {
        if (m_SpriteReadbackAdded)
        {
            CheckSpriteReadback();
            m_SpritePhase = SpritePhase::Running;
        }

        return;
    }

    if (m_SpritePhase != SpritePhase::Loading)
    {
        return;
    }

    // A texture that became ready this frame is uploaded before the graph runs, so it can be drawn
    const std::uint64_t l_Frame = Trinity::Application::Get().GetFrameCount();
    const auto a_Ready = [](Trinity::UUID id) { return Trinity::AssetManager::GetState(id) == Trinity::AssetState::Ready; };
    const bool l_Loaded = std::ranges::all_of(m_SpriteTextures, a_Ready) && a_Ready(m_GreyTexture);
    if (!l_Loaded)
    {
        if (l_Frame - m_SpritePhaseFrame > c_SpriteLoadTimeoutFrames)
        {
            TR_ERROR("Sprites: the {} textures and the grey one were not all loaded after {} frames", c_SpriteTextureCount, c_SpriteLoadTimeoutFrames);
            m_SpritePhase = SpritePhase::Running;
        }

        return;
    }

    TR_INFO("Sprites: {} textures and the grey one loaded in {} frame(s)", c_SpriteTextureCount, l_Frame - m_SpritePhaseFrame);

    Trinity::RHI::BufferDescription l_ReadbackDescription;
    l_ReadbackDescription.Size = Trinity::RHI::GetTextureCopyRowPitch(c_SpriteReadbackFormat, c_SpriteReadbackSize) * c_SpriteReadbackSize;
    l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
    l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
    l_ReadbackDescription.DebugName = "Sandbox sprite readback";

    m_SpriteReadback = Trinity::Application::Get().GetDevice().CreateBuffer(l_ReadbackDescription);
    if (!m_SpriteReadback)
    {
        TR_ERROR("Sprites: could not create the readback buffer");
        m_SpritePhase = SpritePhase::Running;

        return;
    }

    m_SpritePhase = SpritePhase::Reading;
}

// As the Renderer draws a frame: the scene, the tonemap pass with no curve, then a copy
void SandboxLayer::AddSpriteReadback(Trinity::FrameGraph& graph)
{
    m_SpriteReadbackAdded = true;

    const Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();
    const Trinity::RHI::Format l_SceneFormat = l_Renderer.GetSceneFormat();

    Trinity::RHI::TextureDescription l_SceneDescription;
    l_SceneDescription.Width = c_SpriteReadbackSize;
    l_SceneDescription.Height = c_SpriteReadbackSize;
    l_SceneDescription.TextureFormat = l_SceneFormat;
    l_SceneDescription.ClearColor = c_SpriteReadbackClear;

    Trinity::RHI::TextureDescription l_TargetDescription = l_SceneDescription;
    l_TargetDescription.TextureFormat = c_SpriteReadbackFormat;

    const std::uint64_t l_Size = Trinity::RHI::GetTextureCopyRowPitch(c_SpriteReadbackFormat, c_SpriteReadbackSize) * c_SpriteReadbackSize;
    const Trinity::FrameGraphTexture l_Scene = graph.CreateTexture("Sandbox sprite scene", l_SceneDescription);
    const Trinity::FrameGraphTexture l_Target = graph.CreateTexture("Sandbox sprite target", l_TargetDescription);
    const Trinity::FrameGraphBuffer l_Readback = graph.ImportBuffer("Sandbox sprite readback", m_SpriteReadback, l_Size, Trinity::RHI::ResourceState::CopyDestination, Trinity::RHI::ResourceState::CopyDestination);

    graph.AddPass("Sandbox sprites", Trinity::FrameGraphPassType::Raster, [l_Scene](Trinity::FrameGraphPassBuilder& builder) { builder.AddColorAttachment({ l_Scene, Trinity::RHI::LoadOp::Clear, c_SpriteReadbackClear }); }, [this, l_SceneFormat](const Trinity::FrameGraphContext& context)
    {
        Trinity::Renderer2D& l_Renderer2D = Trinity::Application::Get().GetRenderer().GetRenderer2D();
        m_SpriteReadbackDrawn = l_Renderer2D.DrawScene(context.GetCommands(), *m_SpriteReadbackScene, l_SceneFormat, c_SpriteReadbackSize, c_SpriteReadbackSize);
        m_SpriteReadbackStatistics = l_Renderer2D.GetStatistics();
    });

    l_Renderer.AddTonemapPass(graph, l_Scene, l_Target, c_SpriteReadbackToneMapping);

    graph.AddPass("Sandbox sprite copy", Trinity::FrameGraphPassType::Copy, [l_Target, l_Readback](Trinity::FrameGraphPassBuilder& builder)
    {
        builder.Read(l_Target, Trinity::RHI::ResourceState::CopySource);
        builder.Write(l_Readback, Trinity::RHI::ResourceState::CopyDestination);
    }, [l_Target, l_Readback](const Trinity::FrameGraphContext& context)
    {
        context.GetCommands().CopyTextureToBuffer(context.GetTexture(l_Target), 0, 0, context.GetBuffer(l_Readback), 0);
    });
}

// Probes inside each sprite, chosen so a wrong sort, transform, flip, filter or blend changes one
void SandboxLayer::CheckSpriteReadback()
{
    TR_PROFILE_FUNCTION();

    struct Probe
    {
        std::string_view Name;
        glm::vec2 Position;
        std::array<std::uint8_t, 3> Expected;
        std::int32_t Tolerance = 2;
    };

    constexpr std::array<Probe, 17> c_Probes
    { {
        { "red alone", { -48.0f, 48.0f }, { 255, 0, 0 } },
        { "green over red, order 1 over 0", { -26.0f, 26.0f }, { 0, 255, 0 } },
        { "blue alone on layer -1", { 5.0f, 15.0f }, { 0, 0, 255 } },
        { "green over blue, layer 0 over -1 despite order 9", { -15.0f, 15.0f }, { 0, 255, 0 } },
        { "half-transparent blue over red, blended in linear light", { -20.0f, 46.0f }, { 187, 0, 188 }, 3 },
        { "yellow over cyan, later in hierarchy order", { 35.0f, 35.0f }, { 255, 255, 0 } },
        { "cyan alone", { 50.0f, 50.0f }, { 0, 255, 255 } },
        { "yellow alone", { 20.0f, 20.0f }, { 255, 255, 0 } },
        { "bar along its parent's 45 degree turn", { 37.0f, -23.0f }, { 255, 0, 255 } },
        { "outside the turned bar", { 40.0f, -30.0f }, { 0, 0, 0 } },
        { "flipped top left shows green", { -38.0f, -22.0f }, { 0, 255, 0 } },
        { "flipped top right shows red", { -22.0f, -22.0f }, { 255, 0, 0 } },
        { "flipped bottom left shows yellow", { -38.0f, -38.0f }, { 255, 255, 0 } },
        { "flipped bottom right shows blue", { -22.0f, -38.0f }, { 0, 0, 255 } },
        { "a quarter texel from the edge, nearest filtering keeps green unmixed", { -30.5f, -22.0f }, { 0, 255, 0 } },
        { "background", { 55.0f, -55.0f }, { 0, 0, 0 } },
        { "a mid-grey sRGB texture comes back as it went in", { -55.0f, -55.0f }, { c_GreyValue, c_GreyValue, c_GreyValue }, 0 }
    } };

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    l_Device.WaitIdle();

    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(c_SpriteReadbackFormat, c_SpriteReadbackSize);
    const bool l_Drawn = m_SpriteReadbackDrawn;
    const Trinity::Renderer2D::Statistics l_Statistics = m_SpriteReadbackStatistics;

    // The null device draws nothing, so only a GPU's readback has pixels to check
    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();
    const std::span<const std::byte> l_Data = l_Device.GetMappedData(m_SpriteReadback);
    const bool l_Check = l_Info.API != Trinity::GraphicsAPI::None && l_Data.size() == l_RowPitch * c_SpriteReadbackSize;

    std::string l_Wrong;
    for (const Probe& it_Probe : c_Probes)
    {
        const std::uint32_t l_PixelX = static_cast<std::uint32_t>(std::floor(it_Probe.Position.x + static_cast<float>(c_SpriteReadbackSize / 2)));
        const std::uint32_t l_PixelY = static_cast<std::uint32_t>(std::floor(static_cast<float>(c_SpriteReadbackSize / 2) - it_Probe.Position.y));
        if (!l_Check)
        {
            continue;
        }

        const std::byte* l_Pixel = l_Data.data() + static_cast<std::size_t>(l_PixelY * l_RowPitch + l_PixelX * 4);
        bool l_Matches = true;
        for (std::size_t it_Channel = 0; it_Channel < 3; ++it_Channel)
        {
            l_Matches = l_Matches && std::abs(std::to_integer<std::int32_t>(l_Pixel[it_Channel]) - static_cast<std::int32_t>(it_Probe.Expected[it_Channel])) <= it_Probe.Tolerance;
        }

        if (!l_Matches)
        {
            l_Wrong += std::format("{}{} at ({}, {}) is ({}, {}, {}) where ({}, {}, {}) was expected", l_Wrong.empty() ? "" : "; ", it_Probe.Name, l_PixelX, l_PixelY, std::to_integer<std::uint32_t>(l_Pixel[0]), std::to_integer<std::uint32_t>(l_Pixel[1]), std::to_integer<std::uint32_t>(l_Pixel[2]), it_Probe.Expected[0], it_Probe.Expected[1], it_Probe.Expected[2]);
        }
    }

    ReadbackHash l_Hash("Sprites");
    if (l_Check)
    {
        l_Hash.AddRows(l_Data, l_RowPitch, std::uint64_t{ c_SpriteReadbackSize } * 4, c_SpriteReadbackSize);
    }

    l_Device.DestroyBuffer(m_SpriteReadback);
    m_SpriteReadback = {};

    if (!l_Drawn || l_Statistics.Sprites != 9 || l_Statistics.DrawCalls != (l_Info.API != Trinity::GraphicsAPI::None ? 1u : l_Statistics.DrawCalls))
    {
        TR_ERROR("Sprites: the readback scene drew {} sprite(s) in {} draw call(s){}", l_Statistics.Sprites, l_Statistics.DrawCalls, l_Drawn ? "" : ", without finding its camera");

        return;
    }

    if (!l_Wrong.empty())
    {
        TR_ERROR("Sprites: the readback differs: {}", l_Wrong);

        return;
    }

    TR_INFO("Sprites: {} drew 9 sprites in one draw call{}", Trinity::ToString(l_Info.API), l_Check ? std::format(", and all {} probes hold, hash 0x{:016x}", c_Probes.size(), l_Hash.Get()) : "");
}

// Whether Renderer memory moved between c_SpriteCheckFrame and c_SpriteReportFrame
void SandboxLayer::ReportSprites()
{
    if (m_SpriteReported)
    {
        return;
    }

    m_SpriteReported = true;
    if (m_SpriteFrames > 0)
    {
        if (m_SpriteFrames >= c_SpriteCheckFrame && m_SpriteBytesLast != m_SpriteBytesAtCheck)
        {
            TR_ERROR("Sprites: Renderer went from {} at sprite frame {} to {} at frame {}", Trinity::Memory::FormatBytes(m_SpriteBytesAtCheck), c_SpriteCheckFrame, Trinity::Memory::FormatBytes(m_SpriteBytesLast), m_SpriteFrames);
        }
        else
        {
            TR_INFO("Sprites: drew {} sprites from {} textures in each of {} frame(s){}", c_SpriteCount, c_SpriteTextureCount, m_SpriteFrames, m_SpriteFrames >= c_SpriteCheckFrame ? std::format(", and Renderer held {} at sprite frame {} and {} at the last", Trinity::Memory::FormatBytes(m_SpriteBytesAtCheck), c_SpriteCheckFrame, Trinity::Memory::FormatBytes(m_SpriteBytesLast)) : "");
        }
    }

    if (m_SpriteBadFrames != 0)
    {
        TR_ERROR("Sprites: {} frame(s) did not draw all {} sprites in one draw call", m_SpriteBadFrames, c_SpriteCount);
    }
}

// After the Renderer's graph check: the document is drawn, copied out a frame on, then read back
void SandboxLayer::UpdateGameUI()
{
    Trinity::Application& l_Application = Trinity::Application::Get();
    Trinity::GameUI* l_UI = l_Application.GetGameUI();
    switch (m_UIPhase)
    {
        case UIPhase::Idle:
        {
            if (!m_GraphChecked || !m_SpritesReady || l_UI == nullptr)
            {
                return;
            }

            m_UIPhase = UIPhase::Done;
            if (!Trinity::FileSystem::WriteText(c_UIProbePath, c_UIProbeDocument))
            {
                TR_ERROR("Game UI: the reference document could not be written to {}", c_UIProbePath);

                return;
            }

            Trinity::RHI::BufferDescription l_ReadbackDescription;
            l_ReadbackDescription.Size = Trinity::RHI::GetTextureCopyRowPitch(l_Application.GetRenderer().GetDisplayFormat(), c_UIProbeSize) * c_UIProbeSize;
            l_ReadbackDescription.Usage = Trinity::RHI::BufferUsage::CopyDestination;
            l_ReadbackDescription.Memory = Trinity::RHI::MemoryType::Readback;
            l_ReadbackDescription.DebugName = "Sandbox UI readback";

            m_UIReadback = l_Application.GetDevice().CreateBuffer(l_ReadbackDescription);
            m_UIView = l_Application.GetRenderer().CreateView(c_UIProbeSize, c_UIProbeSize);
            m_UIDocument = l_UI->LoadDocument(c_UIProbePath, m_UIView);
            if (!m_UIReadback || m_UIDocument == Trinity::GameUI::c_NoDocument)
            {
                TR_ERROR("Game UI: the reference document could not be loaded, or its readback made");
                EndGameUI();

                return;
            }

            m_UIPhase = UIPhase::Drawing;

            return;
        }
        case UIPhase::Drawing:
        {
            m_UICommands = l_UI != nullptr ? l_UI->GetStatistics().Commands : 0;
            m_UIPhase = UIPhase::Copying;

            return;
        }
        case UIPhase::Reading:
        {
            CheckGameUI();
            EndGameUI();
            m_UIPhase = UIPhase::Done;

            return;
        }
        default:
        {
            return;
        }
    }
}

// Probes chosen so a wrong blend, encoding, scissor, orientation or clip mask changes one of them
void SandboxLayer::CheckGameUI()
{
    TR_PROFILE_FUNCTION();

    struct Probe
    {
        std::string_view Name;
        std::uint32_t X = 0;
        std::uint32_t Y = 0;
        std::array<std::uint8_t, 3> Expected;
    };

    constexpr std::array<Probe, 16> c_Probes
    { {
        { "the border's left edge", 6, 46,{ 255, 0, 0 } },
        { "the border's right edge", 34, 46,{ 255, 0, 0 } },
        { "inside the border", 20, 46,{ 0, 0, 255 } },
        { "the image's top left quadrant", 48, 38,{ 255, 0, 0 } },
        { "the image's top right quadrant", 64, 38,{ 0, 255, 0 } },
        { "the image's bottom left quadrant", 48, 54,{ 0, 0, 255 } },
        { "the image's bottom right quadrant", 64, 54,{ 255, 255, 0 } },
        { "an sRGB image's mid grey", 84, 38,{ c_GreyValue, c_GreyValue, c_GreyValue } },
        { "half-transparent white over black, blended as the display shows it", 104, 38,{ 128, 128, 128 } },
        { "inside the clipped box", 86, 66,{ 0, 255, 0 } },
        { "where the clipped box's child would reach", 106, 66,{ 0, 0, 0 } },
        { "the turned box's centre", 36, 96,{ 255, 0, 255 } },
        { "above the box as laid out, inside it turned", 36, 76,{ 255, 0, 255 } },
        { "the box's corner as laid out, outside it turned", 22, 82,{ 0, 0, 0 } },
        { "where the turned box's child would reach", 56, 116,{ 0, 0, 0 } },
        { "the background", 120, 120,{ 0, 0, 0 } }
    } };

    // The block glyph at 24 pixels lights well over this many of the text's corner
    constexpr std::uint32_t c_TextWidth = 30;
    constexpr std::uint32_t c_TextHeight = 28;
    constexpr std::uint32_t c_TextPixels = 100;

    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    l_Device.WaitIdle();

    const Trinity::RHI::DeviceInfo& l_Info = l_Device.GetInfo();
    const std::uint64_t l_RowPitch = Trinity::RHI::GetTextureCopyRowPitch(Trinity::Application::Get().GetRenderer().GetDisplayFormat(), c_UIProbeSize);
    const std::span<const std::byte> l_Data = l_Device.GetMappedData(m_UIReadback);
    if (l_Info.API == Trinity::GraphicsAPI::None || l_Data.size() != l_RowPitch * c_UIProbeSize)
    {
        TR_INFO("Game UI: {} laid out the reference document into {} draw command(s)", Trinity::ToString(l_Info.API), m_UICommands);

        return;
    }

    ReadbackHash l_Hash("Game UI");
    l_Hash.AddRows(l_Data, l_RowPitch, std::uint64_t{ c_UIProbeSize } * 4, c_UIProbeSize);

    const auto a_Channel = [&l_Data, l_RowPitch](std::uint32_t x, std::uint32_t y, std::size_t channel) { return std::to_integer<std::int32_t>(l_Data[static_cast<std::size_t>(y * l_RowPitch + x * 4 + channel)]); };

    std::string l_Wrong;
    for (const Probe& it_Probe : c_Probes)
    {
        bool l_Matches = true;
        for (std::size_t it_Channel = 0; it_Channel < 3; ++it_Channel)
        {
            l_Matches = l_Matches && std::abs(a_Channel(it_Probe.X, it_Probe.Y, it_Channel) - static_cast<std::int32_t>(it_Probe.Expected[it_Channel])) <= 1;
        }

        if (!l_Matches)
        {
            l_Wrong += std::format("{}{} at ({}, {}) is ({}, {}, {}) where ({}, {}, {}) was expected", l_Wrong.empty() ? "" : "; ", it_Probe.Name, it_Probe.X, it_Probe.Y, a_Channel(it_Probe.X, it_Probe.Y, 0), a_Channel(it_Probe.X, it_Probe.Y, 1), a_Channel(it_Probe.X, it_Probe.Y, 2), it_Probe.Expected[0], it_Probe.Expected[1], it_Probe.Expected[2]);
        }
    }

    std::uint32_t l_TextPixels = 0;
    for (std::uint32_t it_Y = 0; it_Y < c_TextHeight; ++it_Y)
    {
        for (std::uint32_t it_X = 0; it_X < c_TextWidth; ++it_X)
        {
            l_TextPixels += a_Channel(it_X, it_Y, 0) >= 254 && a_Channel(it_X, it_Y, 1) >= 254 && a_Channel(it_X, it_Y, 2) >= 254 ? 1 : 0;
        }
    }

    if (l_TextPixels < c_TextPixels)
    {
        l_Wrong += std::format("{}the text lit {} white pixel(s) where at least {} were expected", l_Wrong.empty() ? "" : "; ", l_TextPixels, c_TextPixels);
    }

    if (!l_Wrong.empty())
    {
        TR_ERROR("Game UI: the reference document differs: {}", l_Wrong);

        return;
    }

    TR_INFO("Game UI: {} drew {} command(s), {} probes hold, {} text pixels, hash 0x{:016x}", Trinity::ToString(l_Info.API), m_UICommands, c_Probes.size(), l_TextPixels, l_Hash.Get());
}

void SandboxLayer::EndGameUI()
{
    Trinity::Application& l_Application = Trinity::Application::Get();
    if (Trinity::GameUI* l_UI = l_Application.GetGameUI(); l_UI != nullptr && m_UIDocument != Trinity::GameUI::c_NoDocument)
    {
        l_UI->UnloadDocument(m_UIDocument);
    }

    if (m_UIView != Trinity::Renderer::c_MainView)
    {
        l_Application.GetRenderer().DestroyView(m_UIView);
    }

    l_Application.GetDevice().DestroyBuffer(m_UIReadback);
    m_UIDocument = Trinity::GameUI::c_NoDocument;
    m_UIView = Trinity::Renderer::c_MainView;
    m_UIReadback = {};
}

void SandboxLayer::DestroyTestAssets()
{
    m_MeshChurn.clear();
    m_MeshRefs.clear();
    for (const Trinity::RHI::BufferHandle it_Readback : m_MeshReadbacks)
    {
        Trinity::Application::Get().GetDevice().DestroyBuffer(it_Readback);
    }

    m_MeshReadbacks.clear();
    if (m_SpritePhase == SpritePhase::Running)
    {
        ReportSprites();
    }

    if (m_SpriteRegistry)
    {
        Trinity::AssetManager::SetRegistry(nullptr);
    }

    if (m_SpriteRegistry)
    {
        static_cast<void>(Trinity::FileSystem::Unmount(Trinity::Project::c_CacheMount));
    }

    Trinity::Application::Get().GetDevice().DestroyBuffer(m_SpriteReadback);
    m_SpriteReadback = {};
    m_SpriteScene.reset();
    m_SpriteReadbackScene.reset();
    m_SpriteRegistry.reset();
    m_SpritePhase = SpritePhase::Idle;
}

// RasterTest's pipeline for the headset images' format, when XR found a headset
void SandboxLayer::CreateHeadsetMarkers()
{
    const Trinity::XRInfo& l_XR = Trinity::Application::Get().GetXRInfo();
    if (!l_XR.Available || l_XR.Format == Trinity::RHI::Format::Unknown)
    {
        return;
    }

    m_XRPhase = XRPhase::Waiting;
    Trinity::RHI::Device& l_Device = Trinity::Application::Get().GetDevice();
    const std::string_view l_Extension = l_Device.GetInfo().API == Trinity::GraphicsAPI::D3D12 ? "dxil" : "spv";
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_VertexShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.VertexMain.{}", l_Extension));
    const Trinity::Expected<Trinity::FileBuffer, Trinity::FileError> l_PixelShader = Trinity::FileSystem::ReadFile(std::format("/engine/shaders/RasterTest.PixelMain.{}", l_Extension));
    if (!l_VertexShader || !l_PixelShader)
    {
        TR_ERROR("XR eyes: the RasterTest {} shaders could not be read from /engine/shaders", l_Extension);

        return;
    }

    const std::array<Trinity::RHI::Format, 1> l_ColorFormats{ l_XR.Format };
    Trinity::RHI::GraphicsPipelineDescription l_Description;
    l_Description.VertexShader = { *l_VertexShader, "VertexMain" };
    l_Description.PixelShader = { *l_PixelShader, "PixelMain" };
    l_Description.ColorFormats = l_ColorFormats;
    l_Description.Cull = Trinity::RHI::CullMode::None;
    l_Description.DebugName = "Sandbox headset marker";
    m_MarkerPipeline = l_Device.CreateGraphicsPipeline(l_Description);
    if (!m_MarkerPipeline)
    {
        TR_ERROR("XR eyes: the marker pipeline could not be created for {}", Trinity::RHI::ToString(l_XR.Format));
    }
}

// Built-in meshes only, so the room needs no assets. Nothing casts a shadow, which keeps it cheap
// on a software GPU. Fixed UUIDs, so it is drawn the same on every run
void SandboxLayer::CreateHeadsetRoom()
{
    if (m_XRPhase == XRPhase::Off)
    {
        return;
    }

    m_XRRoom = Trinity::CreateScope<Trinity::Scene>();
    std::uint64_t l_NextID = 1;
    const auto a_Add = [this, &l_NextID](Trinity::BuiltInMesh mesh, const glm::vec3& position, const glm::vec3& scale)
    {
        Trinity::Entity l_Entity = m_XRRoom->CreateEntityWithUUID(Trinity::UUID(l_NextID++));
        Trinity::TransformComponent& l_Transform = l_Entity.Get<Trinity::TransformComponent>();
        l_Transform.Position = position;
        l_Transform.Scale = scale;
        Trinity::MeshRendererComponent& l_Renderer = l_Entity.Add<Trinity::MeshRendererComponent>();
        l_Renderer.Mesh = Trinity::GetBuiltInMeshID(mesh);
        l_Renderer.CastShadows = false;
    };

    const float l_Half = static_cast<float>(c_XRGridLines - 1) * 0.5f;
    for (std::int32_t it_Line = 0; it_Line < c_XRGridLines; ++it_Line)
    {
        const float l_Offset = static_cast<float>(it_Line) - l_Half;
        a_Add(Trinity::BuiltInMesh::Cube, { l_Offset, c_XRFloor, -l_Half }, { 0.02f, 0.01f, 2.0f * l_Half });
        a_Add(Trinity::BuiltInMesh::Cube, { 0.0f, c_XRFloor, l_Offset - l_Half }, { 2.0f * l_Half, 0.01f, 0.02f });
    }

    a_Add(Trinity::BuiltInMesh::Cube, c_XRCube, glm::vec3(1.0f));
    a_Add(Trinity::BuiltInMesh::Sphere, c_XRNearSphere, glm::vec3(c_XRNearSphereSize));
    a_Add(Trinity::BuiltInMesh::Cube, c_XRFarBlock, c_XRFarBlockSize);
    m_XRRoomMeshes = { Trinity::AssetRef<Trinity::MeshAsset>(Trinity::GetBuiltInMeshID(Trinity::BuiltInMesh::Cube)), Trinity::AssetRef<Trinity::MeshAsset>(Trinity::GetBuiltInMeshID(Trinity::BuiltInMesh::Sphere)) };
}

// To each eye's view while the headset draws, with the headset's space where the room's starts
void SandboxLayer::SubmitHeadsetRoom()
{
    Trinity::Renderer& l_Renderer = Trinity::Application::Get().GetRenderer();
    const std::span<const Trinity::ViewID> l_Eyes = l_Renderer.GetHeadsetViews();
    if (!m_XRRoom || l_Eyes.empty())
    {
        return;
    }

    m_XRRoom->UpdateWorldTransforms();
    for (std::uint32_t it_Eye = 0; it_Eye < l_Eyes.size(); ++it_Eye)
    {
        l_Renderer.SubmitScene(*m_XRRoom, l_Renderer.GetHeadsetRenderView(it_Eye, glm::mat4(1.0f), c_XRNear), {}, l_Eyes[it_Eye]);
    }
}

// Once focused: the eyes read back, then the session made again and again. The other checks wait
bool SandboxLayer::UpdateXR(Trinity::Timestep timestep)
{
    if (m_XRPhase == XRPhase::Off || m_XRPhase == XRPhase::Done)
    {
        return false;
    }

    Trinity::Application& l_Application = Trinity::Application::Get();
    Trinity::Renderer& l_Renderer = l_Application.GetRenderer();
    const Trinity::XRSessionState l_State = l_Application.GetXRSessionState();
    const bool l_Focused = l_State == Trinity::XRSessionState::Focused;
    const std::uint64_t l_Frames = l_Application.GetFrameCount() - m_XRPhaseFrame;
    m_XRSeconds += timestep.GetSeconds();
    m_XRStateSeconds = l_State == m_XRState ? m_XRStateSeconds + timestep.GetSeconds() : 0.0f;
    m_XRState = l_State;
    const bool l_TimedOut = m_XRSeconds > c_XRTimeoutSeconds;
    const auto a_Enter = [this, &l_Application](XRPhase phase)
    {
        m_XRPhase = phase;
        m_XRPhaseFrame = l_Application.GetFrameCount();
        m_XRSeconds = 0.0f;
        m_XRStateSeconds = 0.0f;
    };

    switch (m_XRPhase)
    {
        case XRPhase::Waiting:
        {
            const bool l_RoomReady = std::ranges::all_of(m_XRRoomMeshes, [](const Trinity::AssetRef<Trinity::MeshAsset>& mesh) { return mesh.IsReady(); });
            if (l_Focused && l_RoomReady && m_XRSeconds >= c_XRStartSeconds)
            {
                l_Renderer.RequestHeadsetCapture();
                a_Enter(XRPhase::Capturing);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR checks: no focused session and room after {:.0f} s, so they are left out", c_XRTimeoutSeconds);
                EndXRChecks();
            }

            break;
        }
        case XRPhase::Capturing:
        {
            for (std::uint32_t it_Eye = 0; it_Eye < m_XRCaptures.size(); ++it_Eye)
            {
                if (!m_XRCaptures[it_Eye])
                {
                    m_XRCaptures[it_Eye] = l_Renderer.TakeHeadsetCapture(it_Eye);
                }
            }

            if (std::ranges::all_of(m_XRCaptures, [](const std::optional<Trinity::ViewCapture>& capture) { return capture.has_value(); }))
            {
                CheckHeadsetCapture();
                a_Enter(XRPhase::Settling);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR eyes: no capture of the eyes came back after {:.0f} s", c_XRTimeoutSeconds);
                EndXRChecks();
            }

            break;
        }
        case XRPhase::Settling:
        {
            if (l_Frames >= c_XRSettleFrames)
            {
                m_XRRestarts = 1;
                static_cast<void>(l_Application.RestartXRSession());
                a_Enter(XRPhase::Restarting);
            }

            break;
        }
        case XRPhase::Restarting:
        {
            if (l_Focused && l_Frames >= c_XRSettleFrames && m_XRStateSeconds >= c_XRSettleSeconds)
            {
                if (m_XRRestarts == c_XRWarmUpRestarts)
                {
                    m_XRCounts = TakeXRCounts();
                }
                else if (m_XRRestarts == c_XRWarmUpRestarts + c_XRRestartCount)
                {
                    CheckXRCounts();
                    m_XRMenuShown = l_Application.GetXRFrameStats().Shown;
                    if (l_Application.SimulateXR(Trinity::XRSimulation::OpenMenu))
                    {
                        a_Enter(XRPhase::Menu);
                    }
                    else
                    {
                        EndXRChecks();
                    }

                    break;
                }

                ++m_XRRestarts;
                static_cast<void>(l_Application.RestartXRSession());
                a_Enter(XRPhase::Restarting);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR cycles: the session was not focused again after restart {} of {}", m_XRRestarts, c_XRRestartCount);
                EndXRChecks();
            }

            break;
        }
        // Under the menu the frames are still shown, and once it closes the session is focused again
        case XRPhase::Menu:
        {
            if (l_State == Trinity::XRSessionState::Visible && m_XRStateSeconds >= c_XRSettleSeconds)
            {
                m_XRMenuShown = l_Application.GetXRFrameStats().Shown - m_XRMenuShown;
                static_cast<void>(l_Application.SimulateXR(Trinity::XRSimulation::CloseMenu));
                a_Enter(XRPhase::MenuClosing);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR states: the session was not Visible under the menu after {:.0f} s", c_XRTimeoutSeconds);
                EndXRChecks();
            }

            break;
        }
        case XRPhase::MenuClosing:
        {
            if (l_Focused && m_XRStateSeconds >= c_XRSettleSeconds)
            {
                m_XRSleepFrame = 0;
                static_cast<void>(l_Application.SimulateXR(Trinity::XRSimulation::Sleep));
                a_Enter(XRPhase::Sleeping);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR states: the session was not focused after the menu closed");
                EndXRChecks();
            }

            break;
        }
        // Asleep, the session stops and the window paces the frames, of which the headset begins none
        case XRPhase::Sleeping:
        {
            if (l_State == Trinity::XRSessionState::Idle && m_XRSleepFrame == 0)
            {
                m_XRSleepFrame = l_Application.GetFrameCount();
                m_XRSleepBegun = l_Application.GetXRFrameStats().Begun;
            }
            else if (l_State == Trinity::XRSessionState::Idle && m_XRStateSeconds >= c_XRSettleSeconds)
            {
                m_XRAsleepFrames = l_Application.GetFrameCount() - m_XRSleepFrame;
                m_XRAsleepBegun = l_Application.GetXRFrameStats().Begun - m_XRSleepBegun;
                static_cast<void>(l_Application.SimulateXR(Trinity::XRSimulation::Wake));
                a_Enter(XRPhase::Waking);
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR states: the session was not Idle after {:.0f} s asleep", c_XRTimeoutSeconds);
                EndXRChecks();
            }

            break;
        }
        case XRPhase::Waking:
        {
            if (l_Focused && m_XRStateSeconds >= c_XRSettleSeconds)
            {
                CheckXRStates();
                EndXRChecks();
            }
            else if (l_TimedOut)
            {
                TR_ERROR("XR states: the session was not focused after the headset woke");
                EndXRChecks();
            }

            break;
        }
        default:
        {
            break;
        }
    }

    return m_XRPhase != XRPhase::Done;
}

// Each eye shows the room, holds its own marker and not the other's, then both are hashed in turn
void SandboxLayer::CheckHeadsetCapture()
{
    const Trinity::XRInfo& l_XR = Trinity::Application::Get().GetXRInfo();
    const bool l_Bgra = l_XR.Format == Trinity::RHI::Format::BGRA8Unorm || l_XR.Format == Trinity::RHI::Format::BGRA8Srgb;
    const auto a_Read = [l_Bgra](const Trinity::ViewCapture& capture, glm::vec2 probe)
    {
        const std::uint32_t l_X = std::min(static_cast<std::uint32_t>((probe.x + 1.0f) * 0.5f * static_cast<float>(capture.Width)), capture.Width - 1);
        const std::uint32_t l_Y = std::min(static_cast<std::uint32_t>((1.0f - probe.y) * 0.5f * static_cast<float>(capture.Height)), capture.Height - 1);
        const std::size_t l_Offset = (static_cast<std::size_t>(l_Y) * capture.Width + l_X) * 4;
        const std::array<std::uint8_t, 3> l_Texel{ std::to_integer<std::uint8_t>(capture.Pixels[l_Offset]), std::to_integer<std::uint8_t>(capture.Pixels[l_Offset + 1]), std::to_integer<std::uint8_t>(capture.Pixels[l_Offset + 2]) };

        return l_Bgra ? std::array<std::uint8_t, 3>{ l_Texel[2], l_Texel[1], l_Texel[0] } : l_Texel;
    };

    std::string l_Failed;
    ReadbackHash l_Hash("XR eyes");
    for (std::uint32_t it_Eye = 0; it_Eye < m_XRCaptures.size(); ++it_Eye)
    {
        const Trinity::ViewCapture& l_Capture = *m_XRCaptures[it_Eye];
        if (Trinity::RHI::GetFormatSize(l_XR.Format) != 4 || l_Capture.Pixels.size() < std::size_t{ l_Capture.Width } * l_Capture.Height * 4)
        {
            l_Failed += std::format("{}eye {} came back as {} bytes", l_Failed.empty() ? "" : "; ", it_Eye, l_Capture.Pixels.size());

            continue;
        }

        for (std::uint32_t it_Marker = 0; it_Marker < c_HeadsetMarkers.size(); ++it_Marker)
        {
            const std::array<std::uint8_t, 3> l_Texel = a_Read(l_Capture, c_HeadsetMarkers[it_Marker].Probe);
            if ((l_Texel == c_HeadsetMarkers[it_Marker].Expected) != (it_Marker == it_Eye))
            {
                l_Failed += std::format("{}eye {} has {},{},{} where marker {} {}", l_Failed.empty() ? "" : "; ", it_Eye, l_Texel[0], l_Texel[1], l_Texel[2], it_Marker, it_Marker == it_Eye ? "belongs" : "does not");
            }
        }

        // Every 16th texel's colour, as 24 bits
        std::vector<std::uint32_t> l_Colours;
        for (std::size_t it_Offset = 0; it_Offset + 3 < l_Capture.Pixels.size(); it_Offset += 64)
        {
            l_Colours.push_back(std::to_integer<std::uint32_t>(l_Capture.Pixels[it_Offset]) | std::to_integer<std::uint32_t>(l_Capture.Pixels[it_Offset + 1]) << 8 | std::to_integer<std::uint32_t>(l_Capture.Pixels[it_Offset + 2]) << 16);
        }

        std::ranges::sort(l_Colours);
        const std::size_t l_Distinct = static_cast<std::size_t>(std::distance(l_Colours.begin(), std::unique(l_Colours.begin(), l_Colours.end())));
        if (l_Distinct < c_XRRoomColours)
        {
            l_Failed += std::format("{}eye {} shows {} colour(s), not the room", l_Failed.empty() ? "" : "; ", it_Eye, l_Distinct);
        }

        l_Hash.Add(l_Capture.Pixels);
    }

    const Trinity::ViewCapture& l_First = *m_XRCaptures.front();
    const std::string_view l_API = Trinity::ToString(Trinity::Application::Get().GetDevice().GetInfo().API);
    if (l_Failed.empty())
    {
        TR_INFO("XR eyes: {} drew the room at {}x{} {}, each eye marked, hash 0x{:016x}", l_API, l_First.Width, l_First.Height, Trinity::RHI::ToString(l_XR.Format), l_Hash.Get());
    }
    else
    {
        TR_ERROR("XR eyes: {}", l_Failed);
    }

    m_XRCaptures = {};
}

SandboxLayer::XRCounts SandboxLayer::TakeXRCounts() const
{
    XRCounts l_Counts{ Trinity::Application::Get().GetDevice().GetCounts(), Trinity::Process::GetOpenHandleCount(), {} };
    for (std::size_t it_Tag = 0; it_Tag < l_Counts.Tags.size(); ++it_Tag)
    {
        l_Counts.Tags[it_Tag] = Trinity::Memory::GetStats(static_cast<Trinity::MemoryTag>(it_Tag));
    }

    return l_Counts;
}

// Every count as it was after the warm-up restarts, or each one that is not. A real runtime's own
// handles are counted with the engine's, so a change there is only a warning
void SandboxLayer::CheckXRCounts()
{
    const Trinity::XRInfo& l_XR = Trinity::Application::Get().GetXRInfo();
    const XRCounts l_After = TakeXRCounts();
    const Trinity::RHI::DeviceCounts& l_Device = l_After.Device;
    const std::uint32_t l_Handles = l_After.Handles;
    const Trinity::RHI::DeviceCounts& l_Before = m_XRCounts.Device;

    std::string l_Changed;
    const auto a_Compare = [&l_Changed](std::string_view name, std::uint64_t before, std::uint64_t after)
    {
        if (before != after)
        {
            l_Changed += std::format("{}{} {} -> {}", l_Changed.empty() ? "" : ", ", name, before, after);
        }
    };

    a_Compare("buffers", l_Before.Buffers, l_Device.Buffers);
    a_Compare("textures", l_Before.Textures, l_Device.Textures);
    a_Compare("pipelines", l_Before.Pipelines, l_Device.Pipelines);
    a_Compare("samplers", l_Before.Samplers, l_Device.Samplers);
    a_Compare("query pools", l_Before.QueryPools, l_Device.QueryPools);
    a_Compare("descriptors", l_Before.Descriptors, l_Device.Descriptors);
    if (l_XR.Simulated)
    {
        a_Compare("handles", m_XRCounts.Handles, l_Handles);
    }
    else if (m_XRCounts.Handles != l_Handles)
    {
        TR_WARN("XR cycles: handles {} -> {}, which include {}'s own", m_XRCounts.Handles, l_Handles, l_XR.Runtime);
    }

    for (std::size_t it_Tag = 0; it_Tag < m_XRCounts.Tags.size(); ++it_Tag)
    {
        const Trinity::MemoryTag l_Tag = static_cast<Trinity::MemoryTag>(it_Tag);
        const Trinity::MemoryTagStats& l_Stats = l_After.Tags[it_Tag];
        a_Compare(std::format("{} bytes", Trinity::ToString(l_Tag)), m_XRCounts.Tags[it_Tag].CurrentBytes, l_Stats.CurrentBytes);
        a_Compare(std::format("{} allocations", Trinity::ToString(l_Tag)), m_XRCounts.Tags[it_Tag].LiveAllocations, l_Stats.LiveAllocations);
    }

    if (l_Changed.empty())
    {
        TR_INFO("XR cycles: {} restarts after {} changed no count or tag: {} textures, {} handles", c_XRRestartCount, c_XRWarmUpRestarts, l_Device.Textures, l_Handles);
    }
    else
    {
        TR_ERROR("XR cycles: {} restarts after {} to warm up changed {}", c_XRRestartCount, c_XRWarmUpRestarts, l_Changed);
    }
}

// Through the menu, a sleep and a wake: every begun frame ended, frames were shown under the menu,
// none began asleep while the window ran its own, and they ran no faster than the headset's rate
void SandboxLayer::CheckXRStates()
{
    Trinity::Application& l_Application = Trinity::Application::Get();
    const Trinity::XRFrameStats l_Stats = l_Application.GetXRFrameStats();
    const double l_Rate = l_Stats.IntervalTotal > 0 ? 1.0e9 * static_cast<double>(l_Stats.Intervals) / static_cast<double>(l_Stats.IntervalTotal) : 0.0;
    const double l_HeadsetRate = l_Stats.DisplayPeriod > 0 ? 1.0e9 / static_cast<double>(l_Stats.DisplayPeriod) : 0.0;
    // This frame has begun, and ends after the layers update
    const std::uint64_t l_Open = l_Application.IsHeadsetPaced() ? 1 : 0;
    std::string l_Failed;
    const auto a_Fail = [&l_Failed](std::string_view reason)
    {
        l_Failed += std::format("{}{}", l_Failed.empty() ? "" : "; ", reason);
    };

    if (l_Stats.Ended + l_Open != l_Stats.Begun)
    {
        a_Fail(std::format("{} of {} begun frames did not end", l_Stats.Begun - l_Stats.Ended - l_Open, l_Stats.Begun - l_Open));
    }

    if (m_XRMenuShown == 0)
    {
        a_Fail("no frame was shown under the menu");
    }

    if (m_XRAsleepBegun != 0 || m_XRAsleepFrames == 0)
    {
        a_Fail(std::format("asleep, the headset began {} frames and the window ran {}", m_XRAsleepBegun, m_XRAsleepFrames));
    }

    // A frame late by a little starts the next one early by as much, so the rate is taken on average
    if (l_Stats.Intervals == 0 || l_HeadsetRate == 0.0 || l_Rate > l_HeadsetRate * 1.02)
    {
        a_Fail(std::format("frames ran at {:.1f} Hz, past the headset's {:.1f} Hz", l_Rate, l_HeadsetRate));
    }

    if (l_Failed.empty())
    {
        TR_INFO("XR states: {} frames ended, {} in the menu, 0 asleep, at {:.1f} of {:.1f} Hz", l_Stats.Ended, m_XRMenuShown, l_Rate, l_HeadsetRate);
    }
    else
    {
        TR_ERROR("XR states: {}", l_Failed);
    }
}

// The other checks start now, so the mesh loads' time limit starts now too
void SandboxLayer::EndXRChecks()
{
    m_XRPhase = XRPhase::Done;
    m_XRCaptures = {};
    m_MeshPhaseFrame = Trinity::Application::Get().GetFrameCount();
}