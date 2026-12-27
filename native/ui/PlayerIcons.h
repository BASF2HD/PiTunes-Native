#pragma once

#include <QIcon>

namespace PiTunes {
enum class PlayerIcon {
    Repeat, RepeatOne, Shuffle, Search, Volume, Mute, Previous, Play, Pause, Next, Left, Right,
    Drawer, Albums, Songs, Artists, Playlist, More, Settings, Favourite, FavouriteFilled, Close, Stop, Fullscreen,
    SaveDisk, Calendar, Equalizer, Font, Folder, Server, Cloud, Wifi
};

QIcon playerIcon(PlayerIcon icon, bool active = true);
} // namespace PiTunes
