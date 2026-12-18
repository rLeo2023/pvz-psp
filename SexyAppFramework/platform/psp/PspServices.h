#pragma once

#ifdef PSP_PLATFORM

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Rutas del port PSP.
//
// El EBOOT corre normalmente con cwd = carpeta del juego en la Memory Stick,
// pero algunos lanzadores (ARK, ISO) arrancan con otra cwd. argv[0] trae la ruta
// del EBOOT y es la fuente mas fiable; si no sirve, se usa getcwd.
//
// Devuelve true si encontro un directorio con main.pak.
bool PspInitPaths(const char* theArgv0);

// Prefijo absoluto de la carpeta del juego, terminado en '/'.
const char* PspGetAppDir(void);

// Prefijo de guardado (carpeta del juego + userdata/), terminado en '/'.
const char* PspGetSaveDir(void);

// True si se pudo abrir main.pak en la carpeta detectada.
bool PspAssetsAvailable(void);

#ifdef __cplusplus
}
#endif

#endif // PSP_PLATFORM
