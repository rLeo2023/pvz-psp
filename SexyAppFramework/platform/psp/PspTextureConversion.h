#pragma once

#ifdef PSP_PLATFORM

#include <stdint.h>

// Formatos fuente que el motor entrega al backend de texturas. No son formatos
// del GE: son la descripcion del buffer que llega desde MemoryImage, y el
// backend los convierte a RGBA4444 o a indices de paleta.
enum PspSourcePixelFormat
{
	PSP_SRC_BGRA8888 = 0,
	PSP_SRC_RGBA8888,
	PSP_SRC_BGR888,
	PSP_SRC_RGB888,
	PSP_SRC_L8,
	PSP_SRC_LA88,
	PSP_SRC_BGRA4444_REV,
	PSP_SRC_RGB565
};

static inline int PspSourcePixelBytes(PspSourcePixelFormat format)
{
	switch (format)
	{
		case PSP_SRC_BGRA4444_REV:
		case PSP_SRC_RGB565:
			return 2;
		case PSP_SRC_L8:
			return 1;
		case PSP_SRC_LA88:
			return 2;
		case PSP_SRC_BGR888:
		case PSP_SRC_RGB888:
			return 3;
		default:
			return 4;
	}
}

// Decodifica un texel a BGRA8, que es el orden canonico interno.
static inline void PspDecodeSourcePixel(const uint8_t* src, PspSourcePixelFormat format, uint8_t bgra[4])
{
	switch (format)
	{
		case PSP_SRC_RGBA8888:
			bgra[0] = src[2]; bgra[1] = src[1]; bgra[2] = src[0]; bgra[3] = src[3];
			break;
		case PSP_SRC_BGR888:
			bgra[0] = src[0]; bgra[1] = src[1]; bgra[2] = src[2]; bgra[3] = 255;
			break;
		case PSP_SRC_RGB888:
			bgra[0] = src[2]; bgra[1] = src[1]; bgra[2] = src[0]; bgra[3] = 255;
			break;
		case PSP_SRC_L8:
			bgra[0] = src[0]; bgra[1] = src[0]; bgra[2] = src[0]; bgra[3] = 255;
			break;
		case PSP_SRC_LA88:
			bgra[0] = src[0]; bgra[1] = src[0]; bgra[2] = src[0]; bgra[3] = src[1];
			break;
		case PSP_SRC_BGRA4444_REV:
		{
			const uint16_t v = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
			bgra[0] = (uint8_t)((v & 0x000F) * 17);
			bgra[1] = (uint8_t)(((v >> 4) & 0x000F) * 17);
			bgra[2] = (uint8_t)(((v >> 8) & 0x000F) * 17);
			bgra[3] = (uint8_t)(((v >> 12) & 0x000F) * 17);
			break;
		}
		case PSP_SRC_RGB565:
		{
			const uint16_t v = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
			const uint8_t r5 = (uint8_t)((v >> 11) & 31);
			const uint8_t g6 = (uint8_t)((v >> 5) & 63);
			const uint8_t b5 = (uint8_t)(v & 31);
			bgra[0] = (uint8_t)((b5 << 3) | (b5 >> 2));
			bgra[1] = (uint8_t)((g6 << 2) | (g6 >> 4));
			bgra[2] = (uint8_t)((r5 << 3) | (r5 >> 2));
			bgra[3] = 255;
			break;
		}
		case PSP_SRC_BGRA8888:
		default:
			bgra[0] = src[0]; bgra[1] = src[1]; bgra[2] = src[2]; bgra[3] = src[3];
			break;
	}
}

// BGRA8 -> RGBA4444 del GE (R en bits 0-3, G en 4-7, B en 8-11, A en 12-15).
// Entrada: bgra[0]=B, [1]=G, [2]=R, [3]=A (orden BGRA8).
static inline uint16_t PspBgraTo4444(const uint8_t bgra[4])
{
	return (uint16_t)(((bgra[2] >> 4) & 0x0F) |       // R -> bits 0-3
	                  (((bgra[1] >> 4) & 0x0F) << 4) | // G -> bits 4-7
	                  (((bgra[0] >> 4) & 0x0F) << 8) | // B -> bits 8-11
	                  (((bgra[3] >> 4) & 0x0F) << 12)); // A -> bits 12-15
}

// Paleta del motor (0xAARRGGBB estándar) -> RGBA8888 del GE (0xAABBGGRR).
// El GE con GU_PSM_8888 espera cada entrada CLUT como 32 bits en orden
// RGBA (byte 0=R, 1=G, 2=B, 3=A). En little-endian eso es 0xAABBGGRR.
// La paleta del motor viene como 0xAARRGGBB, asi que hay que intercambiar R y B.
static inline uint32_t PspArgbToGu8888(uint32_t argb)
{
	const uint32_t r = (argb >> 16) & 0xFF;
	const uint32_t g = (argb >> 8) & 0xFF;
	const uint32_t b = argb & 0xFF;
	const uint32_t a = (argb >> 24) & 0xFF;
	return r | (g << 8) | (b << 16) | (a << 24);
}

#endif // PSP_PLATFORM
