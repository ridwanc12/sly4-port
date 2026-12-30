#include "kernel/trophies.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace sly4 {
namespace {

uint64_t number(const std::string& bytes, size_t at, int size) {
    uint64_t v = 0;
    for (int i = 0; i < size; ++i) v = v << 8 | uint8_t(bytes[at + i]);
    return v;
}

// TROPHY.TRP: a header with the number of files at 16 and the size of an entry at 20, then the entries: name, place, size.
std::string file_of(const std::string& trp, const std::string& name) {
    constexpr size_t kHeader = 64, kMagic = 0xDCA24D00;
    if (trp.size() < kHeader || number(trp, 0, 4) != kMagic) return "";
    const size_t count = number(trp, 16, 4), entry = number(trp, 20, 4);
    for (size_t i = 0, at = kHeader; i < count && entry >= 48 && at + entry <= trp.size(); ++i, at += entry) {
        if (trp.compare(at, name.size() + 1, name.c_str(), name.size() + 1)) continue;
        const uint64_t from = number(trp, at + 32, 8), size = number(trp, at + 40, 8);
        return from <= trp.size() && size <= trp.size() - from ? trp.substr(from, size) : "";
    }
    return "";
}

std::string plain(std::string s) {
    constexpr struct {
        const char *code, *text;
    } kCodes[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}};
    for (const auto& c : kCodes)
        for (size_t at = 0; (at = s.find(c.code, at)) != std::string::npos; ++at) s.replace(at, std::string(c.code).size(), c.text);
    return s;
}

// The text between <name> and </name>, and the value of name="..." in a tag.
std::string inside(const std::string& xml, const std::string& name) {
    const size_t a = xml.find("<" + name + ">"), b = xml.find("</" + name + ">");
    return a == std::string::npos || b == std::string::npos || b < a ? "" : plain(xml.substr(a + name.size() + 2, b - a - name.size() - 2));
}
std::string value(const std::string& tag, const std::string& name) {
    const std::string start = " " + name + "=\"";
    const size_t a = tag.find(start);
    if (a == std::string::npos) return "";
    return tag.substr(a + start.size(), tag.find('"', a + start.size()) - a - start.size());
}

}  // namespace

bool TrophySet::load(const std::string& trp, int language) {
    char name[16];
    std::snprintf(name, sizeof(name), "TROP_%02d.SFM", language);
    std::string xml = file_of(trp, name);
    if (xml.empty()) xml = file_of(trp, "TROP.SFM");
    title = inside(xml, "title-name"), detail = inside(xml, "title-detail");
    all.clear();
    for (size_t at = 0; (at = xml.find("<trophy ", at)) != std::string::npos;) {
        const size_t tag_end = std::min(xml.find('>', at), xml.size()), end = std::min(xml.find("</trophy>", at), xml.size());
        const std::string tag = xml.substr(at, tag_end - at), body = xml.substr(at, end - at), grade = value(tag, "ttype");
        Trophy t;
        t.id = std::atoi(value(tag, "id").c_str());
        t.platinum = std::atoi(value(tag, "pid").c_str());
        t.hidden = value(tag, "hidden") == "yes";
        t.grade = grade == "P" ? TrophyGrade::Platinum : grade == "G" ? TrophyGrade::Gold : grade == "S" ? TrophyGrade::Silver : TrophyGrade::Bronze;
        t.name = inside(body, "name"), t.detail = inside(body, "detail");
        all.push_back(t);
        at = end;
    }
    return !all.empty();
}

void TrophySet::read_unlocked(const std::string& text) {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        int id = 0;
        long long time = 0;
        if (std::sscanf(line.c_str(), "%d %lld", &id, &time) != 2) continue;
        if (Trophy* t = find(id)) t->unlocked = time;
    }
}

std::string TrophySet::unlocked_text() const {
    std::string text;
    for (const Trophy& t : all)
        if (t.unlocked) text += std::to_string(t.id) + " " + std::to_string(t.unlocked) + "\n";
    return text;
}

Trophy* TrophySet::find(int id) {
    const auto it = std::find_if(all.begin(), all.end(), [&](const Trophy& t) { return t.id == id; });
    return it == all.end() ? nullptr : &*it;
}

const Trophy* TrophySet::unlock(Trophy& t, int64_t time) {
    t.unlocked = time;
    Trophy* const platinum = t.platinum < 0 ? nullptr : find(t.platinum);
    if (!platinum || platinum->unlocked) return nullptr;
    for (const Trophy& one : all)
        if (one.platinum == t.platinum && !one.unlocked) return nullptr;
    platinum->unlocked = time;
    return platinum;
}

}  // namespace sly4
