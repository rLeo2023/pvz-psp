#ifdef PSP_PLATFORM

// La conversion vive integrada en PspGsTexture.cpp porque el GE solo consume
// dos formatos (RGBA4444 y CLUT8) y no hace falta exponer los helpers de
// empaquetado de paletas del GS.

#include "PspTextureConversion.h"

#endif // PSP_PLATFORM
