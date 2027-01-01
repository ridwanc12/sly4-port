// RSX: state decoding, shader translation and texture decoding (docs/GPU.md).
#include "check.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "core/endian.h"
#include "gpu/effect_list.h"
#include "gpu/rsx_shaders.h"
#include "gpu/rsx_texture.h"
#include "gpu/vertex_mirror.h"
#include "memory/write_watch.h"
#include "rsx/rsx_state.h"

using namespace sly4;
using namespace sly4::rsx;

// The game's loading-screen vertex program (captured from its FIFO): MOV o[1] = v[3],
// MOV o[7] = v[8], then o[0].wzyx = DP4(v[0], c[3..0]).
static const uint32_t kLoadingVp[6 * 4] = {
    0x401F9C6C, 0x0040030D, 0x8106C083, 0x6041FF84, 0x401F9C6C, 0x00400808, 0x0106C083, 0x60419F9C,
    0x401F9C6C, 0x01C0300D, 0x8106C0C3, 0x60403F80, 0x401F9C6C, 0x01C0200D, 0x8106C0C3, 0x60405F80,
    0x401F9C6C, 0x01C0100D, 0x8106C0C3, 0x60409F80, 0x401F9C6C, 0x01C0000D, 0x8106C0C3, 0x60411F81,
};

TEST(rsx_vertex_program_translates) {
    std::vector<uint32_t> program(512 * 4, 0);
    std::memcpy(program.data(), kLoadingVp, sizeof(kLoadingVp));
    const VertexProgramInfo info = scan_vertex_program(program.data(), 0);
    CHECK_EQ(info.instructions, 6u);
    CHECK_EQ(info.inputs, (1u << 0) | (1u << 3) | (1u << 8));
    const ShaderResult r = translate_vertex_program(program.data(), 0);
    CHECK(r.ok);
    CHECK(r.spirv.size() > 5);
    CHECK_EQ(r.spirv[0], 0x07230203u);  // SPIR-V magic
}

// A program with a branch becomes a loop over switch (pc): the loading-screen program with
// a BRB after its first instruction that skips the second when branch bit 2 is set.
// The list of effects names a program by its hash, and gives the same module as a draw of the game.
TEST(rsx_effect_list) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "sly4_effect_list";
    std::filesystem::create_directories(dir);
    std::vector<uint8_t> file = {'V', 0, 0, 0, uint8_t(sizeof(kLoadingVp))};
    for (const uint32_t w : kLoadingVp)
        for (int shift = 24; shift >= 0; shift -= 8) file.push_back(uint8_t(w >> shift));
    std::ofstream(dir / "programs.bin", std::ios::binary).write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
    std::vector<uint32_t> program(512 * 4, 0);
    std::copy(std::begin(kLoadingVp), std::end(kLoadingVp), program.begin());
    VertexFormats formats;
    formats.code[0] = VertexFormats::make(2, 3, false);
    const std::string recipe = effect_recipe(scan_vertex_program(program.data(), 0).hash, formats);
    std::ofstream(dir / "list.txt") << "V 00000000000000ab " << recipe.substr(2) << "\nV 00000000000000ac 0000000000000001 " << std::string(32, '0')
                                    << "\nV 00000000000000ad " << recipe.substr(2) << "\nP 00000000000000ab 0000000000000005 4 1f\n";
    const EffectList list = read_effect_list(dir.string(), [](uint64_t key) { return key == 0xAD; });
    CHECK_EQ(list.modules.size(), 1u);
    CHECK_EQ(list.missing, 1u);
    if (!list.modules.empty()) {
        CHECK_EQ(list.modules[0].key, 0xABu);
        CHECK(list.modules[0].spirv == translate_vertex_program(program.data(), 0, formats).spirv);
    }
    CHECK_EQ(list.pipelines.size(), 1u);
    if (!list.pipelines.empty()) CHECK(list.pipelines[0].vs == 0xAB && list.pipelines[0].fs == 5 && list.pipelines[0].state == (std::vector<uint32_t>{4, 0x1F}));
    std::filesystem::remove_all(dir);
}

