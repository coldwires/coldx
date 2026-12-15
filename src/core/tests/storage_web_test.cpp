// Storage in a browser outlives the page. tools/web_tests.py opens this twice in one
// browser profile: the first visit writes a file, the second must find it, and removes it.

#include <coldx/coldx.h>

#include <cstdio>

using namespace coldx;

namespace {

class Visit : public Game {
public:
    int result = 1;
    Visit() {
        Settings().console = ConsoleMode::Never;
        Settings().name = "coldx storage web test";
    }

protected:
    void LoadContent() override {
        const auto kept = Storage::ReadFile("kept.txt");
        if (kept && *kept == "from an earlier visit") {
            std::printf("storage: found the earlier visit's file\n");
            result = Storage::Remove("kept.txt") && !Storage::Exists("kept.txt") ? 0 : 1;
        } else if (!kept) {
            std::printf("storage: no earlier visit, wrote the file\n");
            result = Storage::WriteFile("kept.txt", "from an earlier visit") ? 0 : 1;
        } else {
            std::printf("storage: kept.txt holds something else\n");
        }
    }
    void Update(const GameTime&) override { Exit(); }
};

} // namespace

int main() {
    Visit visit;
    const int ran = visit.Run();
    return ran != 0 ? ran : visit.result;
}
