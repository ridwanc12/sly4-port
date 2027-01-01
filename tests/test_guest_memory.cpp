#include "check.h"

#include "core/endian.h"
#include "memory/guest_memory.h"
#include "memory/write_watch.h"

using namespace sly4;

TEST(endian_load_store) {
    uint8_t buf[8] = {};
    store_be<uint32_t>(buf, 0x11223344u);
    CHECK_EQ(buf[0], 0x11);
    CHECK_EQ(buf[3], 0x44);
    CHECK_EQ(load_be<uint32_t>(buf), 0x11223344u);
    store_be<float>(buf, 1.0f);  // IEEE 0x3F800000
    CHECK_EQ(buf[0], 0x3F);
    CHECK_EQ(buf[1], 0x80);
    CHECK_EQ(load_be<float>(buf), 1.0f);
    store_be<int16_t>(buf, -2);
    CHECK_EQ(buf[0], 0xFF);
    CHECK_EQ(buf[1], 0xFE);
    store_be<uint64_t>(buf, 0x0102030405060708ull);
    CHECK_EQ(buf[0], 0x01);
    CHECK_EQ(buf[7], 0x08);
    CHECK_EQ(load_be<double>(buf), std::bit_cast<double>(0x0102030405060708ull));
}

TEST(guest_memory_commit_and_access) {
    GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(!mem.is_committed(0x10000, 4));
    CHECK(mem.commit(0x10000, 0x1800, Protection::ReadWrite));  // widened to two pages
    CHECK(mem.is_committed(0x10000, 0x2000));
    CHECK(!mem.is_committed(0x10000, 0x2001));
    CHECK_EQ(mem.committed_bytes(), uint64_t(0x2000));
    CHECK_EQ(mem.read<uint32_t>(0x10000), 0u);  // fresh pages are zero

    mem.write<uint32_t>(0x10000, 0xDEADBEEF);
    CHECK_EQ(mem.host(0x10000)[0], 0xDE);
    CHECK_EQ(mem.read<uint32_t>(0x10000), 0xDEADBEEFu);
    mem.write<uint16_t>(0x10FFF, 0xABCD);  // unaligned, crosses a page boundary
    CHECK_EQ(mem.read<uint16_t>(0x10FFF), uint16_t(0xABCD));

    CHECK(mem.guest_of(mem.host(0x10010)).has_value());
    CHECK_EQ(*mem.guest_of(mem.host(0x10010)), 0x10010u);
    int local = 0;
    CHECK(!mem.guest_of(&local).has_value());

    mem.decommit(0x11000, 0x1000);
    CHECK(mem.is_committed(0x10000, 0x1000));
    CHECK(!mem.is_committed(0x11000, 4));
}

TEST(guest_memory_bounds_and_strings) {
    GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(!mem.commit(0xFFFFF000u, 0x2000, Protection::ReadWrite));  // would pass 4 GiB
    CHECK(mem.commit(0xFFFFF000u, 0x1000, Protection::ReadWrite));   // the very last page is fine
    mem.write<uint32_t>(0xFFFFFFFCu, 0x01020304);
    CHECK_EQ(mem.read<uint32_t>(0xFFFFFFFCu), 0x01020304u);

    CHECK(mem.commit(0x20000, 0x1000, Protection::ReadWrite));
    const char text[] = "cellGcmSys";
    mem.copy_to(0x20000, text, sizeof(text));
    CHECK_EQ(mem.read_cstring(0x20000), std::string("cellGcmSys"));
    // An unterminated string that runs into uncommitted memory stops at the page end.
    std::memset(mem.host(0x20FF0), 'x', 16);
    CHECK_EQ(mem.read_cstring(0x20FF0).size(), size_t(16));
}

TEST(guest_memory_vec128_is_byte_reversed) {
    GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(mem.commit(0x30000, 0x1000, Protection::ReadWrite));
    for (int i = 0; i < 16; ++i) mem.host(0x30000)[i] = static_cast<uint8_t>(i);
    Vec128 v = mem.read128(0x30000);
    CHECK_EQ(v.b[0], 15);
    CHECK_EQ(v.b[15], 0);
    // Host lane 0 (little-endian u32) holds guest word 3: bytes 12..15 = 0x0C0D0E0F.
    uint32_t lane0;
    std::memcpy(&lane0, v.b, 4);
    CHECK_EQ(lane0, 0x0C0D0E0Fu);
    mem.write128(0x30010, v);
    CHECK(std::memcmp(mem.host(0x30000), mem.host(0x30010), 16) == 0);
}

TEST(guest_memory_read_only_protection) {
    GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(mem.commit(0x40000, 0x1000, Protection::ReadWrite));
    mem.write<uint32_t>(0x40000, 0x12345678);
    CHECK(mem.protect(0x40000, 0x1000, Protection::ReadOnly));
    CHECK_EQ(mem.read<uint32_t>(0x40000), 0x12345678u);  // still readable
    CHECK(mem.protect(0x40000, 0x1000, Protection::ReadWrite));
    mem.write<uint32_t>(0x40000, 0);
    CHECK_EQ(mem.read<uint32_t>(0x40000), 0u);
}

