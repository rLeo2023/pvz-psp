#ifdef PSP_PLATFORM

#include "PspBoardControls.h"

#include "../LawnApp.h"
#include "Board.h"
#include "Coin.h"
#include "CursorObject.h"
#include "SeedPacket.h"
#include "Widget/GameButton.h"
#include "Widget/AwardScreen.h"
#include "Widget/SeedChooserScreen.h"
#include "Sexy.TodLib/TodCommon.h"
#include "widget/WidgetManager.h"
#include "PspPadState.h"

#include <pspctrl.h>

using namespace Sexy;

// Where inside a cell the snapped cursor lands, from the cell's top-left.
// Any point inside the cell maps back to the same cell, so dead-center
// precision is unnecessary; these offsets stay inside every cell variant
// (100px lawn rows, 85px roof rows) without crossing into a neighbour.
static const int kCellOffsetX = 40;
static const int kCellOffsetY = 45;

static bool BoardControlsActive(LawnApp* theApp)
{
	Board* aBoard = theApp->mBoard;
	return aBoard != NULL
		&& theApp->mGameScene == GameScenes::SCENE_PLAYING
		&& !aBoard->mPaused
		&& theApp->GetDialogCount() == 0;
}

// A full click through the WidgetManager, so the Board sees exactly what a PC
// mouse click produces (hit tests, sounds, advice text). Only the game's idea
// of the mouse position visits the target — the on-screen cursor stays put —
// and the caller restores it right after with a MouseMove.
static void SynthesizeClick(LawnApp* theApp, int theX, int theY)
{
	theApp->mWidgetManager->MouseDown(theX, theY, 1);
	theApp->mWidgetManager->MouseUp(theX, theY, 1);
}

static void StepCursorCell(LawnApp* theApp, Board* theBoard, int theDX, int theDY)
{
	int aMouseX = theApp->mWidgetManager->mLastMouseX - theBoard->mX;
	int aMouseY = theApp->mWidgetManager->mLastMouseY - theBoard->mY;

	// KeepOnBoard only clamps the low side, so clamp the high side here too.
	int aOrigY = theBoard->PixelToGridYKeepOnBoard(aMouseX, aMouseY);
	if (aOrigY > MAX_GRID_SIZE_Y - 1) aOrigY = MAX_GRID_SIZE_Y - 1;

	int aGridX = theBoard->PixelToGridXKeepOnBoard(aMouseX, aMouseY) + theDX;
	if (aGridX < 0) aGridX = 0;
	if (aGridX > MAX_GRID_SIZE_X - 1) aGridX = MAX_GRID_SIZE_X - 1;

	int aGridY = aOrigY + theDY;
	if (aGridY < 0) aGridY = 0;
	if (aGridY > MAX_GRID_SIZE_Y - 1) aGridY = MAX_GRID_SIZE_Y - 1;

	// Dirt rows (unsodded early-adventure rows, the missing 6th row on 5-row
	// lawns) are part of the grid but not playable: a vertical step keeps
	// going in its direction until it finds a sodded row, and stays put when
	// there is none that way.
	if (theDY != 0)
	{
		while (aGridY >= 0 && aGridY <= MAX_GRID_SIZE_Y - 1
			&& theBoard->mPlantRow[aGridY] == PlantRowType::PLANTROW_DIRT)
			aGridY += theDY;
		if (aGridY < 0 || aGridY > MAX_GRID_SIZE_Y - 1)
			aGridY = aOrigY;
	}

	PspWarpCursorToGamePos(theBoard->mX + theBoard->GridToPixelX(aGridX, aGridY) + kCellOffsetX,
	                       theBoard->mY + theBoard->GridToPixelY(aGridX, aGridY) + kCellOffsetY);
}

