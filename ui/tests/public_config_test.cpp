// SPDX-License-Identifier: GPL-3.0-only
#include "platform/ps5/log.h"
#include "ui/players.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace mariachii::platform {
void Log(const char*, ...) {}
}

int main() {
    using namespace mariachii::ui;
    char dir[] = "/tmp/mariachii-config-XXXXXX";
    if (!::mkdtemp(dir)) return 1;
    MariachiiConfig player;
    player.data_root = dir;
    bool ok = Players::Open(player) && player.download_artwork && !player.offline;
    ok &= player.NeedsDownloadNotice() && !player.CanDownloadArt();
    // A user can pause requests before the first Home visit, without a profile.
    std::ofstream(player.data_root + "/offline.mode").close();
    ok &= Players::Open(player) && player.offline && player.download_artwork && !player.NeedsDownloadNotice();
    ok &= Players::SetOffline(player, false) && Players::Open(player) && !player.offline;
    std::ofstream(player.ProfileRoot() + "/config.ini") << "player=Test\n";
    ok &= Players::Open(player) && player.download_artwork;
    ok &= player.NeedsDownloadNotice();
    player.downloads_explained = true;
    player.download_artwork = false;
    ok &= player.Save() && Players::Open(player) && !player.download_artwork;
    ok &= Players::Switch(player, 1, "Guest") && player.download_artwork && player.NeedsDownloadNotice();
    ok &= Players::Switch(player, 0) && !player.download_artwork && !player.NeedsDownloadNotice();
    ok &= Players::Switch(player, 1) && player.download_artwork;
    ok &= Players::SetOffline(player, true) && Players::Open(player) && player.offline && player.download_artwork;
    ok &= Players::Switch(player, 0) && player.offline && !player.download_artwork;
    ok &= Players::SetOffline(player, false) && Players::Open(player) && !player.offline && !player.download_artwork;
    ok &= Players::Switch(player, 1) && !player.offline && player.download_artwork;
    std::filesystem::remove_all(dir);
    if (!ok) std::fprintf(stderr, "Unexpected standalone artwork preference\n");
    return ok ? 0 : 1;
}
