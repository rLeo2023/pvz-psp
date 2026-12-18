#ifdef PSP_PLATFORM
#pragma once

class LawnApp;

// Console-style pad control for the board, matching the PS2 port's
// Ps2BoardControls: the D-Pad snaps the cursor from lawn cell to lawn cell,
// L/R cycle the seed bank and Circle picks the shovel up and puts it back.
//
// Every action is a synthesized click through the WidgetManager, so the
// Board's own PC-proven click handling stays the single authority over what a
// press does. Cross keeps its normal left-click meaning (plant), and the
// analog stick keeps moving the cursor freely; only the buttons that would
// otherwise fight the cursor are taken over here, and only while a level is
// actually playing (see BoardControlsActive).
//
// Call once per game update, just before the board updates.
void PspUpdateBoardControls(LawnApp* theApp);
bool PspIsFastForward();

#endif // PSP_PLATFORM
