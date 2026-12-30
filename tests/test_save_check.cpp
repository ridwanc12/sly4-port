#include "check.h"
#include "kernel/save_check.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

using namespace sly4;

namespace {

struct Save {
    std::filesystem::path path = std::filesystem::temp_directory_path() / "sly4_test_save_check";
    std::map<std::string, std::string> files{{"PARAM.SFO", "title"}, {"SYS_DATA", std::string("a\0b\n\r\n\xFF", 7)}, {"EMPTY", ""}};
    Save() {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
        for (const auto& [name, bytes] : files) write(name, bytes);
    }
    ~Save() { std::filesystem::remove_all(path); }
    void write(const std::string& name, const std::string& bytes) const {
        std::ofstream(path / name, std::ios::binary | std::ios::trunc).write(bytes.data(), std::streamsize(bytes.size()));
    }
};

}  // namespace

TEST(save_from_before_the_checksums_is_accepted) {
    const Save save;
    CHECK(!save_is_damaged(save.path));
}

TEST(save_is_damaged_when_a_file_changes) {
    const Save save;
    save.write(kSaveChecksums, save_checksums(save.files));
    CHECK(!save_is_damaged(save.path));

    save.write("SYS_DATA", std::string("a\0b\n\r\n\xFE", 7));
    CHECK(save_is_damaged(save.path));
    save.write("SYS_DATA", std::string("a\0b", 3));
    CHECK(save_is_damaged(save.path));
    save.write("SYS_DATA", save.files.at("SYS_DATA"));
    CHECK(!save_is_damaged(save.path));

    std::filesystem::remove(save.path / "EMPTY");
    CHECK(save_is_damaged(save.path));
}

TEST(save_is_damaged_when_the_checksums_are_cut_off) {
    const Save save;
    save.write(kSaveChecksums, save_checksums(save.files).substr(0, 10));
    CHECK(save_is_damaged(save.path));
}