static void CycleSeed(LawnApp* theApp, Board* theBoard, int theDir)
{
	SeedBank* aBank = theBoard->mSeedBank;
	if (aBank == NULL || aBank->mNumPackets <= 0)
		return;

	int aCurrent = -1;
	if (theBoard->mCursorObject->mCursorType == CursorType::CURSOR_TYPE_PLANT_FROM_BANK)
		aCurrent = theBoard->mCursorObject->mSeedBankIndex;

	// Walk the bank in theDir from the held packet (or from the matching end
	// when nothing is held), skipping packets that are recharging or
	// unaffordable, until we either find one or come back around.
	int aIndex = (aCurrent >= 0) ? aCurrent : ((theDir > 0) ? -1 : aBank->mNumPackets);
	for (int i = 0; i < aBank->mNumPackets; i++)
	{
		aIndex = (aIndex + theDir + aBank->mNumPackets) % aBank->mNumPackets;
		if (aIndex == aCurrent)
			return;

		SeedPacket* aPacket = &aBank->mSeedPackets[aIndex];
		if (!aPacket->CanPickUp())
			continue;

		int aMouseX = theApp->mWidgetManager->mLastMouseX;
		int aMouseY = theApp->mWidgetManager->mLastMouseY;

		// Return the held packet (or drop shovel) cleanly, then click the
		// scaled SeedBank position (matches kPspSeedBankScale = 1.07f in SeedPacket.cpp).
		if (aCurrent >= 0)
			theBoard->RefreshSeedPacketFromCursor();
		else if (theBoard->mCursorObject->mCursorType == CursorType::CURSOR_TYPE_SHOVEL)
			theBoard->ClearCursor();

		static constexpr float kSeedBankScale = 1.07f;
		int aClickX = theBoard->mX + aBank->mX +
			FloatRoundToInt((aPacket->mX + aPacket->mOffsetX + aPacket->mWidth * 0.5f) * kSeedBankScale);
		int aClickY = theBoard->mY + aBank->mY +
			FloatRoundToInt((aPacket->mY + aPacket->mHeight * 0.5f) * kSeedBankScale);
		SynthesizeClick(theApp, aClickX, aClickY);
		theApp->mWidgetManager->MouseMove(aMouseX, aMouseY);
		return;
	}
}

static void ToggleShovel(LawnApp* theApp, Board* theBoard)
{
	if (!theBoard->mShowShovel)
		return;

	// Swap a held seed for the shovel in one press; leave any other tool
	// (watering can, cob cannon target, ...) alone.
	CursorType aCursor = theBoard->mCursorObject->mCursorType;
	if (aCursor == CursorType::CURSOR_TYPE_PLANT_FROM_BANK)
		theBoard->RefreshSeedPacketFromCursor();
	else if (aCursor != CursorType::CURSOR_TYPE_NORMAL && aCursor != CursorType::CURSOR_TYPE_SHOVEL)
		return;

	int aMouseX = theApp->mWidgetManager->mLastMouseX;
	int aMouseY = theApp->mWidgetManager->mLastMouseY;

	// Clicking the shovel button picks the shovel up, and clicking it again
	// with the shovel in hand puts it back, so one button toggles.
	Rect aRect = theBoard->GetShovelButtonRect();
	SynthesizeClick(theApp, theBoard->mX + aRect.mX + aRect.mWidth / 2, theBoard->mY + aRect.mY + aRect.mHeight / 2);
	theApp->mWidgetManager->MouseMove(aMouseX, aMouseY);
}

static bool sPspFastForward = false;

bool PspIsFastForward()
{
	return sPspFastForward;
}

static void CollectAllCoins(Board* theBoard)
{
	Coin* aCoin = NULL;
	while (theBoard->IterateCoins(aCoin))
	{
		if (!aCoin->mDead && !aCoin->mIsBeingCollected && aCoin->mFadeCount == 0 &&
		    (aCoin->IsSun() || aCoin->IsMoney()))
		{
			aCoin->Collect();
		}
	}
}

void PspUpdateBoardControls(LawnApp* theApp)
{
	const bool aActive = BoardControlsActive(theApp);
	PspPadSetBoardMode(aActive);

	Board* aBoard = theApp->mBoard;
	const bool aCircleIsShovel = aActive && aBoard != NULL && aBoard->mShowShovel;
	PspPadSetCircleIsShovel(aCircleIsShovel);

	// Copy the edges, then always drain them: edges accumulated while a menu
	// or dialog was up must not fire as actions when the board comes back.
	const PspPadSnapshot& aPad = PspPadGetSnapshot();
	const unsigned int aPressed = aPad.mPressed;
	PspPadConsumeEdges();

	if (!aActive)
	{
		sPspFastForward = false;
		// Start en SeedChooserScreen inicia directamente la partida ("Let's Rock!").
		if ((aPressed & PSP_CTRL_START) &&
		    theApp->mGameScene == GameScenes::SCENE_LEVEL_INTRO &&
		    theApp->mSeedChooserScreen != NULL &&
		    theApp->mSeedChooserScreen->mVisible &&
		    theApp->mSeedChooserScreen->mStartButton != NULL &&
		    !theApp->mSeedChooserScreen->mStartButton->mDisabled &&
		    theApp->GetDialogCount() == 0)
		{
			theApp->mSeedChooserScreen->OnStartButton();
		}
		return;
	}

	if (aBoard == NULL)
		return;

	const int aDX = ((aPressed & PSP_CTRL_RIGHT) != 0) - ((aPressed & PSP_CTRL_LEFT) != 0);
	const int aDY = ((aPressed & PSP_CTRL_DOWN) != 0) - ((aPressed & PSP_CTRL_UP) != 0);
	if (aDX != 0 || aDY != 0)
		StepCursorCell(theApp, aBoard, aDX, aDY);

	if (aPressed & PSP_CTRL_RTRIGGER)
		CycleSeed(theApp, aBoard, 1);
	else if (aPressed & PSP_CTRL_LTRIGGER)
		CycleSeed(theApp, aBoard, -1);

	if (aCircleIsShovel && (aPressed & PSP_CTRL_CIRCLE))
		ToggleShovel(theApp, aBoard);

	if (aPressed & PSP_CTRL_SQUARE)
		CollectAllCoins(aBoard);

	if (aPressed & PSP_CTRL_TRIANGLE)
		sPspFastForward = !sPspFastForward;
}

