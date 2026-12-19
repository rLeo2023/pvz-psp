#ifdef PSP_PLATFORM

#include <pspctrl.h>
#include <pspkernel.h>
#include <math.h>

#include "SexyAppBase.h"
#include "misc/KeyCodes.h"
#include "widget/WidgetManager.h"
#include "widget/ButtonWidget.h"
#include "widget/Checkbox.h"
#include "widget/Slider.h"
#include "widget/VirtualKeyboard.h"
#include "PspConfig.h"
#include "PspPadState.h"
#include "PspVramAllocator.h"

namespace Sexy
{

static float sCursorX = PSP_FB_WIDTH * 0.5f;
static float sCursorY = PSP_FB_HEIGHT * 0.5f;
static bool sCursorInitialized = false;
static bool sPadReady = false;
static unsigned int sPrevButtons = 0;

// Published for Lawn/PspBoardControls.cpp: the pad edges accumulate here and
// are drained by PspPadConsumeEdges once the board controls have read them.
static PspPadSnapshot sPadSnapshot = { 0, 0, 0 };
static bool sPadBoardMode = false;
static bool sPadCircleIsShovel = false;

const PspPadSnapshot& PspPadGetSnapshot()
{
	return sPadSnapshot;
}

void PspPadConsumeEdges()
{
	sPadSnapshot.mPressed = 0;
	sPadSnapshot.mReleased = 0;
}

bool PspPadBoardMode()
{
	return sPadBoardMode;
}

void PspPadSetBoardMode(bool theActive)
{
	sPadBoardMode = theActive;
}

bool PspPadCircleIsShovel()
{
	return sPadCircleIsShovel;
}

void PspPadSetCircleIsShovel(bool theShovel)
{
	sPadCircleIsShovel = theShovel;
}

static void EnsureCursorInitialized()
{
	if (sCursorInitialized)
		return;

	SexyAppBase* app = gSexyAppBase;
	if (app && app->mWidgetManager &&
		app->mWidgetManager->mMouseSourceRect.mWidth > 0)
	{
		const Rect& aRect = app->mWidgetManager->mMouseSourceRect;
		sCursorX = aRect.mX + aRect.mWidth * 0.5f;
		sCursorY = aRect.mY + aRect.mHeight * 0.5f;
	}

	sCursorInitialized = true;
}

void PspGetCursorPos(float& x, float& y)
{
	EnsureCursorInitialized();
	x = sCursorX;
	y = sCursorY;
}

static void SendMouseMove(SexyAppBase* app, int x, int y)
{
	if (!app->mMouseIn)
		app->mMouseIn = true;

	int rx = x;
	int ry = y;
	app->mWidgetManager->RemapMouse(rx, ry);
	app->mLastUserInputTick = app->mLastTimerTime;
	app->mWidgetManager->MouseMove(rx, ry);
}

static void SendMouseButton(SexyAppBase* app, int x, int y, int button, bool down)
{
	int rx = x;
	int ry = y;
	app->mWidgetManager->RemapMouse(rx, ry);
	app->mLastUserInputTick = app->mLastTimerTime;
	app->mWidgetManager->MouseMove(rx, ry);
	if (down)
		app->mWidgetManager->MouseDown(rx, ry, button);
	else
		app->mWidgetManager->MouseUp(rx, ry, button);
}

static void SendKey(SexyAppBase* app, KeyCode key, bool down)
{
	app->mLastUserInputTick = app->mLastTimerTime;
	if (down)
		app->mWidgetManager->KeyDown(key);
	else
		app->mWidgetManager->KeyUp(key);
}

static void SetCursorPos(SexyAppBase* app, float x, float y)
{
	EnsureCursorInitialized();

	// El cursor no sale del area 4:3: fuera de ella hay barras negras y
	// RemapMouse devolveria coordenadas de widget fuera del tablero.
	float minX = 0.0f, minY = 0.0f;
	float maxX = PSP_FB_WIDTH - 1.0f, maxY = PSP_FB_HEIGHT - 1.0f;
	if (app && app->mWidgetManager && app->mWidgetManager->mMouseSourceRect.mWidth > 0)
	{
		const Rect& aRect = app->mWidgetManager->mMouseSourceRect;
		minX = (float)aRect.mX;
		minY = (float)aRect.mY;
		maxX = (float)(aRect.mX + aRect.mWidth - 1);
		maxY = (float)(aRect.mY + aRect.mHeight - 1);
	}

	if (x < minX) x = minX;
	if (y < minY) y = minY;
	if (x > maxX) x = maxX;
	if (y > maxY) y = maxY;

	sCursorX = x;
	sCursorY = y;
	SendMouseMove(app, (int)x, (int)y);
}

static void MoveCursor(SexyAppBase* app, float dx, float dy)
{
	EnsureCursorInitialized();
	if (dx == 0.0f && dy == 0.0f)
		return;
	SetCursorPos(app, sCursorX + dx, sCursorY + dy);
}

// Declared in PspPadState.h; used by Lawn/PspBoardControls.cpp to snap the
// cursor to lawn cells. Widget space (800x600) -> screen coordinates is the
// inverse of WidgetManager::RemapMouse.
void PspWarpCursorToGamePos(int theGameX, int theGameY)
{
	SexyAppBase* app = gSexyAppBase;
	if (app == NULL || app->mWidgetManager == NULL)
		return;

	WidgetManager* aManager = app->mWidgetManager;
	if (aManager->mMouseDestRect.mWidth <= 0 || aManager->mMouseDestRect.mHeight <= 0)
		return;

	float aScreenX = (float)(theGameX - aManager->mMouseDestRect.mX) * aManager->mMouseSourceRect.mWidth
		/ aManager->mMouseDestRect.mWidth + aManager->mMouseSourceRect.mX;
	float aScreenY = (float)(theGameY - aManager->mMouseDestRect.mY) * aManager->mMouseSourceRect.mHeight
		/ aManager->mMouseDestRect.mHeight + aManager->mMouseSourceRect.mY;
	SetCursorPos(app, aScreenX, aScreenY);
}

static void InitPad()
{
	if (sPadReady)
		return;

	sceCtrlSetSamplingCycle(0);
	sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
	sPadReady = true;
}

static float Axis(unsigned char value, float deadZone)
{
	float aValue = ((float)value - 128.0f) / 127.0f;
	if (aValue > 1.0f) aValue = 1.0f;
	if (aValue < -1.0f) aValue = -1.0f;
	if (fabsf(aValue) < deadZone)
		return 0.0f;

	// Respuesta cuadratica: permite ajuste fino con poca inclinacion y sigue
	// llegando rapido al maximo.
	return aValue * fabsf(aValue);
}

static void CollectUiTargets(WidgetContainer* container, int offX, int offY,
	int screenW, int screenH, PspUiTarget* outTargets, int& outCount, int maxTargets)
{
	if (!container || outCount >= maxTargets)
		return;

	for (WidgetList::iterator it = container->mWidgets.begin(); it != container->mWidgets.end(); ++it)
	{
		Widget* w = *it;
		if (!w || !w->mVisible || w->mDisabled)
			continue;

		const int absX = offX + w->mX;
		const int absY = offY + w->mY;

		if (w->mMouseVisible && w->mWidth > 0 && w->mHeight > 0 &&
			absX + w->mWidth > 0 && absX < screenW &&
			absY + w->mHeight > 0 && absY < screenH)
		{
			if (dynamic_cast<ButtonWidget*>(w) != NULL ||
				dynamic_cast<Checkbox*>(w) != NULL ||
				dynamic_cast<Slider*>(w) != NULL)
			{
				if (outCount < maxTargets)
				{
					int cx = absX + w->mWidth / 2;
					int cy = absY + w->mHeight / 2;
					if (cx < 0) cx = 0;
					if (cx >= screenW) cx = screenW - 1;
					if (cy < 0) cy = 0;
					if (cy >= screenH) cy = screenH - 1;
					outTargets[outCount].x = absX;
					outTargets[outCount].y = absY;
					outTargets[outCount].w = w->mWidth;
					outTargets[outCount].h = w->mHeight;
					outTargets[outCount].cx = cx;
					outTargets[outCount].cy = cy;
					++outCount;
				}
			}
		}

		CollectUiTargets(w, absX, absY, screenW, screenH, outTargets, outCount, maxTargets);
	}
}

static bool SnapCursorToWidget(SexyAppBase* app, int dirX, int dirY)
{
	if (!app || !app->mWidgetManager)
		return false;

	WidgetManager* aManager = app->mWidgetManager;
	PspUiTarget aTargets[96];
	int aCount = 0;

	if (aManager->mBaseModalWidget != NULL)
	{
		bool aReachedModal = false;
		for (WidgetList::iterator it = aManager->mWidgets.begin(); it != aManager->mWidgets.end(); ++it)
		{
			Widget* w = *it;
			if (w == aManager->mBaseModalWidget)
				aReachedModal = true;
			if (!aReachedModal || !w || !w->mVisible || w->mDisabled)
				continue;

			const int absX = w->mX;
			const int absY = w->mY;
			if (w->mMouseVisible && w->mWidth > 0 && w->mHeight > 0 &&
				(dynamic_cast<ButtonWidget*>(w) != NULL ||
				 dynamic_cast<Checkbox*>(w) != NULL ||
				 dynamic_cast<Slider*>(w) != NULL))
			{
				if (aCount < 96)
				{
					aTargets[aCount].x = absX;
					aTargets[aCount].y = absY;
					aTargets[aCount].w = w->mWidth;
					aTargets[aCount].h = w->mHeight;
					aTargets[aCount].cx = absX + w->mWidth / 2;
					aTargets[aCount].cy = absY + w->mHeight / 2;
					++aCount;
				}
			}
			CollectUiTargets(w, absX, absY, app->mWidth, app->mHeight, aTargets, aCount, 96);
		}
	}
	else
	{
		CollectUiTargets(aManager, 0, 0, app->mWidth, app->mHeight, aTargets, aCount, 96);
		PspCollectExtraUiTargets(aTargets, aCount, 96);
	}

	if (aCount == 0)
		return false;

	const int curX = aManager->mLastMouseX;
	const int curY = aManager->mLastMouseY;

	int curIdx = -1;
	for (int i = 0; i < aCount; ++i)
	{
		if (curX >= aTargets[i].x && curX < aTargets[i].x + aTargets[i].w &&
			curY >= aTargets[i].y && curY < aTargets[i].y + aTargets[i].h)
		{
			curIdx = i;
			break;
		}
	}

	int bestIdx = -1;
	float bestScore = 1e9f;
	for (int i = 0; i < aCount; ++i)
	{
		if (i == curIdx)
			continue;
		const float vx = (float)(aTargets[i].cx - curX);
		const float vy = (float)(aTargets[i].cy - curY);
		const float proj = vx * (float)dirX + vy * (float)dirY;
		if (proj <= 6.0f)
			continue;
		const float perp = fabsf(vx * (float)dirY - vy * (float)dirX);
		const float score = proj + perp * 2.5f;
		if (score < bestScore)
		{
			bestScore = score;
			bestIdx = i;
		}
	}

	// Si el cursor no esta sobre ningun boton y no hay candidato en esa direccion,
	// saltar al boton mas cercano en pantalla.
	if (bestIdx < 0 && curIdx < 0)
	{
		float bestDist = 1e9f;
		for (int i = 0; i < aCount; ++i)
		{
			const float vx = (float)(aTargets[i].cx - curX);
			const float vy = (float)(aTargets[i].cy - curY);
			const float d = vx * vx + vy * vy;
			if (d < bestDist)
			{
				bestDist = d;
				bestIdx = i;
			}
		}
	}

	if (bestIdx >= 0)
		PspWarpCursorToGamePos(aTargets[bestIdx].cx, aTargets[bestIdx].cy);

	return true;
}

static void ProcessPadInput(SexyAppBase* app, const SceCtrlData& pad)
{
	const unsigned int held = pad.Buttons;
	const unsigned int pressed = held & ~sPrevButtons;
	const unsigned int released = sPrevButtons & ~held;
	sPrevButtons = held;

	// Publish the pad snapshot consumed by Lawn/PspBoardControls.cpp (cell
	// snap, seed cycling, shovel). Edges accumulate until ConsumeEdges drains
	// them, so a press that lands between game updates is not lost.
	sPadSnapshot.mHeld = held;
	sPadSnapshot.mPressed |= pressed;
	sPadSnapshot.mReleased |= released;

	const bool aBoardMode = PspPadBoardMode();

	// Teclado en pantalla: secuestra D-Pad/Cross/Triangle mientras el jugador lo
	// maneja con botones. En modo puntero devuelve false y todo sigue normal.
	unsigned int aNav = 0;
	if (held & PSP_CTRL_LEFT)     aNav |= VKNAV_LEFT;
	if (held & PSP_CTRL_RIGHT)    aNav |= VKNAV_RIGHT;
	if (held & PSP_CTRL_UP)       aNav |= VKNAV_UP;
	if (held & PSP_CTRL_DOWN)     aNav |= VKNAV_DOWN;
	if (held & PSP_CTRL_CROSS)    aNav |= VKNAV_ACCEPT;
	if (held & PSP_CTRL_TRIANGLE) aNav |= VKNAV_BACK;

	if (VirtualKeyboardFeedNav(aNav))
	{
		if (pressed || released)
			app->mLastUserInputTick = app->mLastTimerTime;
		return;
	}

	// Movimiento: stick analogico libre en todo momento. En modo tablero el
	// D-Pad salta por celdas (PspBoardControls). En menus y dialogos el D-Pad
	// salta directamente al boton/control mas cercano en esa direccion (y solo
	// cae a movimiento libre si la pantalla actual no tiene botones).
	const float step = 4.0f;
	float dx = Axis(pad.Lx, 0.15f) * step;
	float dy = Axis(pad.Ly, 0.15f) * step;
	MoveCursor(app, dx, dy);

	if (!aBoardMode)
	{
		static unsigned int sMenuRepeatDir = 0;
		static uint32_t sMenuNextRepeatUs = 0;
		const unsigned int aDpadMask = PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT;
		const unsigned int aHeldDir = held & aDpadMask;
		const unsigned int aPressedDir = pressed & aDpadMask;
		const uint32_t aNowUs = sceKernelGetSystemTimeLow();

		int aStepX = 0, aStepY = 0;
		if (aPressedDir != 0)
		{
			aStepX = ((aPressedDir & PSP_CTRL_RIGHT) != 0) - ((aPressedDir & PSP_CTRL_LEFT) != 0);
			aStepY = ((aPressedDir & PSP_CTRL_DOWN) != 0) - ((aPressedDir & PSP_CTRL_UP) != 0);
			sMenuRepeatDir = aHeldDir;
			sMenuNextRepeatUs = aNowUs + 220000u; // 220 ms delay inicial
		}
		else if (aHeldDir != 0 && aHeldDir == sMenuRepeatDir &&
		         (int32_t)(aNowUs - sMenuNextRepeatUs) >= 0)
		{
			aStepX = ((aHeldDir & PSP_CTRL_RIGHT) != 0) - ((aHeldDir & PSP_CTRL_LEFT) != 0);
			aStepY = ((aHeldDir & PSP_CTRL_DOWN) != 0) - ((aHeldDir & PSP_CTRL_UP) != 0);
			sMenuNextRepeatUs = aNowUs + 85000u; // 85 ms repeticion rapida
		}
		else if (aHeldDir == 0)
		{
			sMenuRepeatDir = 0;
		}

		if (aStepX != 0 || aStepY != 0)
		{
			if (!SnapCursorToWidget(app, aStepX, aStepY))
				MoveCursor(app, (float)aStepX * step * 2.0f, (float)aStepY * step * 2.0f);
		}
		else if (aHeldDir != 0)
		{
			// Si la pantalla no tiene botones ni objetivos, permitir arrastre continuo suave.
			PspUiTarget aProbe[1];
			int aProbeCount = 0;
			if (app->mWidgetManager->mBaseModalWidget == NULL)
			{
				CollectUiTargets(app->mWidgetManager, 0, 0, app->mWidth, app->mHeight, aProbe, aProbeCount, 1);
				if (aProbeCount == 0)
					PspCollectExtraUiTargets(aProbe, aProbeCount, 1);
				if (aProbeCount == 0)
				{
					const int hx = ((aHeldDir & PSP_CTRL_RIGHT) != 0) - ((aHeldDir & PSP_CTRL_LEFT) != 0);
					const int hy = ((aHeldDir & PSP_CTRL_DOWN) != 0) - ((aHeldDir & PSP_CTRL_UP) != 0);
					MoveCursor(app, (float)hx * step, (float)hy * step);
				}
			}
		}
	}

	// Cross = click izquierdo siempre (plantar / recoger / botones).
	if (pressed & PSP_CTRL_CROSS)
		SendMouseButton(app, (int)sCursorX, (int)sCursorY, 1, true);
	if (released & PSP_CTRL_CROSS)
		SendMouseButton(app, (int)sCursorX, (int)sCursorY, 1, false);

	// Square: en tablero recoge todos los soles/monedas (PspBoardControls);
	// en menus/dialogos funciona como click derecho.
	if (!aBoardMode)
	{
		if (pressed & PSP_CTRL_SQUARE)
			SendMouseButton(app, (int)sCursorX, (int)sCursorY, -1, true);
		if (released & PSP_CTRL_SQUARE)
			SendMouseButton(app, (int)sCursorX, (int)sCursorY, -1, false);
	}

	// Circle: pala en partidas normales con SeedBank visible (PspBoardControls);
	// click derecho (-1) en minijuegos sin pala (Zombiquarium, Beghouled) y menus.
	if (!PspPadCircleIsShovel())
	{
		if (pressed & PSP_CTRL_CIRCLE)
			SendMouseButton(app, (int)sCursorX, (int)sCursorY, -1, true);
		if (released & PSP_CTRL_CIRCLE)
			SendMouseButton(app, (int)sCursorX, (int)sCursorY, -1, false);
	}

	// Triangle: velocidad x2 en tablero (PspBoardControls); Escape en menus/dialogos.
	if (!aBoardMode)
	{
		if (pressed & PSP_CTRL_TRIANGLE)   SendKey(app, KEYCODE_ESCAPE, true);
		if (released & PSP_CTRL_TRIANGLE)  SendKey(app, KEYCODE_ESCAPE, false);
	}

	// Start: Enter en menus, Escape (pausa) en juego. Select = Tab.
	if (aBoardMode)
	{
		if (pressed & PSP_CTRL_START)  SendKey(app, KEYCODE_ESCAPE, true);
		if (released & PSP_CTRL_START) SendKey(app, KEYCODE_ESCAPE, false);
	}
	else
	{
		if (pressed & PSP_CTRL_START)  SendKey(app, KEYCODE_RETURN, true);
		if (released & PSP_CTRL_START) SendKey(app, KEYCODE_RETURN, false);
	}
	if (pressed & PSP_CTRL_SELECT)   SendKey(app, KEYCODE_TAB, true);
	if (released & PSP_CTRL_SELECT)  SendKey(app, KEYCODE_TAB, false);

	if (pressed || released || dx != 0.0f || dy != 0.0f)
		app->mLastUserInputTick = app->mLastTimerTime;
}

void SexyAppBase::InitInput()
{
	EnsureCursorInitialized();
	InitPad();
}

bool SexyAppBase::StartTextInput(std::string&)
{
	return VirtualKeyboardShow(this);
}

void SexyAppBase::StopTextInput()
{
	VirtualKeyboardHide(this);
}

bool SexyAppBase::ProcessDeferredMessages(bool)
{
	if (!mWidgetManager)
		return false;

	InitPad();

	SceCtrlData aPad;
	sceCtrlPeekBufferPositive(&aPad, 1);

	// Un stick sin calibrar puede devolver 0 al arrancar; el centro nominal de
	// PSP es 128 y el deadzone de Axis ya absorbe el ruido.
	ProcessPadInput(this, aPad);

	return false;
}

} // namespace Sexy

#endif // PSP_PLATFORM