TEST(rsx_vertex_program_with_branch) {
    std::vector<uint32_t> program(512 * 4, 0);
    std::memcpy(program.data(), kLoadingVp, 4 * 4);
    const uint32_t brb[4] = {0, 0x11u << 27, 0, (3u << 29) | (1u << 28) | (2u << 23) | (0x1Fu << 2)};
    std::memcpy(program.data() + 4, brb, sizeof(brb));
    std::memcpy(program.data() + 8, kLoadingVp + 4, 5 * 4 * 4);
    CHECK_EQ(scan_vertex_program(program.data(), 0).instructions, 7u);
    const ShaderResult r = translate_vertex_program(program.data(), 0);
    CHECK(r.ok);
    bool loop = false, sw = false;
    for (size_t i = 5; i < r.spirv.size();) {  // instructions: word count << 16 | opcode
        const uint32_t op = r.spirv[i] & 0xFFFF, n = r.spirv[i] >> 16;
        loop |= op == 246;  // OpLoopMerge
        sw |= op == 251;    // OpSwitch
        if (!n) break;
        i += n;
    }
    CHECK(loop);
    CHECK(sw);
}

// The second instruction writes o[5] here, where y, z and w are distances to clip planes.
TEST(rsx_vertex_program_with_clip_planes) {
    std::vector<uint32_t> program(512 * 4, 0);
    std::memcpy(program.data(), kLoadingVp, sizeof(kLoadingVp));
    const auto clips = [&] {
        const ShaderResult r = translate_vertex_program(program.data(), 0);
        CHECK(r.ok);
        for (size_t i = 5; i + 1 < r.spirv.size() && r.spirv[i] >> 16; i += r.spirv[i] >> 16)
            if (r.spirv[i] == (2u << 16 | 17) && r.spirv[i + 1] == 32) return true;  // OpCapability ClipDistance
        return false;
    };
    CHECK(!scan_vertex_program(program.data(), 0).clips);
    CHECK(!clips());
    uint32_t& destination = program[7];
    destination = (destination & ~(0x1Fu << 2)) | 5u << 2;
    CHECK(scan_vertex_program(program.data(), 0).clips);
    CHECK(clips());
}

// Fragment program words are stored big-endian with their halves swapped.
static void put_fp_word(uint8_t* p, uint32_t w) { store_be<uint32_t>(p, (w << 16) | (w >> 16)); }

