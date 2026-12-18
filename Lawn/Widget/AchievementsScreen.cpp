// @Patoke: implement file
#include "AchievementsScreen.h"
#include "../Board.h"
#include "GameButton.h"
#include "GameSelector.h"
#include "../../LawnApp.h"
#include "AlmanacDialog.h"
#include "../../Resources.h"
#include "../System/Music.h"
#include "../../GameConstants.h"
#include "../System/PlayerInfo.h"
#include "../System/ProfileMgr.h"
#include "../../Sexy.TodLib/TodFoley.h"
#include "../../Sexy.TodLib/TodDebug.h"
#include "graphics/Font.h"
#include "../../Sexy.TodLib/Reanimator.h"
#include "../../Sexy.TodLib/TodParticle.h"
#include "widget/Dialog.h"
#include "widget/WidgetManager.h"

// Fixed widget-local hitbox (800px art space); never mutate on scroll because
// Draw/MouseDown/MouseUp already receive widget-local coordinates.
static const Rect kBackButtonRect(120, 35, 130, 80);

AchievementItem gAchievementList[MAX_ACHIEVEMENTS] = {
	{ "Home Lawn Security", "Complete Adventure Mode." },
	{ "Nobel Peas Prize", "Get the golden sunflower trophy." },
	{ "Better Off Dead", "Get to a streak of 10 in I, Zombie Endless" },
	{ "China Shop", "Get to a streak of 15 in Vasebreaker Endless" },
	{ "SPUDOW!", "Blow up a zombie using a Potato Mine." },
	{ "Explodonator", "Take out 10 full-sized zombies with a single Cherry Bomb." },
	{ "Morticulturalist", "Collect all 49 plants (including plants from Crazy Dave's shop)." },
	{ "Don't Pea in the Pool", "Complete a daytime pool level without using pea shooters of any kind." },
	{ "Roll Some Heads", "Bowl over 5 zombies with the same wall-nut." },
	{ "Grounded", "Defeat a normal roof level without using any catapult plants." },
	{ "Zombologist", "Discover the Yeti zombie." },
	{ "Penny Pincher", "Pick up 30 coins in a row on a single level without letting any disappear." },
	{ "Sunny Days", "Get 8000 sun during a single level." },
	{ "Popcorn Party", "Defeat 2 Gargantuars with Corn Cob missiles in a single level." },
	{ "Good Morning", "Complete a daytime level by planting only Mushrooms and Coffee Beans." },
	{ "No Fungus Among Us", "Complete a nighttime level without planting any Mushrooms." },
	{ "Beyond the Grave", "Beat all 20 mini games." },
	{ "Immortal", "Survive 20 waves of pure zombie ferocity." },
	{ "Towering Wisdom", "Grow the Tree of Wisdom to 100 feet." },
	{ "Mustache Mode", "Enable Mustache Mode" }
};

// GOTY @Patoke: 0x401000
AchievementsWidget::AchievementsWidget(LawnApp* theApp) {
	mApp = theApp;
	mWidth = theApp ? theApp->mWidth : BOARD_WIDTH;
	int aChinaH = IMAGE_ACHEESEMENTS_CHINA ? IMAGE_ACHEESEMENTS_CHINA->mHeight : 600;
	int aBgH = IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG ? IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG->mHeight : 600;
	mHeight = aChinaH + aBgH + 15700;
	mScrollDirection = -1;
	mScrollValue = 0;
	mDefaultScrollValue = 30;
	mScrollDecay = 1;
	mDidPressMoreButton = false;
	int aRockW = IMAGE_ACHEESEMENTS_MORE_ROCK ? (IMAGE_ACHEESEMENTS_MORE_ROCK->mWidth - 25) : 100;
	int aRockH = IMAGE_ACHEESEMENTS_MORE_ROCK ? (IMAGE_ACHEESEMENTS_MORE_ROCK->mHeight - 50) : 100;
	if (aRockW < 40) aRockW = 40;
	if (aRockH < 40) aRockH = 40;
	mMoreRockRect = Rect(710, 470, aRockW, aRockH);
}

// GOTY @Patoke: 0x4010E0
AchievementsWidget::~AchievementsWidget() {

}

void AchievementsWidget::ResetScroll() {
	mScrollDirection = -1;
	mScrollValue = 0;
	mDidPressMoreButton = false;
}

