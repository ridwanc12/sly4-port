#include "kernel/edge_smoothing.h"

#include <cstring>

#include "core/log.h"
#include "cpu/spu_blocks.h"
#include "cpu/spu_native.h"

namespace sly4 {
namespace {

EdgeSmoothing g_mode = EdgeSmoothing::kCard;

// The start of a pass in the game's program: it is called as a function and returns nothing.
struct Pass {
    uint32_t ea;
    uint64_t hash;
};
constexpr uint32_t kPassBytes = 0x100;
constexpr Pass kPasses[] = {{0xE4DBC0, 0xE26006FAA5CAA7C4ull}, {0xE4F430, 0xBD37A04008FEE173ull}};

constexpr GuestAddr kState = 0x1163F81;  // bytes: smoothing is on, it is on for the last frame
constexpr GuestAddr kPictureBytes = 0x1163FD4;
constexpr GuestAddr kPictures[2] = {0x1163FD8, 0x1163FDC};

}  // namespace

bool edge_smoothing_mode(const std::string& mode) {
    if (mode == "gpu") g_mode = EdgeSmoothing::kCard;
    else if (mode == "spu") g_mode = EdgeSmoothing::kSpu;
    else if (mode == "off") g_mode = EdgeSmoothing::kOff;
    else return false;
    return true;
}

EdgeSmoothing edge_smoothing() { return g_mode; }

void edge_smoothing_start(const GuestMemory& mem) {
    if (g_mode == EdgeSmoothing::kSpu) return;
    for (const Pass& p : kPasses) {
        if (!mem.is_committed(p.ea, kPassBytes) || spu_code_hash(mem.host(p.ea), kPassBytes) != p.hash) {
            SLY4_ERROR("smoothing: the pass at 0x%X is another one, it stays on the SPUs", p.ea);
            continue;
        }
        auto* code = new uint8_t[kPassBytes];
        std::memcpy(code, mem.host(p.ea), kPassBytes);
        spu_register_native({kPassBytes, code, spu_native_return});
    }
}

bool edge_smoothing_picture(const GuestMemory& mem, GuestAddr ea) {
    if (!mem.read<uint8_t>(kState) && !mem.read<uint8_t>(kState + 1)) return false;
    const uint32_t bytes = mem.read<uint32_t>(kPictureBytes);
    for (GuestAddr at : kPictures)
        if (const GuestAddr p = mem.read<uint32_t>(at); p && ea >= p && ea - p < bytes) return true;
    return false;
}

}  // namespace sly4