TEST(rsx_fragment_program_with_constant) {
    // MOV R0, c (inline constant 0.25, 0.5, 0.75, 1), END.
    uint8_t code[32] = {};
    const uint32_t dst = 1 | (0xF << 9) | (1u << 24);  // end, R0, xyzw, MOV
    const uint32_t src0 = 2 | (0 << 9) | (1 << 11) | (2 << 13) | (3 << 15) | (7u << 18);  // constant, xyzw, always
    put_fp_word(code, dst);
    put_fp_word(code + 4, src0);
    put_fp_word(code + 8, 0);
    put_fp_word(code + 12, 0);
    const float c[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    for (int i = 0; i < 4; ++i) {
        uint32_t bits;
        std::memcpy(&bits, &c[i], 4);
        put_fp_word(code + 16 + 4 * i, bits);
    }
    const FragmentProgramInfo info = scan_fragment_program(code, sizeof(code));
    CHECK_EQ(info.size, 32u);
    CHECK_EQ(info.constant_offsets.size(), size_t(1));
    CHECK_EQ(info.constant_offsets[0], 16u);
    FragmentProgramKey key;
    key.shader_control = 0x40;  // 32-bit exports: the color is R0
    const ShaderResult r = translate_fragment_program(code, info, key);
    CHECK(r.ok);
    CHECK_EQ(r.spirv[0], 0x07230203u);
}

// A shadow map (FragmentProgramKey::shadow): TEX and TXP become comparisons with a depth
// image (OpImageSampleDrefImplicitLod, OpImageSampleProjDrefImplicitLod).
TEST(rsx_fragment_program_shadow_map) {
    for (const uint32_t op : {0x17u, 0x18u}) {  // TEX, TXP
        // TEX R0, f[TEX0], texture 1; END.
        uint8_t code[16] = {};
        const uint32_t dst = 1 | (0xF << 9) | (4u << 13) | (1u << 17) | (op << 24);
        const uint32_t src0 = 1 | (0 << 9) | (1 << 11) | (2 << 13) | (3 << 15) | (7u << 18);  // input, xyzw, always
        put_fp_word(code, dst);
        put_fp_word(code + 4, src0);
        const FragmentProgramInfo info = scan_fragment_program(code, sizeof(code));
        CHECK_EQ(info.textures, 2u);
        FragmentProgramKey key;
        key.shader_control = 0x40;
        key.texture_dims[1] = 2;
        key.shadow = 2;
        const ShaderResult r = translate_fragment_program(code, info, key);
        CHECK(r.ok);
        bool dref = false;
        for (size_t i = 5; i < r.spirv.size();) {
            const uint32_t o = r.spirv[i] & 0xFFFF, n = r.spirv[i] >> 16;
            dref |= o == (op == 0x17 ? 89u : 93u);
            if (!n) break;
            i += n;
        }
        CHECK(dref);
    }
}

TEST(rsx_texture_decode) {
    // 2x2 A8R8G8B8, linear, identity remap: bytes A R G B -> R G B A.
    const uint8_t argb[16] = {0xFF, 0x10, 0x20, 0x30, 0x80, 0x40, 0x50, 0x60,
                              0x00, 0x70, 0x80, 0x90, 0x7F, 0xA0, 0xB0, 0xC0};
    Texture t{};
    t.format = 0x85 | 0x20;  // A8R8G8B8, linear
    t.width = t.height = 2;
    t.pitch = 8;
    t.control1 = 0xAAE4;
    CHECK_EQ(texture_source_size(t), 16u);
    TextureData d = decode_texture(argb, t);
    CHECK(d.ok);
    const uint8_t want[16] = {0x10, 0x20, 0x30, 0xFF, 0x40, 0x50, 0x60, 0x80,
                              0x70, 0x80, 0x90, 0x00, 0xA0, 0xB0, 0xC0, 0x7F};
    CHECK(std::memcmp(d.bytes.data(), want, 16) == 0);
    // Swizzled 2x2: Morton order (0,0) (1,0) (0,1) (1,1) is the same as linear here; 4x2
    // differs: texel (2,0) is the 5th in memory.
    uint8_t sw[32];
    for (int i = 0; i < 8; ++i) store_be<uint32_t>(sw + 4 * i, 0xFF000000u | uint32_t(i));
    t.format = 0x85;  // swizzled
    t.width = 4;
    t.pitch = 0;
    d = decode_texture(sw, t);
    CHECK_EQ(d.bytes[(0 * 4 + 2) * 4 + 2], 4);  // (2,0) -> index 4, blue byte
    CHECK_EQ(d.bytes[(1 * 4 + 1) * 4 + 2], 3);  // (1,1) -> index 3
    // The remap can force channels: alpha to one, blue to zero.
    t.format = 0x85 | 0x20;
    t.width = 2;
    t.pitch = 8;
    t.control1 = (0xE4) | (1 << 8) | (2 << 10) | (2 << 12) | (0 << 14);  // A one, R/G remap, B zero
    d = decode_texture(argb, t);
    CHECK_EQ(d.bytes[3], 255);
    CHECK_EQ(d.bytes[2], 0);
    CHECK_EQ(d.bytes[0], 0x10);
}

// Mipmap levels follow each other: DXT1 8x8 with 4 levels is 32 + 8 + 8 + 8 bytes; a
// swizzled 4x4 A8R8G8B8 with 3 levels is 64 + 16 + 4.
TEST(rsx_texture_mipmaps) {
    Texture t{};
    t.format = 0x86;  // DXT1
    t.width = t.height = 8;
    t.mipmaps = 4;
    CHECK_EQ(texture_levels(t), 4u);
    CHECK_EQ(texture_source_size(t), 56u);
    std::vector<uint8_t> dxt(56);
    for (size_t i = 0; i < dxt.size(); ++i) dxt[i] = uint8_t(i);
    TextureData d = decode_texture(dxt.data(), t);
    CHECK_EQ(d.levels, 4u);
    CHECK_EQ(d.level_offset[1], 32u);
    CHECK_EQ(d.bytes[40], 40);  // level 2 starts at byte 40
    t.mipmaps = 20;              // more than the size allows: down to 1x1
    CHECK_EQ(texture_levels(t), 4u);

    t.format = 0x85;  // A8R8G8B8, swizzled
    t.width = t.height = 4;
    t.mipmaps = 3;
    t.control1 = 0xAAE4;  // identity remap
    CHECK_EQ(texture_source_size(t), 84u);
    std::vector<uint8_t> px(84);
    for (int i = 0; i < 21; ++i) store_be<uint32_t>(px.data() + 4 * i, 0xFF000000u | uint32_t(i));
    d = decode_texture(px.data(), t);
    CHECK_EQ(d.levels, 3u);
    CHECK_EQ(d.level_offset[1], 64u);      // 4x4 RGBA8 level 0
    CHECK_EQ(d.bytes[64 + 2], 16);         // level 1 texel (0,0): the 17th word, blue byte
    CHECK_EQ(d.bytes[d.level_offset[2] + 2], 20);  // level 2, 1x1
}

TEST(rsx_state_decoders) {
    State s;
    s.set(nv4097::SetSurfaceFormat, 0x090A0148);
    s.set(nv4097::SetSurfaceClipHorizontal, 0x05000000);
    s.set(nv4097::SetSurfaceClipVertical, 0x02D00000);
    const Surface sf = s.surface();
    CHECK_EQ(sf.color_format, 8u);  // A8R8G8B8
    CHECK_EQ(sf.depth_format, 2u);  // Z24S8
    CHECK_EQ(sf.width, 1280u);
    CHECK_EQ(sf.height, 720u);
    s.set(nv4097::SetVertexDataArrayFormat + 4 * 3, 0x00001844);
    s.set(nv4097::SetVertexDataArrayOffset + 4 * 3, 0x8000000C);
    const VertexArray a = s.vertex_array(3);
    CHECK(a.type == VertexType::UB);
    CHECK_EQ(a.size, 4u);
    CHECK_EQ(a.stride, 0x18u);
    CHECK_EQ(a.offset, 0xCu);
    CHECK_EQ(a.location, 1u);
    s.set(nv4097::SetTextureFormat, 0x0001A529);
    s.set(nv4097::SetTextureImageRect, 0x00C00068);
    const Texture t = s.texture(0);
    CHECK_EQ(t.location, 0u);
    CHECK_EQ(t.base_format(), 0x85u);
    CHECK(t.linear());
    CHECK_EQ(t.width, 192u);
    CHECK_EQ(t.height, 104u);
}

// Every program of the game's Shaders.Zip (the .ucode files tools/cgbin_info.py extracts
// to work/shaders; path in SLY4_SHADERS) goes through the translators. Skipped without them.
TEST(rsx_game_shaders_translate) {
    const char* dir = std::getenv("SLY4_SHADERS");
    if (!dir || !std::filesystem::is_directory(dir)) SKIP("set SLY4_SHADERS to the folder work/shaders");
    int vps = 0, fps = 0;
    std::map<std::string, int> errors;  // message -> count
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        const bool vp = name.size() > 10 && name.compare(name.size() - 10, 10, ".vpo.ucode") == 0;
        const bool fp = name.size() > 10 && name.compare(name.size() - 10, 10, ".fpo.ucode") == 0;
        if (!vp && !fp) continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::vector<uint8_t> code((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        ShaderResult r;
        if (vp) {
            ++vps;
            std::vector<uint32_t> program(512 * 4, 0);
            for (size_t i = 0; i + 4 <= code.size() && i / 4 < program.size(); i += 4) program[i / 4] = load_be<uint32_t>(&code[i]);
            r = translate_vertex_program(program.data(), 0);
        } else {
            ++fps;
            const FragmentProgramInfo info = scan_fragment_program(code.data(), uint32_t(code.size()));
            FragmentProgramKey key;
            for (uint32_t& d : key.texture_dims) d = 2;
            r = translate_fragment_program(code.data(), info, key);
        }
        if (!r.ok) {
            if (++errors[r.error] <= 2) std::printf("    %s: %s\n", name.c_str(), r.error.c_str());
        }
    }
    int failed = 0;
    for (const auto& [msg, n] : errors) {
        std::printf("    %4d x %s\n", n, msg.c_str());
        failed += n;
    }
    std::printf("    %d VPs, %d FPs, %d without a translation\n", vps, fps, failed);
    CHECK_EQ(vps, 326);
    CHECK_EQ(fps, 215);
    CHECK_EQ(failed, 0);
}

// A page comes into the mirror after some frames alike, a write takes it out at once, and it returns only when the card is
// done with the old contents.
TEST(rsx_vertex_mirror) {
    static GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(mem.commit(kLocalBase, 0x10000, Protection::ReadWrite));
    install_guest_fault_handler(mem);
    std::vector<uint8_t> copy(VertexMirror::kSize);
    VertexMirror m;
    RestWatch watch;
    watch.refresh();
    m.start(mem, copy.data());
    const GuestAddr ea = kLocalBase + 0x1F00;  // parts of two pages
    for (uint32_t i = 0; i < 0x200; ++i) *mem.host(ea + i) = uint8_t(i * 7);
    uint64_t frame = 0;
    const auto frames = [&](uint32_t n, uint64_t done) {
        for (uint32_t i = 0; i < n; ++i) {
            m.written(watch.refresh(), 10);
            m.used(ea, 0x200, ++frame, done);
            m.used(ea, 0x200, frame, done);  // twice in a frame counts once
        }
    };
    frames(3, 0);
    CHECK(!m.holds(ea, 0x200));
    frames(1, 0);
    CHECK(m.holds(ea, 0x200));
    CHECK(!m.holds(ea, 0x2000));
    CHECK(!m.holds(kLocalBase + VertexMirror::kSize - 4, 8));
    CHECK(std::memcmp(&copy[0x1F00], mem.host(ea), 0x200) == 0);
    mem.write<uint32_t>(ea, 0x12345678);
    m.written(watch.refresh(), 10);
    CHECK(!m.holds(ea, 0x200));
    CHECK(m.holds(ea + 0x100, 0x100));
    frames(20, 9);  // the card still works on number 10
    CHECK(!m.holds(ea, 0x200));
    frames(1, 10);
    CHECK(m.holds(ea, 0x200));
    CHECK(std::memcmp(&copy[0x1F00], mem.host(ea), 0x200) == 0);
    // What changes in every frame never comes in.
    for (uint32_t i = 0; i < 200; ++i) {
        mem.write<uint32_t>(ea + 0x100, i);
        frames(1, 10);
        CHECK(!m.holds(ea + 0x100, 4) || mem.read<uint32_t>(ea + 0x100) == load_be<uint32_t>(&copy[0x2000]));
    }
    CHECK(!m.holds(ea + 0x100, 4));
}
