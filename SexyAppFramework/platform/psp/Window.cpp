#ifdef PSP_PLATFORM

#include <pspdisplay.h>
#include <pspgu.h>

#include "SexyAppBase.h"
#include "graphics/GLInterface.h"
#include "graphics/GLImage.h"
#include "widget/WidgetManager.h"
#include "PspConfig.h"
#include "PspVramAllocator.h"

using namespace Sexy;

void SexyAppBase::MakeWindow()
{
	if (!mWindow)
	{
		// El modo de display lo fija la salida del LCD. sceGuInit se encarga
		// del resto del estado del GE en PspRendererInit (lo llama
		// GLInterface::Init desde InitGLInterface).
		sceDisplaySetMode(0, PSP_FB_WIDTH, PSP_FB_HEIGHT);

		mWindow = reinterpret_cast<void*>(1);
		mContext = reinterpret_cast<void*>(1);
	}

	if (!mGLInterface)
	{
		mGLInterface = new GLInterface(this);
		InitGLInterface();
	}

	mActive = true;
	mMinimized = false;
	mPhysMinimized = false;

	ReInitImages();

	mWidgetManager->mImage = mGLInterface->GetScreenImage();
	mWidgetManager->MarkAllDirty();

	mGLInterface->UpdateViewport();
	mWidgetManager->Resize(mScreenBounds, mGLInterface->mPresentationRect);
}

#endif // PSP_PLATFORM