void AchievementsWidget::ExitToGameSelector() {
	ResetScroll();
	if (!mApp || !mApp->mGameSelector)
		return;
	mApp->mGameSelector->SlideTo(0, 0);
	if (mApp->mGameSelector->mWidgetManager)
		mApp->mGameSelector->mWidgetManager->SetFocus(mApp->mGameSelector);
}

// GOTY @Patoke: 0x401A10
void AchievementsWidget::Update() {
#ifdef PS2_PLATFORM
	static int sAchievementsUpdateLogs = 0;
	bool aLogAchievementsUpdate = sAchievementsUpdateLogs < 16;
	if (aLogAchievementsUpdate)
	{
		sAchievementsUpdateLogs++;
		TodHesitationTrace("ACHUPDATE begin ptr=%p y=%d scroll=%d visible=%d",
			this, mY, mScrollValue, mVisible ? 1 : 0);
	}
#endif
	if (mScrollValue <= 0)
	{
#ifdef PS2_PLATFORM
		if (aLogAchievementsUpdate)
			TodHesitationTrace("ACHUPDATE end early ptr=%p", this);
#endif
		return;
	}

	if (mScrollValue > mDefaultScrollValue)
		mScrollValue = mDefaultScrollValue;

	mScrollValue -= mScrollDecay;

	int aNewY = mY + mScrollValue * mScrollDirection;
	if (aNewY >= -1)
		aNewY = -1;

	int aMaxScroll = 2 * mApp->mHeight + 50 - mHeight;
	if (aNewY <= aMaxScroll)
		aNewY = aMaxScroll;

	mY = aNewY;
	if (mY >= -1 && mScrollDirection > 0)
	{
		mDidPressMoreButton = false;
		mScrollValue = 0;
	}

	if (mScrollValue <= 0)
		mScrollValue = 0;
#ifdef PS2_PLATFORM
	if (aLogAchievementsUpdate)
		TodHesitationTrace("ACHUPDATE end ptr=%p y=%d scroll=%d", this, mY, mScrollValue);
#endif
}

