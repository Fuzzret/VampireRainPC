// Tests save backups, going back to one and opening every mission
// (src/save_backup.cpp) on made-up saves. See save_test.sh.
#include "save_backup.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
static int g_failed = 0;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); g_failed++; } } while (0)

static fs::path g_data;
static const fs::path kSave = "content/00000001/rain_ww/savegame.dat";

static void Write(const fs::path& p, const std::string& s)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
static std::string Read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}
static void Fresh()
{
    fs::remove_all(g_data);
    fs::create_directories(g_data);
}
static size_t Entries(const fs::path& p)
{
    size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
        n++;
    return n;
}
// A save as the game writes it: 56 big-endian numbers at 0x94, the first ones open.
static std::string GameSave(int open)
{
    std::string s(4424, '\x07');
    for (int i = 0; i < 56; i++)
        s.replace(size_t(0x94 + i * 4), 4, i < open ? std::string("\0\0\0\4", 4) : std::string(4, '\xFF'));
    return s;
}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 2;
    g_data = fs::path(argv[1]) / "data";
    const fs::path backups = g_data / "save_backups", pending = backups / "next_start.txt";

    // No saves: nothing is made, and asking for changes does no harm.
    Fresh();
    saves::Start(g_data);
    CHECK(saves::Backups().empty());
    CHECK(saves::SetPending({ "", true }));
    saves::Start(g_data);
    CHECK(!fs::exists(pending) && !fs::exists(g_data / kSave));

    // One backup per change of the saves.
    Fresh();
    Write(g_data / kSave, "one");
    saves::Start(g_data);
    saves::Start(g_data);
    auto list = saves::Backups();
    CHECK(list.size() == 1);
    CHECK(Read(backups / list[0] / "00000001/rain_ww/savegame.dat") == "one");

    // Going back: the newer save is kept as a backup, extra files go away.
    fs::rename(backups / list[0], backups / "20200101-000000");
    Write(g_data / kSave, "two");
    Write(g_data / "content/00000001/later/extra.dat", "x");
    CHECK(saves::SetPending({ "20200101-000000", false }));
    CHECK(saves::Pending().restore == "20200101-000000" && !saves::Pending().unlock);
    CHECK(Read(g_data / kSave) == "two"); // not before the next start
    saves::Start(g_data);
    CHECK(Read(g_data / kSave) == "one");
    CHECK(!fs::exists(g_data / "content/00000001/later"));
    CHECK(!saves::Pending().Any());
    list = saves::Backups();
    CHECK(list.size() == 2 && list[1] == "20200101-000000");
    CHECK(Read(backups / list[0] / "00000001/rain_ww/savegame.dat") == "two");
    CHECK(!fs::exists(g_data / "content.old") && !fs::exists(g_data / "content.new"));

    // A backup that is gone: the saves stay.
    CHECK(saves::SetPending({ "20190101-000000", false }));
    saves::Start(g_data);
    CHECK(Read(g_data / kSave) == "one" && !saves::Pending().Any());
    CHECK(saves::Backups().size() == 3); // the copy was made, even in the same second

    // Changed by hand to something that isn't a backup's name: ignored.
    Write(pending, "restore ../../elsewhere\nrestore 2020\n");
    CHECK(!saves::Pending().Any());

    // Changing one's mind.
    CHECK(saves::SetPending({ "20200101-000000", true }) && saves::Pending().unlock);
    CHECK(saves::SetPending({}) && !fs::exists(pending));

    // Only ten are kept, but never at the cost of the one asked for. Other
    // files in the folder are left alone.
    Fresh();
    Write(g_data / kSave, "now");
    for (int i = 0; i < 10; i++)
        Write(backups / ("2020010" + std::to_string(i) + "-000000") / "00000001/rain_ww/savegame.dat", "old" + std::to_string(i));
    Write(backups / "mine/keep.txt", "mine");
    CHECK(saves::SetPending({ "20200100-000000", false }));
    saves::Start(g_data);
    CHECK(Read(g_data / kSave) == "old0");
    CHECK(Read(backups / "mine/keep.txt") == "mine");
    Write(g_data / kSave, "later");
    saves::Start(g_data);
    CHECK(saves::Backups().size() == 10 && saves::Backups().back() > "20200101-000000");

    // Cut off between the two renames of a restore: the saves come back.
    Fresh();
    Write(g_data / "content.old/00000001/rain_ww/savegame.dat", "safe");
    saves::Start(g_data);
    CHECK(Read(g_data / kSave) == "safe" && saves::Backups().size() == 1);

    // Opening every mission changes only the closed ones.
    Fresh();
    Write(g_data / kSave, GameSave(6));
    CHECK(saves::SetPending({ "", true }));
    saves::Start(g_data);
    std::string want = GameSave(6);
    for (int i = 6; i < 56; i++)
        want.replace(size_t(0x94 + i * 4), 4, std::string("\0\0\0\1", 4));
    CHECK(Read(g_data / kSave) == want);
    CHECK(saves::Backups().size() == 1);
    CHECK(Read(backups / saves::Backups()[0] / "00000001/rain_ww/savegame.dat") == GameSave(6));

    // ... and not a file that isn't laid out like the game's.
    for (std::string odd : { std::string("short"), std::string(4424, '\x07') })
    {
        Fresh();
        Write(g_data / kSave, odd);
        CHECK(saves::SetPending({ "", true }));
        saves::Start(g_data);
        CHECK(Read(g_data / kSave) == odd && Entries(g_data / "content/00000001/rain_ww") == 1);
    }

    fs::remove_all(g_data);
    printf(g_failed ? "%d checks failed\n" : "save tests passed\n", g_failed);
    return g_failed ? 1 : 0;
}
