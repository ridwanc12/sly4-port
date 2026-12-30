#include "check.h"
#include "kernel/trophies.h"

using namespace sly4;

namespace {

std::string bytes(uint64_t v, int size) {
    std::string s;
    for (int i = size - 1; i >= 0; --i) s += char(v >> i * 8);
    return s;
}

// A TROPHY.TRP with these files.
std::string pack(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string head = bytes(0xDCA24D00, 4) + bytes(1, 4) + bytes(0, 8) + bytes(files.size(), 4) + bytes(64, 4), body;
    head.resize(64);
    for (const auto& [name, text] : files) {
        std::string entry = name;
        entry.resize(32);
        entry += bytes(64 + files.size() * 64 + body.size(), 8) + bytes(text.size(), 8);
        entry.resize(64);
        head += entry, body += text;
    }
    return head + body;
}

const std::string kList = R"(<trophyconf><title-name>Game &amp; more</title-name><title-detail>All</title-detail>
<trophy id="000" hidden="no" ttype="P" pid="-1"><name>Everything</name><detail>d0</detail></trophy>
<trophy id="001" hidden="no" ttype="B" pid="000"><name>First</name><detail>d1</detail></trophy>
<trophy id="002" hidden="yes" ttype="G" pid="000"><name>&quot;Second&quot;</name><detail>d2</detail></trophy>
<trophy id="003" hidden="no" ttype="S" pid="-1"><name>Extra</name><detail>d3</detail></trophy></trophyconf>)";

}  // namespace

TEST(trophies_are_read_from_the_list) {
    TrophySet set;
    CHECK(set.load(pack({{"TROPCONF.SFM", "<a/>"}, {"TROP.SFM", kList}}), 1));
    CHECK_EQ(set.title, std::string("Game & more"));
    CHECK_EQ(set.all.size(), size_t(4));
    CHECK_EQ(set.find(2)->name, std::string("\"Second\""));
    CHECK(set.find(2)->hidden && set.find(2)->grade == TrophyGrade::Gold);
    CHECK(set.find(3)->platinum == -1 && !set.find(9));
}

TEST(trophies_language_goes_before_the_general_list) {
    TrophySet set;
    const std::string other = "<trophy id=\"000\" hidden=\"no\" ttype=\"B\" pid=\"-1\"><name>Autre</name></trophy>";
    const std::string trp = pack({{"TROP.SFM", kList}, {"TROP_02.SFM", other}});
    CHECK(set.load(trp, 2));
    CHECK_EQ(set.find(0)->name, std::string("Autre"));
    CHECK(set.load(trp, 1));
    CHECK_EQ(set.find(0)->name, std::string("Everything"));
}

TEST(trophies_last_one_brings_the_platinum) {
    TrophySet set;
    set.load(pack({{"TROP.SFM", kList}}), 1);
    CHECK(!set.unlock(*set.find(3), 50));
    CHECK(!set.unlock(*set.find(1), 100));
    const Trophy* platinum = set.unlock(*set.find(2), 200);
    CHECK(platinum && platinum->id == 0 && platinum->unlocked == 200);

    TrophySet again;
    again.load(pack({{"TROP.SFM", kList}}), 1);
    again.read_unlocked(set.unlocked_text() + "77 5\nnonsense\n");
    CHECK_EQ(again.unlocked_text(), set.unlocked_text());
    CHECK_EQ(again.find(1)->unlocked, int64_t(100));
}

TEST(trophies_damaged_list_gives_nothing) {
    TrophySet set;
    std::string trp = pack({{"TROP.SFM", kList}});
    CHECK(!set.load("", 1));
    CHECK(!set.load(trp.substr(0, 90), 1));
    CHECK(!set.load(trp.substr(0, 200), 1));
}
