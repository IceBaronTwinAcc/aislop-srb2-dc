#ifndef __SRB2DC_PVR_H__
#define __SRB2DC_PVR_H__

#include "../../doomdef.h"
#include "../../hardware/hw_drv.h"

boolean PVR_SetMode(INT32 width, INT32 height);
void PVR_FinishUpdate(boolean waitvbl);
void PVR_Shutdown(void);
// TA/ISP error types: ISP cache overflow (render side), vertex parameter
// buffer overflow, object pointer buffer overflow, input error, input FIFO
// overflow.
#define PVR_TA_ERROR_TYPES 5
typedef struct
{
	UINT32 vertex_peak_kb, vertex_size_kb;
	UINT32 opb_peak_kb, opb_size_kb;
	UINT32 errors[PVR_TA_ERROR_TYPES];
} pvr_ta_stats_t;
void PVR_GetTAStats(pvr_ta_stats_t *stats);
// Texture VRAM that level precaching may still fill.
size_t PVR_TexturePrecacheRoom(void);

EXPORT void HWRAPI(PVRSetPalette) (RGBA_t *palette, RGBA_t *gamma);

#endif
