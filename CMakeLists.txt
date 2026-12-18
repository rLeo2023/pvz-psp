cmake_minimum_required(VERSION 3.10)

project(re-plants-vs-zombies LANGUAGES C CXX ASM)

# One logging switch for every target. Pass -DSEXY_LOG_LEVEL=0/1/2 to CMake.
# The compiler only sees SEXY_LOG_LEVEL; platform-specific aliases are not used.
if(NOT DEFINED SEXY_LOG_LEVEL)
	if(PS2 OR PSP)
		set(SEXY_LOG_LEVEL 0 CACHE STRING "Logging verbosity (0=off, 1=normal, 2=verbose)")
	else()
		set(SEXY_LOG_LEVEL 1 CACHE STRING "Logging verbosity (0=off, 1=normal, 2=verbose)")
	endif()
endif()
set_property(CACHE SEXY_LOG_LEVEL PROPERTY STRINGS 0 1 2)
if(NOT SEXY_LOG_LEVEL MATCHES "^[012]$")
	message(FATAL_ERROR "SEXY_LOG_LEVEL must be 0, 1, or 2")
endif()

file(GLOB SOURCES
	*.cpp
	SexyAppFramework/*.cpp
	SexyAppFramework/graphics/*.cpp
	SexyAppFramework/imagelib/*.cpp
	SexyAppFramework/misc/*.cpp
	SexyAppFramework/paklib/*.cpp
	SexyAppFramework/sound/*.cpp
	SexyAppFramework/widget/*.cpp
	#SexyAppFramework/ogg/*.c
	SexyAppFramework/fcaseopen/*.c
	Sexy.TodLib/*.cpp
	Lawn/*.cpp
	Lawn/Widget/*.cpp
	Lawn/System/*.cpp
	SexyAppFramework/LawnProject.rc
)

# Keep the console streaming definition reader explicit so an existing build tree
# notices the sources even though the main source list uses a plain GLOB.
list(APPEND SOURCES
	${CMAKE_CURRENT_SOURCE_DIR}/Sexy.TodLib/DefinitionStreaming.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/Sexy.TodLib/DefinitionStreamDecoder.cpp
)
list(REMOVE_DUPLICATES SOURCES)

# these files are included and must not be built in the project
list(REMOVE_ITEM SOURCES
	${CMAKE_CURRENT_SOURCE_DIR}/Sexy.TodLib/TodDrawTriangle.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/Sexy.TodLib/TodDrawTriangleInc.cpp
)

set(NO_GLEW OFF)
set(LOW_MEMORY OFF)
set(DOWNSCALE_COUNT 1)
if(NINTENDO_WII)
	# Wii's malloc heap is ~53 MB. Full reanimation preloading consumes about
	# 50 MB before the title screen, so definitions must load on demand.
	set(NO_GLEW ON)
	set(LOW_MEMORY ON)
	set(DOWNSCALE_COUNT 1)
	list(REMOVE_ITEM SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLSoundInstance.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLMusicInterface.cpp
	)
	file(GLOB WII_OPENGX_SOURCES CONFIGURE_DEPENDS
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/opengx/src/*.c
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/opengx/src/*.cpp
	)
	list(APPEND SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/pvz_wii_main.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/Window.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/Input.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc/graphics/GLInterface.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/WiiEarlyInit.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/WiiHeap.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/WiiCursor.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/gx_wii.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/sound/WiiSoundManager.cpp
		# The on-screen keyboard is shared with PS2 now and lives in
		# SexyAppFramework/widget, which the common glob already picks up.
		${WII_OPENGX_SOURCES}
	)
	list(APPEND PLAT_INCLUDES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii
		# Reuse platform-neutral GLInterface declarations for now; Wii supplies
		# the GL implementation through OpenGX and gets its own .cpp backend.
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/opengx/include
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/wii/opengx/src
	)
elseif(PS2)
	set(NO_GLEW ON)
	set(LOW_MEMORY ON)
	# Must stay 1: IMG_DOWNSCALE>1 halves *logical* image dims, but the game
	# has no global coordinate scaling — reanim transforms and hardcoded
	# 800x600 positions stay full-res, so everything renders scattered at
	# half size. VRAM/RAM savings come from the texture-level downscale in
	# the PS2 texture backend instead (PS2_GS_TEXTURE_SHRINK_SHIFT), which is
	# invisible to game-side layout.
	set(DOWNSCALE_COUNT 1)
	list(REMOVE_ITEM SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLSoundManager.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLSoundInstance.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLMusicInterface.cpp
	)
	include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ps2_embed_irx.cmake)

	set(PS2_IRX_BLOBS ${CMAKE_CURRENT_BINARY_DIR}/ps2_irx_blobs.c)
	ps2_embed_irx(${PS2_IRX_BLOBS}
		$ENV{PS2SDK}/iop/irx/usbd.irx
		$ENV{PS2SDK}/iop/irx/usbhdfsd.irx
		# USB HID mouse driver: a usbd client like the mass-storage drivers,
		# polled over SIF RPC from Input.cpp (libmouse EE client).
		$ENV{PS2SDK}/iop/irx/ps2mouse.irx
		$ENV{PS2SDK}/iop/irx/audsrv.irx
		# Modern BDM USB stack (real hardware): iomanX+fileXio route newlib IO
		# to iomanX devices; bdm+bdmfs_fatfs+usbmass_bd replace the legacy
		# usbhdfsd, which wedges under sustained load on real consoles.
		$ENV{PS2SDK}/iop/irx/iomanX.irx
		$ENV{PS2SDK}/iop/irx/fileXio.irx
		$ENV{PS2SDK}/iop/irx/bdm.irx
		$ENV{PS2SDK}/iop/irx/bdmfs_fatfs.irx
		$ENV{PS2SDK}/iop/irx/usbmass_bd.irx
		# CD/DVD (or mounted ISO) boot: cdfs exposes the disc as "cdfs:/..."
		# (case-insensitive, forward slashes) so assets read cleanly, unlike the
		# raw cdrom0: paths that mangle subdirs and need uppercase + ";1".
		$ENV{PS2SDK}/iop/irx/cdfs.irx
	)
	list(APPEND SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/main_pvz_ps2.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/CrashHandler_ps2.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2TextureConversion.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2ImageMemory.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2VramAllocator.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2PadState.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2IoLock.c
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2Trace.c
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2AssetIndex.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Window.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Ps2GraphicsInterface.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Ps2GsClutCache.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Ps2GsCommandBuffer.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Ps2GsRenderer.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/graphics/Ps2GsTexture.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Input.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/Ps2PvzServices.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2/sound/Ps2SoundManager.cpp
		${PS2_IRX_BLOBS}
	)
	list(APPEND PLAT_INCLUDES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/ps2
	)
elseif(PSP)
    set(NO_GLEW ON)
    set(LOW_MEMORY ON)
    set(DOWNSCALE_COUNT 1)
    list(REMOVE_ITEM SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLSoundManager.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLSoundInstance.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/sound/SDLMusicInterface.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/Lawn/Ps2BoardControls.cpp
    )
    list(APPEND SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/main_pvz_psp.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/PspServices.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/PspVramAllocator.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/PspTextureConversion.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/graphics/PspGraphicsInterface.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/graphics/PspGsTexture.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/graphics/PspRenderer.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/Window.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/Input.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp/sound/PspSoundManager.cpp
    )
    list(APPEND PLAT_INCLUDES
        ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/psp
    )
    # (gc-sections descartado: rompe psp-fixup-imports "no nid section found")
elseif(NINTENDO_SWITCH)
	set(NO_GLEW ON)
	set(VORBIS_LIBS vorbisfile vorbis)
	list(APPEND SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/switch/graphics/Window.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/switch/graphics/GLInterface.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/switch/Input.cpp
	)
	list(APPEND PLAT_INCLUDES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/switch
	)
elseif(NINTENDO_3DS)
	set(NO_GLEW ON)
	set(LOW_MEMORY ON)
	set(DOWNSCALE_COUNT 2)
	ctr_add_shader_library(colored ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds/graphics/colored.v.pica)
	ctr_add_shader_library(textured ${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds/graphics/textured.v.pica)
	dkp_add_embedded_binary_library(shaders colored textured)
	list(APPEND SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds/graphics/Window.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds/graphics/GLInterface.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds/Input.cpp
	)
	list(APPEND PLAT_INCLUDES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/3ds
	)
else()
	set(VORBIS_LIBS vorbisfile vorbis)
	list(APPEND SOURCES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc/graphics/Window.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc/graphics/GLInterface.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc/Input.cpp
	)
	list(APPEND PLAT_INCLUDES
		${CMAKE_CURRENT_SOURCE_DIR}/SexyAppFramework/platform/pc
	)
endif()

option(CONSOLE "Show console on Windows" ON)

find_package(ZLIB REQUIRED)
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
if (NOT PS2 AND NOT NINTENDO_WII AND NOT PSP)
	find_package(SDL2 REQUIRED)
	if (NOT NO_GLEW)
		find_package(GLEW REQUIRED)
	endif()
endif()

if (NOT PS2 AND NOT NINTENDO_WII AND NOT PSP)
	set(SDL_MIXER_X_STATIC ON CACHE BOOL "Build static library of SDL Mixer X" FORCE)
	set(SDL_MIXER_X_SHARED OFF CACHE BOOL "Build shared library of SDL Mixer X" FORCE)
	set(USE_MIDI OFF CACHE BOOL "SDL Mixer X midi" FORCE)
	set(USE_MODPLUG OFF CACHE BOOL "SDL Mixer X modplug" FORCE)
	set(USE_XMP OFF CACHE BOOL "SDL Mixer X xmp" FORCE)
	set(USE_OPUS OFF CACHE BOOL "SDL Mixer X opus" FORCE)
	set(USE_DRFLAC OFF CACHE BOOL "SDL Mixer X flac" FORCE)
	set(USE_PXTONE OFF CACHE BOOL "SDL Mixer X pxtone" FORCE)
	add_subdirectory(SexyAppFramework/sound/SDL-Mixer-X)
endif()

add_executable(re-plants-vs-zombies ${SOURCES})
# Directorios de inclusión globales para que cualquier archivo encuentre los includes de PSP y SDL falsos
include_directories(
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/SexyAppFramework
    ${PLAT_INCLUDES}
)
if (NOT PS2 AND NOT NINTENDO_WII AND NOT PSP)
	target_include_directories(re-plants-vs-zombies PRIVATE ${SDL2_INCLUDE_DIRS})
endif()
if (PSP)
	# Release PSP build: _DEBUG turns every TOD_ASSERT into a call to
	# TodAssertFailed/TodTraceMemory and bakes debug-only strings/paths into
	# the EBOOT. Keep the release image lean.
	target_compile_definitions(re-plants-vs-zombies PRIVATE SEXY_LOG_LEVEL=${SEXY_LOG_LEVEL})
else()
	target_compile_definitions(re-plants-vs-zombies PRIVATE _DEBUG SEXY_LOG_LEVEL=${SEXY_LOG_LEVEL})
endif()

if (PS2)
	target_compile_definitions(re-plants-vs-zombies PRIVATE PS2_PLATFORM)
	target_compile_options(re-plants-vs-zombies PRIVATE -include SDL.h)
	target_link_options(re-plants-vs-zombies PRIVATE
		-Wl,--wrap=printf -Wl,--wrap=puts -Wl,--wrap=putchar
		-Wl,--wrap=__cxa_throw
		-Wl,--wrap=_Znwj -Wl,--wrap=_Znaj
		-Wl,--wrap=free)
endif()

if (NINTENDO_WII)
	target_compile_definitions(re-plants-vs-zombies PRIVATE
		WII_PLATFORM
		NINTENDO_WII
		WII_TEXTURE_RGB5A3=0
	)
	target_compile_options(re-plants-vs-zombies PRIVATE
		-include SDL.h
		-mcpu=750
		-meabi
		-mhard-float
		-ffunction-sections
		-fdata-sections
	)
endif()

if (LOW_MEMORY)
	target_compile_definitions(re-plants-vs-zombies PRIVATE LOW_MEMORY)
endif()
target_compile_definitions(re-plants-vs-zombies PRIVATE IMG_DOWNSCALE=${DOWNSCALE_COUNT})

if (NINTENDO_WII)
	target_link_libraries(re-plants-vs-zombies
		jpeg png z
		asnd fat wiiuse bte ogc m
	)
elseif (PS2)
	target_link_libraries(re-plants-vs-zombies
		jpeg png z
		gskit gskit_toolkit dmakit
		pad mouse graph dma vux
		eedebug "-ldebug" "-lkernel"
		audsrv patches mc
		fileXio cdvd
		m
	)
elseif (PSP)
	target_link_libraries(re-plants-vs-zombies
		jpeg png z
		# Nada de pspkernel aca: esa libreria es para modulos kernel y tambien
		# exporta memset/strlen/sprintf como imports. Al ir antes que libc, el
		# linker las resolvia como stubs vacios (jr ra) y el primer memset
		# devolvia basura. libpspuser, que el spec de psp-gcc ya enlaza al
		# final, trae los stubs de kernel que necesita una app de usuario.
		m
		pspgu pspge pspdisplay pspctrl pspaudio psppower psprtc pspvfpu pspmp3 psputility
	)
else()
	target_link_libraries(re-plants-vs-zombies jpeg png z SDL2_mixer_ext_Static openmpt mpg123 \({VORBIS_LIBS} ogg\){SDL2_LIBRARIES} ${GLEW_LIBRARIES})
endif()

if (NINTENDO_WII)
	set_target_properties(re-plants-vs-zombies PROPERTIES
		OUTPUT_NAME "pvz_wii"
		SUFFIX ".elf"
	)
	target_link_options(re-plants-vs-zombies PRIVATE
		-mcpu=750
		-meabi
		-mhard-float
		-Wl,--gc-sections
		-Wl,--wrap=printf -Wl,--wrap=puts -Wl,--wrap=putchar
	)
	find_program(ELF2DOL elf2dol HINTS "$ENV{DEVKITPRO}/tools/bin")
	if(ELF2DOL)
		add_custom_command(TARGET re-plants-vs-zombies POST_BUILD
			COMMAND ${ELF2DOL}
				$
				$/boot.dol
			COMMENT "Creating Wii boot.dol"
		)
	endif()
elseif (WIN32)
	target_link_options(re-plants-vs-zombies PRIVATE -static -static-libgcc -static-libstdc++)
	target_link_libraries(re-plants-vs-zombies opengl32 ws2_32 ddraw dinput8 dxguid dxerr8 user32 gdi32 winmm imm32 shlwapi)
	target_compile_definitions(re-plants-vs-zombies PRIVATE WINDOWS)

	if(NOT CONSOLE)
		target_link_options(re-plants-vs-zombies PRIVATE -mwindows)
	endif()
elseif (PS2)
	set_target_properties(re-plants-vs-zombies PROPERTIES OUTPUT_NAME "pvz_ps2" SUFFIX ".elf")
	target_compile_options(re-plants-vs-zombies PRIVATE
		-O2
		-ffunction-sections
		-fdata-sections
	)
	target_link_options(re-plants-vs-zombies PRIVATE -Wl,--gc-sections)
	find_program(PS2_STRIP mips64r5900el-ps2-elf-strip)
	if (PS2_STRIP)
		add_custom_command(TARGET re-plants-vs-zombies POST_BUILD
			COMMAND \({CMAKE_COMMAND} -E copy\) $/pvz_ps2_syms.elf
			COMMAND \({PS2_STRIP} --strip-all\)
			COMMENT "Saving pvz_ps2_syms.elf + stripping pvz_ps2.elf"
		)
	endif()
elseif (PSP)
    set_target_properties(re-plants-vs-zombies PROPERTIES OUTPUT_NAME "pvz_psp" SUFFIX ".elf")
    target_compile_definitions(re-plants-vs-zombies PRIVATE PSP_PLATFORM)
    # psp-gcc solo agrega $PSPDEV/psp/include por defecto; los headers de
    # pspsdk (pspgu.h, pspctrl.h...) y sus libs viven en psp/sdk.
    target_include_directories(re-plants-vs-zombies PRIVATE
        $ENV{PSPDEV}/psp/sdk/include
    )
    target_link_directories(re-plants-vs-zombies PRIVATE
        $ENV{PSPDEV}/psp/sdk/lib
    )
    target_compile_options(re-plants-vs-zombies PRIVATE
        -include ${CMAKE_SOURCE_DIR}/SexyAppFramework/platform/psp/SDL.h
        -Os
        -fsingle-precision-constant
        -fno-math-errno
        -flto
        -ffunction-sections
        -fdata-sections
        -Wno-class-memaccess
    )
    target_link_options(re-plants-vs-zombies PRIVATE
        -flto
        # The compile side uses -Os, but with -flto the real codegen happens at
        # link time and was picking up CMAKE_CXX_FLAGS_RELEASE's -O3. Optimize
        # the final image for size too (this game has plenty of CPU headroom).
        -Os
    )
    # --gc-sections was tried with a KEEP script for the NID/stub sections; the
    # link and psp-fixup-imports pass, but the resulting EBOOT black-screens at
    # boot (LTO/ld drops code reachable only through indirect references), so
    # it stays disabled until that is understood.
    # Nada de --gc-sections en PSP: ld descarta .rodata.sceNid junto con los
    # stubs de imports que solo referencia el loader, y el EBOOT salta a una
    # direccion sin parchear (Bad Execution Address en el primer syscall).
    # psp-fixup-imports necesita esa seccion para reescribir cada stub.

    # EBOOT.PBP. Los slots son PARAM.SFO, ICON0.PNG, ICON1.PMF, PIC0.PNG,
    # PIC1.PNG, SND0.AT3, DATA.PSP, DATA.PSF. El icono del XMB y el fondo salen
    # de img/ (PIC0.png es 480x272, o sea del tamaño del wallpaper, asi que va
    # tambien en PIC1, que es el que muestra la XMB).
    # Hot paths con -O2 -fomit-frame-pointer para ganar ~10-20% de CPU en oleadas
    # grandes manteniendo -Os en el resto para no inflar el EBOOT.
    set_source_files_properties(
        SexyAppFramework/platform/psp/graphics/PspRenderer.cpp
        SexyAppFramework/platform/psp/graphics/PspGsTexture.cpp
        SexyAppFramework/platform/psp/graphics/PspGraphicsInterface.cpp
        SexyAppFramework/platform/psp/sound/PspSoundManager.cpp
        SexyAppFramework/imagelib/ImageLib.cpp
        Sexy.TodLib/Reanimator.cpp
        Sexy.TodLib/TodParticle.cpp
        Sexy.TodLib/TodCommon.cpp
        SexyAppFramework/graphics/Graphics.cpp
        Lawn/Board.cpp
        Lawn/Zombie.cpp
        Lawn/Plant.cpp
        Lawn/Projectile.cpp
        PROPERTIES COMPILE_OPTIONS "-O2;-fomit-frame-pointer"
    )

    find_program(PSP_MKSFOEX mksfoex HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_MKSFO mksfo HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_PACKPBP pack-pbp HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_FIXUP_IMPORTS psp-fixup-imports HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_PRXGEN psp-prxgen HINTS "$ENV{PSPDEV}/bin")
    find_program(PSP_STRIP psp-strip HINTS "$ENV{PSPDEV}/bin")
    if (PSP_MKSFOEX)
        set(PSP_SFO_CMD ${PSP_MKSFOEX} -d MEMSIZE=1)
    elseif (PSP_MKSFO)
        set(PSP_SFO_CMD ${PSP_MKSFO})
    endif()
    # BUILD_PRX + MEMSIZE=1: en PSP-2000/3000/Go/Street el kernel solo desbloquea
    # los 64 MB (~52 MB libres) si DATA.PSP es un PRX relocalizable. En PSP-1000
    # el CFW ignora MEMSIZE=1 de forma segura y corre en los 24 MB estandar.
    if (PSP_PRXGEN AND EXISTS "$ENV{PSPDEV}/psp/sdk/lib/prxspecs")
        target_link_options(re-plants-vs-zombies PRIVATE
            -specs=$ENV{PSPDEV}/psp/sdk/lib/prxspecs
            -Wl,-q,-T$ENV{PSPDEV}/psp/sdk/lib/linkfile.prx
            $ENV{PSPDEV}/psp/sdk/lib/prxexports.o
        )
        if (PSP_SFO_CMD AND PSP_PACKPBP)
            add_custom_command(TARGET re-plants-vs-zombies POST_BUILD
                COMMAND ${PSP_FIXUP_IMPORTS} $<TARGET_FILE:re-plants-vs-zombies>
                COMMAND ${PSP_PRXGEN} $<TARGET_FILE:re-plants-vs-zombies> ${CMAKE_CURRENT_BINARY_DIR}/pvz_psp.prx
                COMMAND ${PSP_SFO_CMD} "Plants vs. Zombies" ${CMAKE_CURRENT_BINARY_DIR}/PARAM.SFO
                COMMAND ${PSP_PACKPBP} ${CMAKE_CURRENT_BINARY_DIR}/EBOOT.PBP
                    ${CMAKE_CURRENT_BINARY_DIR}/PARAM.SFO
                    ${CMAKE_CURRENT_SOURCE_DIR}/img/ICON1.png
                    NULL
                    NULL
                    ${CMAKE_CURRENT_SOURCE_DIR}/img/PIC0.png
                    NULL
                    ${CMAKE_CURRENT_BINARY_DIR}/pvz_psp.prx
                    NULL
                COMMENT "Empaquetando EBOOT.PBP (PRX + MEMSIZE=1)"
            )
        endif()
    elseif (PSP_SFO_CMD AND PSP_PACKPBP)
        add_custom_command(TARGET re-plants-vs-zombies POST_BUILD
            COMMAND ${PSP_STRIP} --strip-unneeded $<TARGET_FILE:re-plants-vs-zombies>
            COMMAND ${PSP_FIXUP_IMPORTS} $<TARGET_FILE:re-plants-vs-zombies>
            COMMAND ${PSP_SFO_CMD} "Plants vs. Zombies" ${CMAKE_CURRENT_BINARY_DIR}/PARAM.SFO
            COMMAND ${PSP_PACKPBP} ${CMAKE_CURRENT_BINARY_DIR}/EBOOT.PBP
                ${CMAKE_CURRENT_BINARY_DIR}/PARAM.SFO
                ${CMAKE_CURRENT_SOURCE_DIR}/img/ICON1.png
                NULL
                NULL
                ${CMAKE_CURRENT_SOURCE_DIR}/img/PIC0.png
                NULL
                $<TARGET_FILE:re-plants-vs-zombies>
                NULL
            COMMENT "Empaquetando EBOOT.PBP"
        )
    endif()
elseif (NINTENDO_SWITCH)
	target_link_libraries(re-plants-vs-zombies glad EGL glapi drm_nouveau)
	nx_generate_nacp(re-plants-vs-zombies.nacp
		NAME "Plants vs. Zombies"
		AUTHOR "PopCap Games, Unofficial Switch port by Headshotnoby"
		VERSION "0.1"
	)
	nx_create_nro(re-plants-vs-zombies
		NACP re-plants-vs-zombies.nacp
		ICON ${CMAKE_CURRENT_SOURCE_DIR}/icon-switch.jpg
	)
elseif (NINTENDO_3DS)
	target_link_libraries(re-plants-vs-zombies citro3d shaders)
	ctr_generate_smdh(re-plants-vs-zombies.smdh
		NAME "Plants vs. Zombies"
		DESCRIPTION "GOTY Edition"
		AUTHOR "PopCap Games, Unofficial 3DS port by Headshotnoby"
		VERSION "0.1"
		ICON "${CMAKE_CURRENT_SOURCE_DIR}/icon-3ds.png"
	)
	ctr_create_3dsx(re-plants-vs-zombies
		SMDH re-plants-vs-zombies.smdh
	)
else()
	target_link_libraries(re-plants-vs-zombies GL)
endif()