// GOTY @Patoke: 0x401160
void AchievementsWidget::Draw(Graphics* g) {
	int aVisibleTop = -mY;
	int aVisibleBottom = aVisibleTop + mApp->mHeight;

	// Fill full widescreen viewport with dark earth so sidebars never expose GameSelector
	g->SetColor(Color(24, 15, 9));
	g->FillRect(0, aVisibleTop, mWidth, mApp->mHeight);

	g->Translate(WIDE_PAD, 0);

	int aHeight = IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG ? IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG->mHeight : 600;
	if (IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG && 0 < aVisibleBottom && aHeight > aVisibleTop)
		g->DrawImage(IMAGE_SELECTORSCREEN_ACHIEVEMENTS_BG, 0, 0);

	if (IMAGE_ACHEESEMENTS_HOLE_TILE)
	{
		int aTileH = IMAGE_ACHEESEMENTS_HOLE_TILE->mHeight;
		for (int i = 1; i <= 70; i++)
		{
			int aTileY = aHeight * i;
			if (aTileY < aVisibleBottom && aTileY + aTileH > aVisibleTop)
				g->DrawImage(IMAGE_ACHEESEMENTS_HOLE_TILE, 0, aTileY);
		}
	}

	if (IMAGE_ACHEESEMENTS_BOOKWORM && 1125 < aVisibleBottom && 1125 + IMAGE_ACHEESEMENTS_BOOKWORM->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_BOOKWORM, 0, 1125);
	if (IMAGE_ACHEESEMENTS_BEJEWELED && 2250 < aVisibleBottom && 2250 + IMAGE_ACHEESEMENTS_BEJEWELED->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_BEJEWELED, 0, 2250);
	if (IMAGE_ACHEESEMENTS_CHUZZLE && 4500 < aVisibleBottom && 4500 + IMAGE_ACHEESEMENTS_CHUZZLE->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_CHUZZLE, 0, 4500);
	if (IMAGE_ACHEESEMENTS_PEGGLE && 6750 < aVisibleBottom && 6750 + IMAGE_ACHEESEMENTS_PEGGLE->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_PEGGLE, 0, 6750);
	if (IMAGE_ACHEESEMENTS_PIPE && 9000 < aVisibleBottom && 9000 + IMAGE_ACHEESEMENTS_PIPE->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_PIPE, 0, 9000);
	if (IMAGE_ACHEESEMENTS_ZUMA && 11250 < aVisibleBottom && 11250 + IMAGE_ACHEESEMENTS_ZUMA->mHeight > aVisibleTop)
		g->DrawImage(IMAGE_ACHEESEMENTS_ZUMA, 0, 11250);

	if (IMAGE_ACHEESEMENTS_CHINA)
	{
		int aChinaY = mHeight - IMAGE_ACHEESEMENTS_CHINA->mHeight - 650;
		if (aChinaY < aVisibleBottom && aChinaY + IMAGE_ACHEESEMENTS_CHINA->mHeight > aVisibleTop)
			g->DrawImage(IMAGE_ACHEESEMENTS_CHINA, 0, aChinaY);
	}

	int aLocalMouseX = mWidgetManager ? (mWidgetManager->mLastMouseX - mX - WIDE_PAD) : -1000;
	int aLocalMouseY = mWidgetManager ? (mWidgetManager->mLastMouseY - mY) : -1000;

	if (IMAGE_ACHEESEMENTS_BACK_HIGHLIGHT && kBackButtonRect.Contains(aLocalMouseX, aLocalMouseY))
		g->DrawImage(IMAGE_ACHEESEMENTS_BACK_HIGHLIGHT, 128, 55);

	for (int i = 0; i < MAX_ACHIEVEMENTS; i++) {
		int aCurrAchievementOff = 57 * int(i / 2);
		int aImageYPos = 178 + aCurrAchievementOff;
		if (aImageYPos >= aVisibleBottom || aImageYPos + 76 <= aVisibleTop)
			continue;

		bool aHasAchievement = (mApp && mApp->mPlayerInfo) ? mApp->mPlayerInfo->mEarnedAchievements[i] : false;

		int aImageXPos = i % 2 == 0 ? 120 : 410;
		int aTextXPos = aImageXPos + 70;
		int aTextYPos = aImageYPos + 16;

		// Achievement images
		if (IMAGE_ACHEESEMENTS_ICONS)
		{
			Rect aSrcRect(70 * (i % 7), 70 * (i / 7), 70, 70);
			Rect aDestRect(aImageXPos, aImageYPos, 56, 56);

			g->SetColorizeImages(true);
			g->SetColor(aHasAchievement ? Color(255, 255, 255) : Color(255, 255, 255, 32));

			g->DrawImage(IMAGE_ACHEESEMENTS_ICONS, aDestRect, aSrcRect);
			g->SetColorizeImages(false);
		}

		// Achievement titles
		g->SetFont(FONT_DWARVENTODCRAFT15);
		g->SetColor(Color(21, 175, 0));

		g->DrawString(gAchievementList[i].name, aTextXPos, aTextYPos);

		// Achievement descriptions
		Rect aPos = Rect(aTextXPos, aTextYPos + 3, 212, 60);

		g->SetFont(FONT_DWARVENTODCRAFT12);
		g->SetColor(Color(255, 255, 255));

		g->WriteWordWrapped(aPos, gAchievementList[i].description, 12);
	}

	int aRockH = IMAGE_ACHEESEMENTS_MORE_ROCK ? IMAGE_ACHEESEMENTS_MORE_ROCK->mHeight : 150;
	if (450 < aVisibleBottom && 450 + aRockH > aVisibleTop)
	{
		if (IMAGE_ACHEESEMENTS_MORE_ROCK)
			g->DrawImage(IMAGE_ACHEESEMENTS_MORE_ROCK, 700, 450);

		bool aIsHighlight = mMoreRockRect.Contains(aLocalMouseX, aLocalMouseY);
		Image* aBtnImg = nullptr;
		if (mDidPressMoreButton)
			aBtnImg = aIsHighlight ? IMAGE_ACHEESEMENTS_TOP_BUTTON_HIGHLIGHT : IMAGE_ACHEESEMENTS_TOP_BUTTON;
		else
			aBtnImg = aIsHighlight ? IMAGE_ACHEESEMENTS_MORE_BUTTON_HIGHLIGHT : IMAGE_ACHEESEMENTS_MORE_BUTTON;
		if (aBtnImg)
			g->DrawImage(aBtnImg, 700, 450);
	}

	g->Translate(-WIDE_PAD, 0);
}

