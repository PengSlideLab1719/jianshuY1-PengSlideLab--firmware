#include "reading_mode.h"

static_assert(static_cast<unsigned>(ReadingMode::Local) == 0);
static_assert(static_cast<unsigned>(ReadingMode::WeRead) == 1);

static_assert(modeForBookPath("/Books/Fanqie/example.epub") == ReadingMode::Local);
static_assert(modeForBookPath("/WeRead/71.epub") == ReadingMode::WeRead);
static_assert(modeForBookPath("/Fanqie/71/72.txt") == ReadingMode::Fanqie);

static_assert(std::string_view(modeRecentKey(ReadingMode::Local)) == "recent");
static_assert(std::string_view(modeRecentKey(ReadingMode::WeRead)) == "wrRecent");
static_assert(std::string_view(modeRecentKey(ReadingMode::Fanqie)) == "fqRecent");
