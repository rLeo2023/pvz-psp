set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR mips)

# Marca la plataforma para que CMakeLists.txt tome la rama PSP.
set(PSP TRUE)

if(DEFINED ENV{PSPDEV})
    set(PSPDEV $ENV{PSPDEV})
elseif(DEFINED PSPDEV)
    # Ya viene del cache/entorno de CMake.
else()
    set(PSPDEV "/usr/local/pspdev")
endif()

set(CMAKE_C_COMPILER   "${PSPDEV}/bin/psp-gcc")
set(CMAKE_CXX_COMPILER "${PSPDEV}/bin/psp-g++")
set(CMAKE_ASM_COMPILER "${PSPDEV}/bin/psp-gcc")

set(CMAKE_FIND_ROOT_PATH "${PSPDEV}/psp")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# pspsdk vive en psp/sdk (headers y libs de la SDK); psp/include y psp/lib son
# para los ports (zlib, png, jpeg, SDL...). El driver de psp-gcc solo agrega
# psp/include por defecto, asi que la ruta de pspsdk va explicita.
set(PSP_SDK_INCLUDE "${PSPDEV}/psp/sdk/include")
set(PSP_SDK_LIB     "${PSPDEV}/psp/sdk/lib")

# -G0: no meter datos pequenos en $gp; el runtime de PSP no lo espera.
# evita promociones silenciosas a double en un
# CPU sin FPU de doble precision (Allegrex solo tiene FPU simple + VFPU).
set(CMAKE_C_FLAGS_INIT   "-G0 -O2 -fsingle-precision-constant -fno-math-errno")
set(CMAKE_CXX_FLAGS_INIT "-G0 -O2 -fsingle-precision-constant -fno-math-errno")


# CMake no conoce el formato .elf de PSP para try_compile; le decimos que el
# compilador funciona sin ejecutar binarios.
set(CMAKE_C_COMPILER_WORKS TRUE)
set(CMAKE_CXX_COMPILER_WORKS TRUE)