// GOTY @Patoke: 0x4019D0
void AchievementsWidget::KeyDown(KeyCode theKey) {
	if (theKey == KEYCODE_ESCAPE) {
		mApp->PlaySample(SOUND_GRAVEBUTTON);
		ExitToGameSelector();
		return;
	}
	if (theKey == KEYCODE_UP) {
		mScrollValue = mDefaultScrollValue;
		mScrollDirection = 1;
	}
	else if (theKey == KEYCODE_DOWN) {
		mScrollValue = mDefaultScrollValue;
		mScrollDirection = -1;
	}
}

// GOTY @Patoke: 0x4017F0
void AchievementsWidget::MouseDown(int x, int y, int theClickCount) {
	if (theClickCount < 0)
		return;
	Point aPos(x - WIDE_PAD, y);
	if (kBackButtonRect.Contains(aPos))
		mApp->PlaySample(SOUND_GRAVEBUTTON);

	if (mMoreRockRect.Contains(aPos))
		mApp->PlaySample(SOUND_GRAVEBUTTON);
}

// GOTY @Patoke: 0x401890
void AchievementsWidget::MouseUp(int x, int y, int theClickCount) {
	// Right-click (Circle/Square on PSP) exits cleanly from any scroll position
	if (theClickCount < 0) {
		mApp->PlaySample(SOUND_GRAVEBUTTON);
		ExitToGameSelector();
		return;
	}

	Point aPos(x - WIDE_PAD, y);
	if (kBackButtonRect.Contains(aPos)) {
		ExitToGameSelector();
		return;
	}

	if (mMoreRockRect.Contains(aPos)) {
		mDidPressMoreButton = !mDidPressMoreButton;
		mScrollDirection = mDidPressMoreButton ? -1 : 1;
		mScrollValue = mDidPressMoreButton ? 20 : 30;
	}
}

// GOTY @Patoke: 0x4019A0
void AchievementsWidget::MouseWheel(int theDelta) {
	mScrollValue = mDefaultScrollValue;

	if (theDelta > 0)
		mScrollDirection = 1;
	else if (theDelta < 0)
		mScrollDirection = -1;
}

// GOTY @Patoke: 0x459670
void ReportAchievement::GiveAchievement(LawnApp* theApp, int theAchievement, bool theForceGive) {
	// todo @Patoke: finish adding the achievement give events
	if (!theApp->mPlayerInfo)
		return;

	if (theApp->mPlayerInfo->mEarnedAchievements[theAchievement])
		return;

	theApp->mPlayerInfo->mEarnedAchievements[theAchievement] = true;

	if (!theForceGive)
		return;

	std::string aAchievementName = gAchievementList[theAchievement].name;
	aAchievementName.append(" Achievement!");

	if (theApp->mBoard)
		theApp->mBoard->DisplayAdvice(aAchievementName, MESSAGE_STYLE_ACHIEVEMENT, AdviceType::ADVICE_NONE);
	theApp->PlaySample(SOUND_ACHIEVEMENT);
}

// GOTY @Patoke: 0x44D5B0
void ReportAchievement::AchievementInitForPlayer(LawnApp* theApp) {
	if (!theApp || !theApp->mPlayerInfo)
		return;
	// @windowslover1234, for whatever reason, these three checks cause crashes on Windows, but not Linux.
	if (theApp->HasFinishedAdventure()) {
		GiveAchievement(theApp, AchievementId::HomeSecurity, true);
	}

	if (theApp->EarnedGoldTrophy()) {
		GiveAchievement(theApp, AchievementId::NovelPeasPrize, true);
	}

	if (theApp->CanSpawnYetis()) {
		GiveAchievement(theApp, AchievementId::Zombologist, true);
	}

	int aTreeSize = theApp->mPlayerInfo->mChallengeRecords[GAMEMODE_TREE_OF_WISDOM - GAMEMODE_SURVIVAL_NORMAL_STAGE_1];
	if (aTreeSize >= 100) {
		GiveAchievement(theApp, AchievementId::ToweringWisdom, true);
	}

	bool aGiveAchievement = true;
	for (int i = STORE_ITEM_PLANT_GATLINGPEA; i <= STORE_ITEM_PLANT_IMITATER; i++) {
		if (theApp->SeedTypeAvailable(SeedType(i)))
			aGiveAchievement = false;
	}

	if (aGiveAchievement) {
		GiveAchievement(theApp, AchievementId::Morticulturalist, aGiveAchievement);
	}
}
