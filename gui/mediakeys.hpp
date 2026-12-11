#pragma once

namespace audioroll::gui {

class Studio;

// Lets the system's media controls (the keyboard's play/pause key, headphone buttons, Control Center) drive
// the studio's playback. macOS only.
void installMediaKeys(Studio* studio);

}
