// Emacs style mode select   -*- C++ -*-
//-----------------------------------------------------------------------------
//
// Copyright (C) 1998-2000 by DooM Legacy Team.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
//-----------------------------------------------------------------------------
/// \file
/// \brief 3D render mode functions

#ifndef __HWR_MAIN_H__
#define __HWR_MAIN_H__

#include "hw_data.h"
#include "hw_defs.h"

#include "../am_map.h"
#include "../d_player.h"
#include "../r_defs.h"

// Startup & Shutdown the hardware mode renderer
void HWR_Startup(void);
void HWR_Shutdown(void);

void HWR_clearAutomap(void);
void HWR_drawAMline(const fline_t *fl, INT32 color);
void HWR_FadeScreenMenuBack(UINT32 color, INT32 height);
void HWR_DrawConsoleBack(UINT32 color, INT32 height);
void HWR_RenderPlayerView(INT32 viewnumber, player_t *player);
#ifdef DC_RUNTIME_PROFILE
typedef struct
{
	UINT32 frame_count;
	UINT32 setup_us;
	UINT32 sky_us;
	UINT32 bsp_us;
	UINT32 aimpass_us; // extra BSP passes for pitched/wide-FOV views
	UINT32 aimpass_count; // how many frames triggered the extra passes
	UINT32 sprites_us;
	UINT32 transparent_us;
	UINT32 sprite_count;
	UINT32 drawnode_count;
	UINT32 patchcache_us; // time spent generating/uploading sprite patch
	                      // textures on a cache miss (hw_cache.c)
	UINT32 patchcache_miss_count;
	UINT32 sprite_lighting_us; // colormap/lightlevel lookup + HWR_Lighting()
	UINT32 sprite_transform_us; // billboard vertex transform math
	UINT32 sprite_draw_us; // HWD.pfnDrawPolygon() submission itself
	UINT32 sprite_wadcache_us; // W_CachePatchNum() lookup of the sw patch
	UINT32 sprite_mappedpatch_us; // HWR_GetMappedPatch() (includes
	                              // patchcache_us on a miss, plus the
	                              // cache-hit SetTexture()/bind overhead)
} dc_hwr_profile_t;

void HWR_ReadProfile(dc_hwr_profile_t *profile);
void HWR_AddPatchCacheProfile(UINT32 us);
#endif
void HWR_DrawViewBorder(INT32 clearlines);
void HWR_DrawFlatFill(INT32 x, INT32 y, INT32 w, INT32 h, lumpnum_t flatlumpnum);
UINT8 *HWR_GetScreenshot(void);
boolean HWR_Screenshot(const char *lbmname);
void HWR_InitTextureMapping(void);
void HWR_SetViewSize(void);
void HWR_DrawPatch(GLPatch_t *gpatch, INT32 x, INT32 y, INT32 option);
void HWR_DrawClippedPatch(GLPatch_t *gpatch, INT32 x, INT32 y, INT32 option);
void HWR_DrawTranslucentPatch(GLPatch_t *gpatch, INT32 x, INT32 y, INT32 option);
void HWR_DrawSmallPatch(GLPatch_t *gpatch, INT32 x, INT32 y, INT32 option, const UINT8 *colormap);
void HWR_DrawMappedPatch(GLPatch_t *gpatch, INT32 x, INT32 y, INT32 option, const UINT8 *colormap);
void HWR_MakePatch(const patch_t *patch, GLPatch_t *grPatch, GLMipmap_t *grMipmap);
#ifdef DC_PVR
void HWR_KeepPatchSource(lumpnum_t lumpnum, patch_t *patch);
#endif
void HWR_CreatePlanePolygons(INT32 bspnum);
void HWR_CreateStaticLightmaps(INT32 bspnum);
void HWR_PrepLevelCache(size_t pnumtextures);
void HWR_PrecacheLevelTextures(void);
void HWR_DrawFill(INT32 x, INT32 y, INT32 w, INT32 h, INT32 color);
void HWR_DrawPic(INT32 x,INT32 y,lumpnum_t lumpnum);

void HWR_AddCommands(void);
void HWR_CorrectSWTricks(void);
void transform(float *cx, float *cy, float *cz);
FBITFIELD HWR_TranstableToAlpha(INT32 transtablenum, FSurfaceInfo *pSurf);
void HWR_SetPaletteColor(INT32 palcolor);
INT32 HWR_GetTextureUsed(void);
#ifdef SHUFFLE
void HWR_DoPostProcessor(void);
void HWR_StartScreenWipe(void);
void HWR_EndScreenWipe(void);
void HWR_DoScreenWipe(void);
void HWR_PrepFadeToBlack(void);
void HWR_DrawIntermissionBG(void);
#endif

// This stuff is put here so MD2's can use them
UINT32 HWR_Lighting(INT32 light, UINT32 color, UINT32 fadecolor, boolean fogblockpoly, boolean plane);
FUNCMATH UINT8 LightLevelToLum(INT32 l);

extern CV_PossibleValue_t granisotropicmode_cons_t[];

extern consvar_t cv_grrenderquality;
extern consvar_t cv_grfov;
extern consvar_t cv_grmd2;
extern consvar_t cv_grfog;
extern consvar_t cv_grfogcolor;
extern consvar_t cv_grfogdensity;
extern consvar_t cv_grsoftwarefog;
extern consvar_t cv_hwrenderdist;
extern consvar_t cv_grgammared;
extern consvar_t cv_grgammagreen;
extern consvar_t cv_grgammablue;
extern consvar_t cv_grfiltermode;
#ifdef DC_PVR
extern consvar_t cv_grmipmaps;
extern consvar_t cv_grrefreshrate;
extern consvar_t cv_grhalfrate;
extern consvar_t cv_grresolution;
extern consvar_t cv_grscreensize;
#endif
extern consvar_t cv_granisotropicmode;
extern consvar_t cv_grcorrecttricks;
extern consvar_t cv_grfovchange;
extern consvar_t cv_grsolvetjoin;

extern float gr_viewwidth, gr_viewheight, gr_baseviewwindowy;

extern float gr_viewwindowx, gr_basewindowcentery;

// BP: big hack for a test in lighting ref : 1249753487AB
extern fixed_t *hwbbox;
extern FTransform atransform;

typedef struct
{
	wallVert3D    floorVerts[4];
	FSurfaceInfo  Surf;
	INT32           texnum;
	INT32           blend;
	INT32           drawcount;
} floorinfo_t;

#endif