static void PspAddTargetRect(PspUiTarget* outTargets, int& outCount, int maxTargets,
	int x, int y, int w, int h, int screenW, int screenH)
{
	if (outCount >= maxTargets || w <= 0 || h <= 0)
		return;
	if (x + w <= 0 || x >= screenW || y + h <= 0 || y >= screenH)
		return;
	int cx = x + w / 2;
	int cy = y + h / 2;
	if (cx < 0) cx = 0;
	if (cx >= screenW) cx = screenW - 1;
	if (cy < 0) cy = 0;
	if (cy >= screenH) cy = screenH - 1;
	outTargets[outCount].x = x;
	outTargets[outCount].y = y;
	outTargets[outCount].w = w;
	outTargets[outCount].h = h;
	outTargets[outCount].cx = cx;
	outTargets[outCount].cy = cy;
	++outCount;
}

static void PspAddGameButtonTarget(GameButton* btn, PspUiTarget* outTargets, int& outCount,
	int maxTargets, int screenW, int screenH)
{
	if (!btn || btn->mDisabled || btn->mBtnNoDraw || btn->mWidth <= 0 || btn->mHeight <= 0)
		return;
	int ox = 0, oy = 0;
	if (btn->mParentWidget)
	{
		Point aPos = btn->mParentWidget->GetAbsPos();
		ox = aPos.mX;
		oy = aPos.mY;
	}
	PspAddTargetRect(outTargets, outCount, maxTargets,
		ox + btn->mX, oy + btn->mY, btn->mWidth, btn->mHeight, screenW, screenH);
}

namespace Sexy
{

void PspCollectExtraUiTargets(PspUiTarget* outTargets, int& outCount, int maxTargets)
{
	if (!gLawnApp || outCount >= maxTargets)
		return;
	const int screenW = gLawnApp->mWidth;
	const int screenH = gLawnApp->mHeight;

	// AwardScreen ("Next Level" / "Continue" / "Main Menu" son GameButton, no Widget)
	if (gLawnApp->mAwardScreen && gLawnApp->mAwardScreen->mVisible)
	{
		AwardScreen* aw = gLawnApp->mAwardScreen;
		PspAddGameButtonTarget(aw->mStartButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(aw->mContinueButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(aw->mMenuButton, outTargets, outCount, maxTargets, screenW, screenH);
		return;
	}

	// SeedChooserScreen ("Choose Your Plants": cartas de plantas + banco superior + botones)
	if (gLawnApp->mSeedChooserScreen && gLawnApp->mSeedChooserScreen->mVisible &&
	    gLawnApp->mSeedChooserScreen->mChooseState == SeedChooserState::CHOOSE_NORMAL)
	{
		SeedChooserScreen* sc = gLawnApp->mSeedChooserScreen;
		Point aBase = sc->GetAbsPos();

		for (SeedType aSeed = SeedType::SEED_PEASHOOTER;
		     aSeed < SeedType::NUM_SEEDS_IN_CHOOSER;
		     aSeed = (SeedType)(aSeed + 1))
		{
			if (!gLawnApp->SeedTypeAvailable(aSeed))
				continue;
			const ChosenSeed& cs = sc->mChosenSeeds[aSeed];
			if (cs.mSeedState == ChosenSeedState::SEED_PACKET_HIDDEN)
				continue;
			PspAddTargetRect(outTargets, outCount, maxTargets,
				aBase.mX + cs.mX, aBase.mY + cs.mY,
				SEED_PACKET_WIDTH, SEED_PACKET_HEIGHT, screenW, screenH);
		}

		PspAddGameButtonTarget(sc->mStartButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mRandomButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mViewLawnButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mStoreButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mAlmanacButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mMenuButton, outTargets, outCount, maxTargets, screenW, screenH);
		PspAddGameButtonTarget(sc->mImitaterButton, outTargets, outCount, maxTargets, screenW, screenH);
	}
}

} // namespace Sexy

#endif // PSP_PLATFORM
