// The trophies of a game: the list comes from TROPHY.TRP of the disc copy, what the player has is a text file next to the saves.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sly4 {

enum class TrophyGrade : uint32_t { Unknown, Platinum, Gold, Silver, Bronze };

struct Trophy {
    int id = 0, platinum = -1;  // platinum: the trophy that comes with the last one of its group
    TrophyGrade grade = TrophyGrade::Unknown;
    bool hidden = false;
    std::string name, detail;
    int64_t unlocked = 0;  // Unix time, 0 = not yet
};

class TrophySet {
public:
    // trp: the bytes of TROPHY.TRP. language: number of the console language, 1 = English.
    bool load(const std::string& trp, int language);
    void read_unlocked(const std::string& text);
    std::string unlocked_text() const;

    Trophy* find(int id);
    // The trophy must be there and not a platinum. Gives the platinum trophy that this one completes, or null.
    const Trophy* unlock(Trophy& t, int64_t time);

    std::string title, detail;
    std::vector<Trophy> all;
};

// The trophies that the player got since the last call, for a note on the screen.
std::vector<Trophy> new_trophies();

}  // namespace sly4
