#pragma once


namespace engine {

void drawBorealMark(float size);

// Call outside the menu bar each frame. Returns true while the dialog owns input.
bool drawAboutDialog(bool request_open);

}  // namespace engine
