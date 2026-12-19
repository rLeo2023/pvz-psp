#ifdef PSP_PLATFORM
#pragma once

namespace Sexy
{

// The single PSP pad's state, published by Input.cpp once per frame and read
// by the board controls in Lawn/PspBoardControls.cpp. Mirrors the PS2 port's
// Ps2PadState so both consoles drive the board through the same contract.
struct PspPadSnapshot
{
	unsigned int mHeld;
	unsigned int mPressed;		// rising edges since the last consume
	unsigned int mReleased;		// falling edges since the last consume
};

const PspPadSnapshot& PspPadGetSnapshot();
void PspPadConsumeEdges();

// True while a level owns the buttons that overlap with the cursor mapping
// (D-Pad, Circle, L/R). Input.cpp then leaves those to PspUpdateBoardControls.
bool PspPadBoardMode();
void PspPadSetBoardMode(bool theActive);
bool PspPadCircleIsShovel();
void PspPadSetCircleIsShovel(bool theShovel);

// Widget space (the 800x600 board space) to framebuffer coordinates: the
// inverse of WidgetManager::RemapMouse. Used to snap the cursor onto a cell.
// Defined in Input.cpp.
void PspWarpCursorToGamePos(int theGameX, int theGameY);

struct PspUiTarget
{
	int x, y, w, h;
	int cx, cy;
};

// Implemented in Lawn/PspBoardControls.cpp: exposes non-Widget GameButtons
// (AwardScreen, SeedChooserScreen) and seed cards for D-Pad snapping.
void PspCollectExtraUiTargets(PspUiTarget* outTargets, int& outCount, int maxTargets);

} // namespace Sexy

#endif // PSP_PLATFORM