// Memory the GPU drew (track_writes) is read-only for everyone else: a write inside the
// range ends the tracking and is recorded, then lands; one beside the range on the same
// page lands without ending anything (one instruction with the page writable).
TEST(guest_memory_tracked_writes) {
    static GuestMemory mem;  // the fault handler keeps a pointer to it
    CHECK(mem.reserve());
    CHECK(mem.commit(0x50000, 0x3000, Protection::ReadWrite));
    install_guest_fault_handler(mem);
    std::vector<std::pair<GuestAddr, uint32_t>> written;
    take_written(written);  // nothing left from elsewhere
    track_writes(0x50000, 0x1800);  // a page and a half
    mem.write<uint32_t>(0x51F00, 0xAABBCCDD);  // same page, outside the range
    CHECK_EQ(mem.read<uint32_t>(0x51F00), 0xAABBCCDDu);
    CHECK(!take_written(written));
    mem.write<uint32_t>(0x50010, 0x11223344);  // inside
    CHECK_EQ(mem.read<uint32_t>(0x50010), 0x11223344u);
    CHECK(take_written(written));
    CHECK_EQ(written.size(), size_t(1));
    CHECK_EQ(written[0].first, 0x50000u);
    CHECK_EQ(written[0].second, 0x1800u);
    mem.write<uint32_t>(0x50020, 1);  // no longer watched
    CHECK(!take_written(written));
    // Writes the kernel makes (ReadFile) are announced instead.
    track_writes(0x50000, 0x1000);
    before_host_write(0x50800, 16);
    CHECK(take_written(written));
    untrack_writes(0x50000, 0x1000);
    mem.write<uint32_t>(0x50000, 2);
    CHECK_EQ(mem.read<uint32_t>(0x50000), 2u);
}

// A page that rests names itself at the first write, also beside or under a tracked range, and for writes of the kernel.
TEST(guest_memory_resting_pages) {
    static GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(mem.commit(0x60000, 0x5000, Protection::ReadWrite));
    install_guest_fault_handler(mem);
    std::vector<GuestAddr> pages;
    std::vector<std::pair<GuestAddr, uint32_t>> written;
    take_touched(pages);
    take_written(written);
    CHECK(!rest_pages(0x70000, 0x1000));  // no memory there
    CHECK(rest_pages(0x60000, 0x3000));
    CHECK(!take_touched(pages));
    mem.write<uint32_t>(0x61004, 7);
    CHECK_EQ(mem.read<uint32_t>(0x61004), 7u);
    CHECK(take_touched(pages));
    CHECK_EQ(pages.size(), size_t(1));
    CHECK_EQ(pages[0], 0x61000u);
    mem.write<uint32_t>(0x61008, 8);  // rests no longer
    CHECK(!take_touched(pages));
    // Tracking that ends leaves a resting page read-only, and the other way round.
    track_writes(0x60000, 0x1000);
    untrack_writes(0x60000, 0x1000);
    mem.write<uint32_t>(0x60000, 1);
    CHECK(take_touched(pages));
    track_writes(0x62000, 0x800);
    mem.write<uint32_t>(0x62C00, 5);  // beside the range
    CHECK(take_touched(pages));
    CHECK(!take_written(written));
    mem.write<uint32_t>(0x62000, 6);
    CHECK(take_written(written));
    CHECK_EQ(mem.read<uint32_t>(0x62C00), 5u);
    CHECK_EQ(mem.read<uint32_t>(0x62000), 6u);
    rest_pages(0x63000, 0x2000);
    before_host_write(0x63FFF, 2);
    CHECK(take_touched(pages));
    CHECK_EQ(pages.size(), size_t(2));
    rest_pages(0x64000, 0x1000);
    mem.decommit(0x64000, 0x1000);
    CHECK(take_touched(pages));
    // The same through RestWatch: only ranges with the written page are touched.
    RestWatch watch;
    rest_pages(0x60000, 0x3000);
    const uint64_t since = watch.now();
    CHECK(watch.refresh().empty());
    CHECK(watch.untouched(0x60000, 0x3000, since));
    mem.write<uint32_t>(0x61FFC, 9);
    CHECK_EQ(watch.refresh().size(), size_t(1));
    CHECK(!watch.untouched(0x60000, 0x3000, since));
    CHECK(watch.untouched(0x60000, 0x1000, since));
    CHECK(watch.untouched(0x62000, 0x1000, since));
    CHECK(watch.untouched(0x60000, 0x3000, watch.now()));
}

// The write watch reports a page to every range that shares it, once for each write.
TEST(write_watch_reports_written_pages) {
    GuestMemory mem;
    CHECK(mem.reserve());
    CHECK(mem.commit(0x10000000, 0x400000, Protection::ReadWrite));
    WriteWatch w;
    uint64_t a = 0, b = 0, all = 0;
    mem.write<uint32_t>(0x10000000, 1);
    mem.write<uint32_t>(0x10001000, 1);
    CHECK(w.written_since(mem, 0x10000000, 0x1800, a));
    CHECK(w.written_since(mem, 0x10001800, 0x1000, b));  // page 1 again, though reset by the first call
    CHECK(!w.written_since(mem, 0x10000000, 0x1800, a));
    CHECK(!w.written_since(mem, 0x10001800, 0x1000, b));
    mem.write<uint32_t>(0x10001004, 2);
    CHECK(w.written_since(mem, 0x10001800, 0x1000, b));
    CHECK(w.written_since(mem, 0x10000000, 0x1800, a));
    CHECK(!w.written_since(mem, 0x10000000, 0x1000, a));
    CHECK(w.written_since(mem, 0x10000000, 0x400000, all));
    for (uint32_t p = 0; p < 0x400000; p += 0x1000) mem.write<uint32_t>(0x10000000 + p, 3);  // more pages than one call returns
    uint64_t last = all;
    CHECK(w.written_since(mem, 0x10000000, 0x400000, all));
    CHECK(w.written_since(mem, 0x103FF000, 4, last));
    CHECK(!w.written_since(mem, 0x10000000, 0x400000, all));
}
