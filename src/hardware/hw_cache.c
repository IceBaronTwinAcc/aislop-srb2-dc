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
/// \brief load and convert graphics to the hardware format

#include "../doomdef.h"

#include "hw_main.h" // for HWR_AddPatchCacheProfile
#ifdef DC_RUNTIME_PROFILE
#include <arch/timer.h>
#endif
#ifdef DC_PVR
#include <malloc.h> // for mallinfo, HWR_EvictExcessPatchCache
#endif

#ifdef HWRENDER
#include "hw_glob.h"
#include "hw_drv.h"

#include "../doomstat.h"    //gamemode
#include "../i_video.h"     //rendermode
#include "../r_data.h"
#include "../r_state.h"     //sides, numsides
#include "../r_sky.h"       //skytexture
#include "../p_setup.h"     //levelflats, numlevelflats
#include "../p_local.h"     //thinkercap, P_MobjThinker
#include "../i_system.h"    //I_GetFreeMem
#include "../w_wad.h"
#include "../z_zone.h"
#include "../v_video.h"
#include "../r_draw.h"
#include "../r_things.h" //skins, skin_t
#include "../hu_stuff.h" //hu_font, lt_font
#include "../st_stuff.h" //tallnum, sboscore
#include "../p_spec.h" //P_MarkAnimatedTextures
#ifdef DC_PVR
#include "../sdl/SRB2DC/pvr_srb2.h" //PVR_TexturePrecacheRoom
#endif

//Hurdler: 25/04/2000: used for new colormap code in hardware mode
//static UINT8 *gr_colormap = NULL; // by default it must be NULL ! (because colormap tables are not initialized)
boolean firetranslucent = false;
#ifdef DC_RUNTIME_PROFILE
static boolean hwr_precaching = false;
#endif

// Values set after a call to HWR_ResizeBlock()
static INT32 blocksize, blockwidth, blockheight;

INT32 patchformat = GR_TEXFMT_AP_88; // use alpha for holes
INT32 textureformat = GR_TEXFMT_P_8; // use chromakey for hole

// sprite, use alpha and chroma key for hole
static void HWR_DrawPatchInCache(GLMipmap_t *mipmap,
	INT32 pblockwidth, INT32 pblockheight, INT32 blockmodulo,
	INT32 ptexturewidth, INT32 ptextureheight,
	INT32 originx, INT32 originy, // where to draw patch in surface block
	const patch_t *realpatch, INT32 bpp)
{
	INT32 x, x1, x2;
	INT32 col, ncols;
	fixed_t xfrac, xfracstep;
	fixed_t yfrac, yfracstep, position, count;
	fixed_t scale_y;
	RGBA_t colortemp;
	UINT8 *dest;
	const UINT8 *source;
	const column_t *patchcol;
	UINT8 alpha;
	UINT8 *block = mipmap->grInfo.data;

	x1 = originx;
	x2 = x1 + SHORT(realpatch->width);

	if (x1 < 0)
		x = 0;
	else
		x = x1;

	if (x2 > ptexturewidth)
		x2 = ptexturewidth;

	if (!ptexturewidth)
		return;

	col = x * pblockwidth / ptexturewidth;
	ncols = ((x2 - x) * pblockwidth) / ptexturewidth;

/*
	CONS_Printf("patch %dx%d texture %dx%d block %dx%d\n", SHORT(realpatch->width),
															SHORT(realpatch->height),
															ptexturewidth,
															textureheight,
															pblockwidth,pblockheight);
	CONS_Printf("      col %d ncols %d x %d\n", col, ncols, x);
*/

	// source advance
	xfrac = 0;
	if (x1 < 0)
		xfrac = -x1<<FRACBITS;

	xfracstep = (ptexturewidth << FRACBITS) / pblockwidth;
	yfracstep = (ptextureheight<< FRACBITS) / pblockheight;
	if (bpp < 1 || bpp > 4)
		I_Error("HWR_DrawPatchInCache: no drawer defined for this bpp (%d)\n",bpp);

	for (block += col*bpp; ncols--; block += bpp, xfrac += xfracstep)
	{
		patchcol = (const column_t *)((const UINT8 *)realpatch
		 + LONG(realpatch->columnofs[xfrac>>FRACBITS]));

		scale_y = (pblockheight << FRACBITS) / ptextureheight;

		while (patchcol->topdelta != 0xff)
		{
			source = (const UINT8 *)patchcol + 3;
			count  = ((patchcol->length * scale_y) + (FRACUNIT/2)) >> FRACBITS;
			position = originy + patchcol->topdelta;

			yfrac = 0;
			//yfracstep = (patchcol->length << FRACBITS) / count;
			if (position < 0)
			{
				yfrac = -position<<FRACBITS;
				count += (((position * scale_y) + (FRACUNIT/2)) >> FRACBITS);
				position = 0;
			}

			position = ((position * scale_y) + (FRACUNIT/2)) >> FRACBITS;

			if (position < 0)
				position = 0;

			if (position + count >= pblockheight)
				count = pblockheight - position;

			dest = block + (position*blockmodulo);
			while (count > 0)
			{
				UINT8 texel;
				count--;

				texel = source[yfrac>>FRACBITS];

				if (firetranslucent && (transtables[(texel<<8)+0x40000]!=texel))
					alpha = 0x80;
				else
					alpha = 0xff;

				//Hurdler: not perfect, but better than holes
				if (texel == HWR_PATCHES_CHROMAKEY_COLORINDEX && (mipmap->flags & TF_CHROMAKEYED))
					texel = HWR_CHROMAKEY_EQUIVALENTCOLORINDEX;
				//Hurdler: 25/04/2000: now support colormap in hardware mode
				else if (mipmap->colormap)
					texel = mipmap->colormap[texel];

				// hope compiler will get this switch out of the loops (dreams...)
				// gcc do it ! but vcc not ! (why don't use cygwin gcc for win32 ?)
				// Alam: SRB2 uses Mingw, HUGS
				switch (bpp)
				{
					case 2 : *((UINT16 *)dest) = (UINT16)((alpha<<8) | texel);
					         break;
					case 3 : colortemp = V_GetColor(texel);
					         ((RGBA_t *)dest)->s.red   = colortemp.s.red;
					         ((RGBA_t *)dest)->s.green = colortemp.s.green;
					         ((RGBA_t *)dest)->s.blue  = colortemp.s.blue;
					         break;
					case 4 : *((RGBA_t *)dest) = V_GetColor(texel);
					         ((RGBA_t *)dest)->s.alpha = alpha;
					         break;
					// default is 1
					default: *dest = texel;
					         break;
				}

				dest += blockmodulo;
				yfrac += yfracstep;
			}
			patchcol = (const column_t *)((const UINT8 *)patchcol + patchcol->length + 4);
		}
	}
}


// resize the patch to be 3dfx compliant
// set : blocksize = blockwidth * blockheight  (no bpp used)
//       blockwidth
//       blockheight
//note :  8bit (1 byte per pixel) palettized format
static void HWR_ResizeBlock(INT32 originalwidth, INT32 originalheight,
	GrTexInfo *grInfo)
{
	//   Build the full textures from patches.
	static const GrLOD_t gr_lods[9] =
	{
		GR_LOD_LOG2_256,
		GR_LOD_LOG2_128,
		GR_LOD_LOG2_64,
		GR_LOD_LOG2_32,
		GR_LOD_LOG2_16,
		GR_LOD_LOG2_8,
		GR_LOD_LOG2_4,
		GR_LOD_LOG2_2,
		GR_LOD_LOG2_1
	};

	typedef struct
	{
		GrAspectRatio_t aspect;
		float           max_s;
		float           max_t;
	} booring_aspect_t;

	static const booring_aspect_t gr_aspects[8] =
	{
		{GR_ASPECT_LOG2_1x1, 255, 255},
		{GR_ASPECT_LOG2_2x1, 255, 127},
		{GR_ASPECT_LOG2_4x1, 255,  63},
		{GR_ASPECT_LOG2_8x1, 255,  31},

		{GR_ASPECT_LOG2_1x1, 255, 255},
		{GR_ASPECT_LOG2_1x2, 127, 255},
		{GR_ASPECT_LOG2_1x4,  63, 255},
		{GR_ASPECT_LOG2_1x8,  31, 255}
	};

	INT32     j,k;
	INT32     max,min;

	// find a power of 2 width/height
	//size up to nearest power of 2
	blockwidth = 1;
	while (blockwidth < originalwidth)
		blockwidth <<= 1;
	// scale down the original graphics to fit in 256
	if (blockwidth > 2048)
		blockwidth = 2048;
		//I_Error("3D GenerateTexture : too big");

	//size up to nearest power of 2
	blockheight = 1;
	while (blockheight < originalheight)
		blockheight <<= 1;
	// scale down the original graphics to fit in 256
	if (blockheight > 2048)
		blockheight = 2048;
		//I_Error("3D GenerateTexture : too big");

#ifdef DC_PVR
	// The PowerVR's smallest texture side is 8 texels; smaller sizes can't
	// be encoded in the poly header and make it sample neighbouring VRAM.
	if (blockwidth < 8)
		blockwidth = 8;
	if (blockheight < 8)
		blockheight = 8;
#endif

	// do the boring LOD stuff.. blech!
	if (blockwidth >= blockheight)
	{
		max = blockwidth;
		min = blockheight;
	}
	else
	{
		max = blockheight;
		min = blockwidth;
	}

	for (k = 2048, j = 0; k > max; j++)
		k>>=1;
	grInfo->smallLodLog2 = gr_lods[j];
	grInfo->largeLodLog2 = gr_lods[j];

	for (k = max, j = 0; k > min && j < 4; j++)
		k>>=1;
	// aspect ratio too small for 3Dfx (eg: 8x128 is 1x16 : use 1x8)
	if (j == 4)
	{
		j = 3;
		//CONS_Printf("HWR_ResizeBlock : bad aspect ratio %dx%d\n", blockwidth,blockheight);
		if (blockwidth < blockheight)
			blockwidth = max>>3;
		else
			blockheight = max>>3;
	}
	if (blockwidth < blockheight)
		j += 4;
	grInfo->aspectRatioLog2 = gr_aspects[j].aspect;

	blocksize = blockwidth * blockheight;

	//CONS_Printf("Width is %d, Height is %d\n", blockwidth, blockheight);
}


static const INT32 format2bpp[16] =
{
	0, //0
	0, //1
	1, //2  GR_TEXFMT_ALPHA_8
	1, //3  GR_TEXFMT_INTENSITY_8
	1, //4  GR_TEXFMT_ALPHA_INTENSITY_44
	1, //5  GR_TEXFMT_P_8
	4, //6  GR_RGBA
	0, //7
	0, //8
	0, //9
	2, //10 GR_TEXFMT_RGB_565
	2, //11 GR_TEXFMT_ARGB_1555
	2, //12 GR_TEXFMT_ARGB_4444
	2, //13 GR_TEXFMT_ALPHA_INTENSITY_88
	2, //14 GR_TEXFMT_AP_88
};

static UINT8 *MakeBlock(GLMipmap_t *grMipmap)
{
	INT32 bpp;
	UINT8 *block;
	INT32 i;

	bpp =  format2bpp[grMipmap->grInfo.format];
	block = Z_Malloc(blocksize*bpp, PU_STATIC, &(grMipmap->grInfo.data));

	switch (bpp)
	{
		case 1: memset(block, HWR_PATCHES_CHROMAKEY_COLORINDEX, blocksize); break;
		case 2:
				// fill background with chromakey, alpha = 0
				for (i = 0; i < blocksize; i++)
				//[segabor]
					*((UINT16 *)block+i) = ((0x00 <<8) | HWR_CHROMAKEY_EQUIVALENTCOLORINDEX);
				break;
		case 4: memset(block,0,blocksize*4); break;
	}

	return block;
}

//
// Create a composite texture from patches, adapt the texture size to a power of 2
// height and width for the hardware texture cache.
//
static void HWR_GenerateTexture(INT32 texnum, GLTexture_t *grtex)
{
	UINT8 *block;
	texture_t *texture;
	texpatch_t *patch;
	patch_t *realpatch;

	INT32 i;
	boolean skyspecial = false; //poor hack for Legacy large skies..

	texture = textures[texnum];

	// hack the Legacy skies..
	if (texture->name[0] == 'S' &&
	    texture->name[1] == 'K' &&
	    texture->name[2] == 'Y' &&
	    (texture->name[4] == 0 ||
	     texture->name[5] == 0)
	   )
	{
		skyspecial = true;
		grtex->mipmap.flags = TF_WRAPXY; // don't use the chromakey for sky
	}
	else
		grtex->mipmap.flags = TF_CHROMAKEYED | TF_WRAPXY | TF_MIPMAPPABLE;

	HWR_ResizeBlock (texture->width, texture->height, &grtex->mipmap.grInfo);
	grtex->mipmap.width = (UINT16)blockwidth;
	grtex->mipmap.height = (UINT16)blockheight;
	grtex->mipmap.grInfo.format = textureformat;

	block = MakeBlock(&grtex->mipmap);

	if (skyspecial) //Hurdler: not efficient, but better than holes in the sky (and it's done only at level loading)
	{
		INT32 j;
		RGBA_t col;

		col = V_GetColor(HWR_CHROMAKEY_EQUIVALENTCOLORINDEX);
		if (format2bpp[grtex->mipmap.grInfo.format] == 1)
			memset(block, HWR_CHROMAKEY_EQUIVALENTCOLORINDEX, blocksize);
		else
		for (j = 0; j < blockheight; j++)
		{
			for (i = 0; i < blockwidth; i++)
			{
				block[4*(j*blockwidth+i)+0] = col.s.red;
				block[4*(j*blockwidth+i)+1] = col.s.green;
				block[4*(j*blockwidth+i)+2] = col.s.blue;
				block[4*(j*blockwidth+i)+3] = 0xff;
			}
		}
	}

	// Composite the columns together.
	for (i = 0, patch = texture->patches; i < texture->patchcount; i++, patch++)
	{
		realpatch = W_CacheLumpNum (patch->patch, PU_CACHE);
		HWR_DrawPatchInCache(&grtex->mipmap,
		                     blockwidth, blockheight,
		                     blockwidth*format2bpp[grtex->mipmap.grInfo.format],
		                     texture->width, texture->height,
		                     patch->originx, patch->originy,
		                     realpatch,
		                     format2bpp[grtex->mipmap.grInfo.format]);
	}
	//Hurdler: not efficient at all but I don't remember exactly how HWR_DrawPatchInCache works :(
	if (format2bpp[grtex->mipmap.grInfo.format]==4)
	{
		for (i = 3; i < blocksize; i += 4)
		{
			if (block[i] == 0)
			{
				grtex->mipmap.flags |= TF_TRANSPARENT;
				break;
			}
		}
		if (!(grtex->mipmap.flags & TF_TRANSPARENT))
			grtex->mipmap.flags |= TF_OPAQUE;
	}
	else if (format2bpp[grtex->mipmap.grInfo.format] == 1
		&& (grtex->mipmap.flags & TF_CHROMAKEYED))
	{
		// Real chromakey-colored texels were already substituted while
		// compositing, so any chromakey index left is an actual hole.
		for (i = 0; i < blocksize; i++)
		{
			if (block[i] == HWR_PATCHES_CHROMAKEY_COLORINDEX)
			{
				grtex->mipmap.flags |= TF_TRANSPARENT;
				break;
			}
		}
		if (!(grtex->mipmap.flags & TF_TRANSPARENT))
			grtex->mipmap.flags |= TF_OPAQUE;
	}

	// make it purgable from zone memory
	// use PU_PURGELEVEL so we can Z_FreeTags all at once
	Z_ChangeTag (block, PU_HWRCACHE);

	grtex->scaleX = 1.0f/(texture->width*FRACUNIT);
	grtex->scaleY = 1.0f/(texture->height*FRACUNIT);
}

// grTex : Hardware texture cache info
//         .data : address of converted patch in heap memory
//                 user for Z_Malloc(), becomes NULL if it is purged from the cache
void HWR_MakePatch (const patch_t *patch, GLPatch_t *grPatch, GLMipmap_t *grMipmap)
{
	UINT8 *block;
	INT32 newwidth, newheight;

	// don't do it twice (like a cache)
	if (grMipmap->width == 0)
	{
		// save the original patch header so that the GLPatch can be casted
		// into a standard patch_t struct and the existing code can get the
		// orginal patch dimensions and offsets.
		grPatch->width = SHORT(patch->width);
		grPatch->height = SHORT(patch->height);
		grPatch->leftoffset = SHORT(patch->leftoffset);
		grPatch->topoffset = SHORT(patch->topoffset);

		// find the good 3dfx size (boring spec)
		HWR_ResizeBlock (SHORT(patch->width), SHORT(patch->height), &grMipmap->grInfo);
		grMipmap->width = (UINT16)blockwidth;
		grMipmap->height = (UINT16)blockheight;

		// no wrap around, no chroma key
		grMipmap->flags = 0;
		// Paletted patches have no alpha channel: their holes are the
		// chromakey index MakeBlock() fills the block with.
		if (format2bpp[patchformat] == 1)
			grMipmap->flags = TF_CHROMAKEYED;
		// setup the texture info
		grMipmap->grInfo.format = patchformat;
	}
	else
	{
		blockwidth = grMipmap->width;
		blockheight = grMipmap->height;
		blocksize = blockwidth * blockheight;
	}

	Z_Free(grMipmap->grInfo.data);
	grMipmap->grInfo.data = NULL;

	block = MakeBlock(grMipmap);

	// no rounddown, do not size up patches, so they don't look 'scaled'
	newwidth  = min(SHORT(patch->width), blockwidth);
	newheight = min(SHORT(patch->height), blockheight);

	HWR_DrawPatchInCache(grMipmap,
	                     newwidth, newheight,
	                     blockwidth*format2bpp[grMipmap->grInfo.format],
	                     SHORT(patch->width), SHORT(patch->height),
	                     0, 0,
	                     patch,
	                     format2bpp[grMipmap->grInfo.format]);

	grPatch->max_s = (float)newwidth / (float)blockwidth;
	grPatch->max_t = (float)newheight / (float)blockheight;

	// Now that the texture has been built in cache, it is purgable from zone memory.
	Z_ChangeTag (block, PU_HWRCACHE);
}


// =================================================
//             CACHING HANDLING
// =================================================

static size_t gr_numtextures;
static GLTexture_t *gr_textures; // for ALL Doom textures

void HWR_InitTextureCache(void)
{
	gr_numtextures = 0;
	gr_textures = NULL;
}

#ifdef DC_PVR
// Measured via mallinfo() during a heavy stress test: freeing PU_HWRCACHE
// blocks doesn't shrink the heap's claimed arena (this simple sbrk-backed
// allocator never gives memory back to the OS) -- it only returns them to
// newlib's internal free-chunk pool ("fordblks"). So the real risk isn't
// PU_HWRCACHE's own size, it's the *free pool* running dry: once there's
// no reusable free chunk big enough for the next allocation, malloc has to
// grow the arena via sbrk(), which is a one-way, unrecoverable step toward
// the hard ~9.2-9.3MB usable-heap ceiling (the executable's own code/data
// /bss and the kernel's reserved stack already consume the rest of the
// 16MB -- see the call site comment in HWR_RenderPlayerView()). Keeping a
// minimum amount of free pool available, by shedding PU_HWRCACHE when it
// gets low, lets most allocations get satisfied by reuse instead of by
// growing the arena, which is what actually staves off the wall.
//
// The eviction check itself walks the whole zone block list (see
// Z_FreeToTarget()), so it's throttled to run only occasionally rather
// than every single frame -- once heap pressure is this tight, sub-frame
// precision buys nothing but doing the full walk 30+ times/sec is a real
// cost (observed adding tens of ms to frame "setup" time when done
// unconditionally every frame).
#define HWR_MIN_FREE_HEAP_BYTES (768 * 1024)
#define HWR_CACHE_MIN_BYTES     (128 * 1024)
#define HWR_EVICT_CHECK_PERIOD  8 // frames between checks

// A 32MB console has ~16MB of extra sbrk() room, so growing the arena
// there is harmless and its remaining room counts as free.
static boolean HWR_HasExpandedRAM(void)
{
	static INT32 expanded = -1;

	if (expanded < 0)
	{
		UINT32 total = 0;

		I_GetFreeMem(&total);
		expanded = total >= (32u << 20);
	}
	return expanded != 0;
}

void HWR_EvictExcessPatchCache(void)
{
	static INT32 framecount = 0;
	struct mallinfo mi;
	size_t free_heap, hwrcache_usage, deficit, target;

	if (++framecount < HWR_EVICT_CHECK_PERIOD)
		return;
	framecount = 0;

	if (HWR_HasExpandedRAM())
		free_heap = I_GetFreeMem(NULL);
	else
	{
		mi = mallinfo();
		free_heap = (size_t)mi.fordblks;
	}
	hwrcache_usage = Z_TagUsage(PU_HWRCACHE);

	if (free_heap >= HWR_MIN_FREE_HEAP_BYTES || hwrcache_usage <= HWR_CACHE_MIN_BYTES)
		return;

	deficit = HWR_MIN_FREE_HEAP_BYTES - free_heap;
	target = (hwrcache_usage > deficit + HWR_CACHE_MIN_BYTES)
		? hwrcache_usage - deficit : HWR_CACHE_MIN_BYTES;
	Z_FreeToTarget(PU_HWRCACHE, target);
}
#endif

#ifdef DC_PVR
static void HWR_ClearLevelSpriteLumpCache(void);
#endif

void HWR_FreeTextureCache(void)
{
	INT32 i,j;
#ifdef DC_PVR
	HWR_ClearLevelSpriteLumpCache();
#endif
	// free references to the textures
	HWD.pfnClearMipMapCache();

	// free all hardware-converted graphics cached in the heap
	// our gool is only the textures since user of the texture is the texture cache
	if (Z_TagUsage(PU_HWRCACHE)) Z_FreeTags (PU_HWRCACHE, PU_HWRCACHE);
	// Alam: free the Z_Blocks before freeing it's users

	// free all skin after each level: must be done after pfnClearMipMapCache!
	for (j = 0; j < numwadfiles; j++)
		for (i = 0; i < wadfiles[j]->numlumps; i++)
		{
			GLPatch_t *grpatch = wadfiles[j]->hwrcache[i];
			if (!grpatch)
				continue;
			while (grpatch->mipmap.nextcolormap)
			{
				GLMipmap_t *grmip = grpatch->mipmap.nextcolormap;
				grpatch->mipmap.nextcolormap = grmip->nextcolormap;
				free(grmip);
			}
		}

	// now the heap don't have any 'user' pointing to our
	// texturecache info, we can free it
	if (gr_textures)
		free(gr_textures);
	gr_textures = NULL;
	gr_numtextures = 0;
}

void HWR_PrepLevelCache(size_t pnumtextures)
{
	// problem: the mipmap cache management hold a list of mipmaps.. but they are
	//           reallocated on each level..
	//sub-optimal, but 1) just need re-download stuff in hardware cache VERY fast
	//   2) sprite/menu stuff mixed with level textures so can't do anything else

	// we must free it since numtextures changed
	HWR_FreeTextureCache();

	gr_numtextures = pnumtextures;
	gr_textures = calloc(pnumtextures, sizeof (*gr_textures));
	if (gr_textures == NULL)
		I_Error("3D can't alloc gr_textures");
}

// --------------------------------------------------------------------------
// Force-download every wall texture & flat actually used by the level, plus
// the (uncolored) sprite patches for every object type actually placed in
// the level, while the loading screen is up, instead of stalling gameplay
// the first time each one is seen. On PVR, downloading a texture means
// twiddling every pixel on the CPU and DMA'ing it to VRAM -- doing that
// mid-frame the first time a new wall/floor/monster comes into view is a
// major source of exploration/combat stutter, and in busy scenes with many
// never-before-seen enemies at once it can also blow through a frame's
// vertex buffer budget entirely.
//
// Only the base (uncolored) sprite patch is precached -- per-player color-
// mapped variants (used for recolored player skins) are rarer and still
// download lazily; that's a much smaller, bounded cost.
//
// Sprite precaching stops once texture VRAM gets close to the driver's
// eviction threshold: all of this runs inside a single "frame" (the loading
// screen), and anything uploaded past that point would just be evicted
// again by the first frames of play. Source lumps for level sprites are
// retained in RAM when possible, pinned for the level if the full set fits.
// --------------------------------------------------------------------------
#ifdef DC_PVR
// The driver knows how much VRAM the current video mode leaves (only ~3.6MB
// at 640x480) and how much its eviction keeps free.
#define HWR_PrecacheFull() (PVR_TexturePrecacheRoom() == 0)
#define HWR_LEVEL_SPRITE_HEAP_RESERVE HWR_MIN_FREE_HEAP_BYTES
#define HWR_LEVEL_SPRITE_BLOCK_OVERHEAD 128
#else
#define HWR_PRECACHE_SPRITE_VRAM_BUDGET (4 * 1024 * 1024)
#define HWR_PrecacheFull() (HWD.pfnGetTextureUsed() >= HWR_PRECACHE_SPRITE_VRAM_BUDGET)
#endif

#if defined(_arch_dreamcast) && !defined(DC_PVR)
#define HWR_PRECACHE_RAM_BUDGET (256 * 1024)
#endif

static size_t hwr_precache_ram;
#ifdef DC_PVR
static UINT8 *hwr_level_sprite_lumps[MAX_WADFILES];
static boolean hwr_pin_level_sprite_lumps;
#endif

#ifdef DC_PVR
static void HWR_ClearLevelSpriteLumpCache(void)
{
	UINT16 i;

	for (i = 0; i < MAX_WADFILES; i++)
	{
		free(hwr_level_sprite_lumps[i]);
		hwr_level_sprite_lumps[i] = NULL;
	}
	hwr_pin_level_sprite_lumps = false;
	hwr_precache_ram = 0;
}

static boolean HWR_IsLevelSpriteLump(lumpnum_t lumpnum)
{
	UINT16 wad = WADFILENUM(lumpnum);
	UINT16 lump = LUMPNUM(lumpnum);

	return wad < numwadfiles && hwr_level_sprite_lumps[wad]
		&& lump < wadfiles[wad]->numlumps && hwr_level_sprite_lumps[wad][lump];
}

void HWR_KeepPatchSource(lumpnum_t lumpnum, patch_t *patch)
{
	if (HWR_IsLevelSpriteLump(lumpnum))
		Z_ChangeTag(patch, hwr_pin_level_sprite_lumps ? PU_LEVEL : PU_CACHE);
	else
		Z_Free(patch);
}

static size_t HWR_GetFreeHeapBytes(void)
{
	if (HWR_HasExpandedRAM())
		return I_GetFreeMem(NULL);
	else
	{
		struct mallinfo mi = mallinfo();
		return (size_t)mi.fordblks;
	}
}

static boolean HWR_BuildLevelSpriteLumpCache(const UINT64 *spritepresent)
{
	size_t i, j, k, source_bytes = 0, lump_count = 0, free_heap;
	UINT16 wad;

	HWR_ClearLevelSpriteLumpCache();
	for (wad = 0; wad < numwadfiles; wad++)
	{
		hwr_level_sprite_lumps[wad] = calloc(wadfiles[wad]->numlumps, 1);
		if (!hwr_level_sprite_lumps[wad])
		{
			HWR_ClearLevelSpriteLumpCache();
			return false;
		}
	}

	for (i = 0; i < numsprites; i++)
	{
		if (!spritepresent[i])
			continue;

		for (j = 0; j < sprites[i].numframes && j < 64; j++)
		{
			spriteframe_t *sf;

			if (!(spritepresent[i] & ((UINT64)1 << j)))
				continue;
			sf = &sprites[i].spriteframes[j];
			for (k = 0; k < 8; k++)
			{
				lumpnum_t lumpnum = sf->lumppat[k];
				UINT16 lumpwad = WADFILENUM(lumpnum);
				UINT16 lump = LUMPNUM(lumpnum);
				size_t len;

				if (lumpwad >= numwadfiles || lump >= wadfiles[lumpwad]->numlumps
					|| hwr_level_sprite_lumps[lumpwad][lump])
					continue;
				hwr_level_sprite_lumps[lumpwad][lump] = 1;
				len = W_LumpLength(lumpnum);
				if (source_bytes > SIZE_MAX - len
					|| lump_count == SIZE_MAX)
				{
					HWR_ClearLevelSpriteLumpCache();
					return false;
				}
				source_bytes += len;
				lump_count++;
			}
		}
	}

	hwr_precache_ram = source_bytes;
	if (lump_count > (SIZE_MAX - source_bytes) / HWR_LEVEL_SPRITE_BLOCK_OVERHEAD)
		return true;
	source_bytes += lump_count * HWR_LEVEL_SPRITE_BLOCK_OVERHEAD;
	free_heap = HWR_GetFreeHeapBytes();
	hwr_pin_level_sprite_lumps = free_heap >= HWR_LEVEL_SPRITE_HEAP_RESERVE
		&& source_bytes <= free_heap - HWR_LEVEL_SPRITE_HEAP_RESERVE;

	return true;
}

static void HWR_PrecacheLevelSpriteSources(void)
{
	UINT16 wad;
	UINT32 lump;

	for (wad = 0; wad < numwadfiles; wad++)
		for (lump = 0; lump < wadfiles[wad]->numlumps; lump++)
			if (hwr_level_sprite_lumps[wad][lump])
				W_CacheLumpNum(((lumpnum_t)wad << 16) | lump,
					hwr_pin_level_sprite_lumps ? PU_LEVEL : PU_CACHE);
}
#endif

static void HWR_PrecacheSpritePatch(lumpnum_t lumpnum, const UINT8 *colormap)
{
	GLPatch_t *grpatch;

	if (!HWR_PrecacheFull())
	{
		HWR_GetMappedPatch(W_CachePatchNum(lumpnum, PU_CACHE), colormap);
#ifdef DC_PVR
		if (!hwr_pin_level_sprite_lumps)
			W_CacheLumpNum(lumpnum, PU_CACHE);
#endif
		return;
	}

#ifdef DC_PVR
	if (!hwr_pin_level_sprite_lumps)
		W_CacheLumpNum(lumpnum, PU_CACHE);
#endif
	grpatch = W_GetGLPatch(WADFILENUM(lumpnum), LUMPNUM(lumpnum));
	if (grpatch->mipmap.downloaded || grpatch->mipmap.grInfo.data)
		return;
#if defined(_arch_dreamcast) && !defined(DC_PVR)
	{
		size_t len = W_LumpLength(lumpnum);

		if (hwr_precache_ram + len > HWR_PRECACHE_RAM_BUDGET)
			return;
		hwr_precache_ram += len;
		W_CacheLumpNum(lumpnum, PU_CACHE);
	}
#endif
}

// Mark the sprite frames of the state chain from st, up to a loop, a frozen
// state, or enough states for a full 24-frame ring spin.
static void HWR_MarkPrecacheStates(UINT64 *spritepresent, statenum_t st)
{
	INT32 n;

	for (n = 0; n < 32 && st > S_NULL && st < NUMSTATES; n++)
	{
		const state_t *state = &states[st];
		UINT32 frame = state->frame & FF_FRAMEMASK;

		if ((size_t)state->sprite < numsprites && frame < 64)
			spritepresent[state->sprite] |= (UINT64)1 << frame;
		if (state->tics == -1)
			break;
		st = state->nextstate;
	}
}

// Mark everything an object type can show during play: its idle/chase
// animations and what it turns into when hurt, collected, or destroyed.
static void HWR_MarkPrecacheType(UINT64 *spritepresent, UINT8 *typedone,
	mobjtype_t type)
{
	const mobjinfo_t *info;

	if (type >= NUMMOBJTYPES || typedone[type])
		return;
	typedone[type] = 1;
	info = &mobjinfo[type];
	HWR_MarkPrecacheStates(spritepresent, info->spawnstate);
	HWR_MarkPrecacheStates(spritepresent, info->seestate);
	HWR_MarkPrecacheStates(spritepresent, info->painstate);
	HWR_MarkPrecacheStates(spritepresent, info->meleestate);
	HWR_MarkPrecacheStates(spritepresent, info->missilestate);
	HWR_MarkPrecacheStates(spritepresent, info->deathstate);
	HWR_MarkPrecacheStates(spritepresent, info->xdeathstate);
}

void HWR_PrecacheLevelTextures(void)
{
	char *texturepresent;
	size_t i, j;
#ifdef DC_RUNTIME_PROFILE
	UINT64 precache_start = timer_us_gettime64();
	hwr_precaching = true;
#endif

	texturepresent = calloc(numtextures, sizeof (*texturepresent));
	if (texturepresent == NULL)
		return; // not fatal -- textures will just download lazily instead

	for (j = 0; j < numsides; j++)
	{
		if ((size_t)sides[j].toptexture < numtextures)
			texturepresent[sides[j].toptexture] = 1;
		if ((size_t)sides[j].midtexture < numtextures)
			texturepresent[sides[j].midtexture] = 1;
		if ((size_t)sides[j].bottomtexture < numtextures)
			texturepresent[sides[j].bottomtexture] = 1;
	}
	if ((size_t)skytexture < numtextures)
		texturepresent[skytexture] = 1;
	// Every frame of animated walls, not just the one showing now.
	P_MarkAnimatedTextures(texturepresent);

	for (j = 0; j < numtextures; j++)
		if (texturepresent[j])
			HWR_GetTexture((INT32)j);

	free(texturepresent);

	for (i = 0; i < numlevelflats; i++)
	{
		if (levelflats[i].speed && levelflats[i].numpics > 1)
		{
			// Animated flats cycle through consecutive lumps.
			for (j = 0; j < (size_t)levelflats[i].numpics; j++)
				HWR_GetFlat(levelflats[i].baselumpnum + (lumpnum_t)j);
		}
		else
			HWR_GetFlat(levelflats[i].lumpnum);
	}

	// The HUD and title card all appear within the first second of a level;
	// preload their (tiny) graphics so they don't miss one glyph per frame.
	for (i = 0; i < HU_FONTSIZE; i++)
		if (hu_font[i])
			HWR_GetPatch((GLPatch_t *)hu_font[i]);
	for (i = 0; i < LT_FONTSIZE; i++)
		if (lt_font[i])
			HWR_GetPatch((GLPatch_t *)lt_font[i]);
	for (i = 0; i < 10; i++)
		if (tallnum[i])
			HWR_GetPatch((GLPatch_t *)tallnum[i]);
	if (sboscore)
		HWR_GetPatch((GLPatch_t *)sboscore);
	if (sbotime)
		HWR_GetPatch((GLPatch_t *)sbotime);
	if (sbocolon)
		HWR_GetPatch((GLPatch_t *)sbocolon);
	for (i = 0; i < MAXSKINS; i++)
		if (faceprefix[i])
			HWR_GetPatch((GLPatch_t *)faceprefix[i]);
	{
		static const char *const hudpatches[] =
		{
			"SBORINGS", "STLIVEX", "RRINGS", // HUD
			"SRB2BACK", "BRDR_TL", "BRDR_T", "BRDR_TR", "BRDR_L", // menus
			"BRDR_R", "BRDR_BL", "BRDR_B", "BRDR_BR"
		};

		for (i = 0; i < sizeof (hudpatches) / sizeof (*hudpatches); i++)
			if (W_CheckNumForName(hudpatches[i]) != LUMPERROR)
				HWR_GetPatch(W_CachePatchName(hudpatches[i], PU_CACHE));
	}

	{
		UINT64 *spritepresent; // bitmask of frames worth preloading
		UINT8 typedone[NUMMOBJTYPES];
		boolean enemies = false;
		thinker_t *th;
		spriteframe_t *sf;
		size_t k;

		hwr_precache_ram = 0;
		spritepresent = calloc(numsprites, sizeof (*spritepresent));
		if (spritepresent == NULL)
			return; // not fatal -- sprites will just download lazily instead
#ifdef DC_RUNTIME_PROFILE
		I_OutputMsg("DC PRECACHE: walls+flats %luKB\n", (unsigned long)(HWD.pfnGetTextureUsed()>>10));
#endif
		memset(typedone, 0, sizeof (typedone));
		// Spawned mid-level by gameplay rather than placed in the map:
		// scattered rings, ring sparkles, the thok trail, water splashes.
		HWR_MarkPrecacheType(spritepresent, typedone, MT_FLINGRING);
		HWR_MarkPrecacheType(spritepresent, typedone, MT_SPARK);
		HWR_MarkPrecacheType(spritepresent, typedone, MT_THOK);
		HWR_MarkPrecacheType(spritepresent, typedone, MT_SPLISH);

		for (th = thinkercap.next; th != &thinkercap; th = th->next)
		{
			mobj_t *mo;

			if (th->function.acp1 != (actionf_p1)P_MobjThinker)
				continue;
			mo = (mobj_t *)th;
			if (mo->skin)
				continue;
			HWR_MarkPrecacheStates(spritepresent, mo->state - states);
			HWR_MarkPrecacheType(spritepresent, typedone, mo->type);
			if (mo->flags & MF_ENEMY)
				enemies = true;
		}
		if (enemies)
		{
			// Destroyed badniks explode and free an animal (see P_KillMobj).
			HWR_MarkPrecacheType(spritepresent, typedone, MT_EXPLODE);
			HWR_MarkPrecacheType(spritepresent, typedone, MT_BIRD);
			HWR_MarkPrecacheType(spritepresent, typedone, MT_BUNNY);
			HWR_MarkPrecacheType(spritepresent, typedone, MT_MOUSE);
			HWR_MarkPrecacheType(spritepresent, typedone, MT_CHICKEN);
			HWR_MarkPrecacheType(spritepresent, typedone, MT_COW);
		}

#ifdef DC_PVR
		if (HWR_BuildLevelSpriteLumpCache(spritepresent))
		{
			if (hwr_pin_level_sprite_lumps)
				HWR_PrecacheLevelSpriteSources();
#ifdef DC_RUNTIME_PROFILE
			I_OutputMsg("DC SPRITE RAM: %luKB%s\n",
				(unsigned long)(hwr_precache_ram >> 10),
				hwr_pin_level_sprite_lumps ? " pinned" : " purgeable");
#endif
		}
#endif

		// Level objects first: they're small, and each one missed costs a
		// disc seek (100-400ms on a GD-ROM) the first time it comes into view.
		for (i = 0; i < numsprites; i++)
		{
			if (!spritepresent[i])
				continue;

			for (j = 0; j < sprites[i].numframes && j < 64; j++)
			{
				if (!(spritepresent[i] & ((UINT64)1 << j)))
					continue;
				sf = &sprites[i].spriteframes[j];
				for (k = 0; k < 8; k++)
				{
					if (sf->lumpid[k] < numspritelumps)
						R_EnsureSpriteCachedInfo(sf->lumpid[k]);
					HWR_PrecacheSpritePatch(sf->lumppat[k], NULL);
				}
			}
		}
#ifdef DC_RUNTIME_PROFILE
		I_OutputMsg("DC PRECACHE: sprites %luKB\n", (unsigned long)(HWD.pfnGetTextureUsed()>>10));
#endif

		// Skinned objects (players) draw from their skin's own sprite set
		// through a translation colormap, so precache exactly those mapped
		// patches (in lump order, which keeps the CD reads sequential)
		// instead of the untranslated sprite, which is never displayed. A
		// full skin is ~2.8MB of VRAM, so only the everyday movement frames
		// (stand, idle tap, walk/run, spin, spring, dash, pain, fall) are preloaded,
		// and only as far as VRAM (then the RAM budget) allows.
		{
			static const UINT8 skinprecacheframes[] =
				{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 27, 31, 32};
			const UINT8 *donemaps[MAXSKINS];
			size_t numdone = 0;

			for (th = thinkercap.next; th != &thinkercap; th = th->next)
			{
				mobj_t *mo;
				const UINT8 *colormap;
				spritedef_t *sprdef;

				if (th->function.acp1 != (actionf_p1)P_MobjThinker)
					continue;
				mo = (mobj_t *)th;
				if (!mo->skin)
					continue;
				if (mo->flags & MF_TRANSLATION)
					colormap = translationtables[(skin_t *)mo->skin - skins] - 256 + ((INT32)mo->color<<8);
				else
					colormap = colormaps;
				for (k = 0; k < numdone; k++)
					if (donemaps[k] == colormap)
						break;
				if (k < numdone || numdone >= MAXSKINS)
					continue;
				donemaps[numdone++] = colormap;

				sprdef = &((skin_t *)mo->skin)->spritedef;
				for (j = 0; j < sizeof (skinprecacheframes); j++)
				{
					if (skinprecacheframes[j] >= sprdef->numframes)
						continue;
					sf = &sprdef->spriteframes[skinprecacheframes[j]];
					for (k = 0; k < 8; k++)
					{
						if (sf->lumpid[k] < numspritelumps)
							R_EnsureSpriteCachedInfo(sf->lumpid[k]);
						HWR_PrecacheSpritePatch(sf->lumppat[k], colormap);
					}
				}
			}
		}
#ifdef DC_RUNTIME_PROFILE
		I_OutputMsg("DC PRECACHE: %luus vram %luKB ram %luKB%s\n",
			(unsigned long)(timer_us_gettime64() - precache_start),
			(unsigned long)(HWD.pfnGetTextureUsed()>>10),
			(unsigned long)(hwr_precache_ram>>10),
			HWR_PrecacheFull() ? " (sprite budget hit)" : "");
		hwr_precaching = false;
#endif

		free(spritepresent);
	}
}

void HWR_SetPalette(RGBA_t *palette)
{
	//Hudler: 16/10/99: added for OpenGL gamma correction
#ifdef HARDWAREFIX
	RGBA_t gamma_correction = {0x00000000};
#else
	RGBA_t gamma_correction = {0x7F7F7F7F};
#endif

	//Hurdler 16/10/99: added for OpenGL gamma correction
	gamma_correction.s.red   = (UINT8)cv_grgammared.value;
	gamma_correction.s.green = (UINT8)cv_grgammagreen.value;
	gamma_correction.s.blue  = (UINT8)cv_grgammablue.value;
	HWD.pfnSetPalette(palette, &gamma_correction);

	// hardware driver will flush there own cache if cache is non paletized
	// now flush data texture cache so 32 bit texture are recomputed
	if (patchformat == GR_RGBA || textureformat == GR_RGBA)
		Z_FreeTags(PU_HWRCACHE, PU_HWRCACHE);
}

// --------------------------------------------------------------------------
// Make sure texture is downloaded and set it as the source
// --------------------------------------------------------------------------
GLTexture_t *HWR_GetTexture(INT32 tex)
{
	GLTexture_t *grtex;
#ifdef PARANOIA
	if ((unsigned)tex >= gr_numtextures)
		I_Error(" HWR_GetTexture: tex >= numtextures\n");
#endif
	grtex = &gr_textures[tex];

	if (!grtex->mipmap.grInfo.data && !grtex->mipmap.downloaded)
		HWR_GenerateTexture(tex, grtex);

	HWD.pfnSetTexture(&grtex->mipmap);
	return grtex;
}

// The texture's TF_* flags, generating it if needed but without binding it.
UINT32 HWR_GetTextureFlags(INT32 tex)
{
	GLTexture_t *grtex = &gr_textures[tex];

	if (!grtex->mipmap.grInfo.data && !grtex->mipmap.downloaded)
		HWR_GenerateTexture(tex, grtex);
	return grtex->mipmap.flags;
}


static void HWR_CacheFlat(GLMipmap_t *grMipmap, lumpnum_t flatlumpnum)
{
	UINT8 *block;
	size_t size, pflatsize;

	// setup the texture info
	grMipmap->grInfo.smallLodLog2 = GR_LOD_LOG2_64;
	grMipmap->grInfo.largeLodLog2 = GR_LOD_LOG2_64;
	grMipmap->grInfo.aspectRatioLog2 = GR_ASPECT_LOG2_1x1;
	grMipmap->grInfo.format = GR_TEXFMT_P_8;
	grMipmap->flags = TF_WRAPXY|TF_CHROMAKEYED|TF_MIPMAPPABLE;

	size = W_LumpLength(flatlumpnum);

	switch (size)
	{
		case 4194304: // 2048x2048 lump
			pflatsize = 2048;
			break;
		case 1048576: // 1024x1024 lump
			pflatsize = 1024;
			break;
		case 262144:// 512x512 lump
			pflatsize = 512;
			break;
		case 65536: // 256x256 lump
			pflatsize = 256;
			break;
		case 16384: // 128x128 lump
			pflatsize = 128;
			break;
		case 1024: // 32x32 lump
			pflatsize = 32;
			break;
		default: // 64x64 lump
			pflatsize = 64;
			break;
	}
	grMipmap->width  = (UINT16)pflatsize;
	grMipmap->height = (UINT16)pflatsize;

	// the flat raw data needn't be converted with palettized textures
	block = Z_Malloc(W_LumpLength(flatlumpnum),
		PU_HWRCACHE, &grMipmap->grInfo.data);

	W_ReadLump(flatlumpnum, grMipmap->grInfo.data);

	// Flats are drawn chromakeyed, so only one without any chromakey texels
	// can skip the alpha test.
	size = W_LumpLength(flatlumpnum);
	if (size >= pflatsize*pflatsize && !memchr(block, HWR_PATCHES_CHROMAKEY_COLORINDEX, pflatsize*pflatsize))
		grMipmap->flags |= TF_OPAQUE;
}


#ifdef DC_PVR
// Once the PVR driver has copied a patch into VRAM it never reads the host
// copy again, so keeping it only eats the ~9MB usable heap (several MB of
// sprites during play, which drove the heap into xm()'s full purge). If VRAM
// later evicts the texture, HWR_GetPatch()/HWR_LoadMappedPatch() see
// !downloaded && !data and rebuild it from the lump.
// On 32MB consoles the copy is kept instead, so VRAM evictions re-upload
// without re-decoding the patch.
static void HWR_DropUploadedPatchData(GLMipmap_t *grmip)
{
	if (HWR_HasExpandedRAM())
		return;
	if (grmip->downloaded && grmip->grInfo.data)
		Z_Free(grmip->grInfo.data);
}
#endif

// Download a Doom 'flat' to the hardware cache and make it ready for use
void HWR_GetFlat(lumpnum_t flatlumpnum)
{
	GLMipmap_t *grmip;

	grmip = &W_GetGLPatch(WADFILENUM(flatlumpnum), LUMPNUM(flatlumpnum))->mipmap;

	if (!grmip->downloaded && !grmip->grInfo.data)
		HWR_CacheFlat(grmip, flatlumpnum);

	HWD.pfnSetTexture(grmip);
}

#ifdef DC_RUNTIME_PROFILE
// Temporary diagnostic: name every patch that misses during gameplay, so
// we can see what level precaching fails to cover.

static UINT32 hwr_miss_read_us;

static void HWR_LogPatchMiss(const GLPatch_t *gpatch, boolean mapped, UINT32 us)
{
	if (hwr_precaching || gamestate != GS_LEVEL)
		return;
	I_OutputMsg("DC MISS: %.8s%s %luus read %luus\n", W_CheckNameForNum(gpatch->patchlump),
		mapped ? " (mapped)" : "", (unsigned long)us, (unsigned long)hwr_miss_read_us);
}
#endif

//
// HWR_LoadMappedPatch(): replace the skin color of the sprite in cache
//                          : load it first in doom cache if not already
//
static void HWR_LoadMappedPatch(GLMipmap_t *grmip, GLPatch_t *gpatch)
{
	boolean miss = !grmip->downloaded && !grmip->grInfo.data;
#ifdef DC_RUNTIME_PROFILE
	UINT64 miss_start = miss ? timer_us_gettime64() : 0;
#endif

	if (miss)
	{
		patch_t *patch = W_CacheLumpNum(gpatch->patchlump, PU_STATIC);
#ifdef DC_RUNTIME_PROFILE
		hwr_miss_read_us = (UINT32)(timer_us_gettime64() - miss_start);
#endif
		HWR_MakePatch(patch, gpatch, grmip);

		HWR_KeepPatchSource(gpatch->patchlump, patch);
	}

	HWD.pfnSetTexture(grmip);
#ifdef DC_PVR
	HWR_DropUploadedPatchData(grmip);
#endif
#ifdef DC_RUNTIME_PROFILE
	if (miss)
	{
		UINT32 us = (UINT32)(timer_us_gettime64() - miss_start);
		HWR_AddPatchCacheProfile(us);
		HWR_LogPatchMiss(gpatch, true, us);
	}
#endif
}

// -----------------+
// HWR_GetPatch     : Download a patch to the hardware cache and make it ready for use
// -----------------+
void HWR_GetPatch(GLPatch_t *gpatch)
{
	boolean miss = !gpatch->mipmap.downloaded && !gpatch->mipmap.grInfo.data;
#ifdef DC_RUNTIME_PROFILE
	UINT64 miss_start = miss ? timer_us_gettime64() : 0;
#endif

	// is it in hardware cache
	if (miss)
	{
		// load the software patch, PU_STATIC or the Z_Malloc for hardware patch will
		// flush the software patch before the conversion! oh yeah I suffered
		patch_t *ptr = W_CacheLumpNum(gpatch->patchlump, PU_STATIC);
#ifdef DC_RUNTIME_PROFILE
		hwr_miss_read_us = (UINT32)(timer_us_gettime64() - miss_start);
#endif
		HWR_MakePatch(ptr, gpatch, &gpatch->mipmap);

		// this is inefficient.. but the hardware patch in heap is purgeable so it should
		// not fragment memory, and besides the REAL cache here is the hardware memory
		HWR_KeepPatchSource(gpatch->patchlump, ptr);
	}

	HWD.pfnSetTexture(&gpatch->mipmap);
#ifdef DC_PVR
	HWR_DropUploadedPatchData(&gpatch->mipmap);
#endif
#ifdef DC_RUNTIME_PROFILE
	if (miss)
	{
		UINT32 us = (UINT32)(timer_us_gettime64() - miss_start);
		HWR_AddPatchCacheProfile(us);
		HWR_LogPatchMiss(gpatch, false, us);
	}
#endif
}


// -------------------+
// HWR_GetMappedPatch : Same as HWR_GetPatch for sprite color
// -------------------+
void HWR_GetMappedPatch(GLPatch_t *gpatch, const UINT8 *colormap)
{
	GLMipmap_t *grmip, *newmip;

	if (colormap == colormaps || colormap == NULL)
	{
		// Load the default (green) color in doom cache (temporary?) AND hardware cache
		HWR_GetPatch(gpatch);
		return;
	}

#ifdef DC_PVR
	// Share the untranslated texture and translate through a CLUT bank.
	HWR_GetPatch(gpatch);
	if (HWD.pfnSetTexturePalette(colormap))
		return;
#endif

	// search for the mimmap
	// skip the first (no colormap translated)
	for (grmip = &gpatch->mipmap; grmip->nextcolormap; )
	{
		grmip = grmip->nextcolormap;
		if (grmip->colormap == colormap)
		{
			HWR_LoadMappedPatch(grmip, gpatch);
			return;
		}
	}
	// not found, create it!
	// If we are here, the sprite with the current colormap is not already in hardware memory

	//BP: WARNING: don't free it manually without clearing the cache of harware renderer
	//              (it have a liste of mipmap)
	//    this malloc is cleared in HWR_FreeTextureCache
	//    (...) unfortunately z_malloc fragment alot the memory :(so malloc is better
	newmip = calloc(1, sizeof (*newmip));
	if (newmip == NULL)
		I_Error("%s: Out of memory", "HWR_GetMappedPatch");
	grmip->nextcolormap = newmip;

	newmip->colormap = colormap;
	HWR_LoadMappedPatch(newmip, gpatch);
}

static const INT32 picmode2GR[] =
{
	GR_TEXFMT_P_8,                // PALETTE
	0,                            // INTENSITY          (unsupported yet)
	GR_TEXFMT_ALPHA_INTENSITY_88, // INTENSITY_ALPHA    (corona use this)
	0,                            // RGB24              (unsupported yet)
	GR_RGBA,                      // RGBA32             (opengl only)
};

static void HWR_DrawPicInCache(UINT8 *block, INT32 pblockwidth, INT32 pblockheight,
	INT32 blockmodulo, pic_t *pic, INT32 bpp)
{
	INT32 i,j;
	fixed_t posx, posy, stepx, stepy;
	UINT8 *dest, *src, texel;
	INT32 picbpp;
	RGBA_t col;

	stepy = ((INT32)SHORT(pic->height)<<FRACBITS)/pblockheight;
	stepx = ((INT32)SHORT(pic->width)<<FRACBITS)/pblockwidth;
	picbpp = format2bpp[picmode2GR[pic->mode]];
	posy = 0;
	for (j = 0; j < pblockheight; j++)
	{
		posx = 0;
		dest = &block[j*blockmodulo];
		src = &pic->data[(posy>>FRACBITS)*SHORT(pic->width)*picbpp];
		for (i = 0; i < pblockwidth;i++)
		{
			switch (pic->mode)
			{ // source bpp
				case PALETTE :
					texel = src[(posx+FRACUNIT/2)>>FRACBITS];
					switch (bpp)
					{ // destination bpp
						case 1 :
							*dest++ = texel; break;
						case 2 :
							*(UINT16 *)dest = (UINT16)(texel | 0xff00);
							dest +=2;
							break;
						case 3 :
							col = V_GetColor(texel);
							((RGBA_t *)dest)->s.red   = col.s.red;
							((RGBA_t *)dest)->s.green = col.s.green;
							((RGBA_t *)dest)->s.blue  = col.s.blue;
							dest += 3;
							break;
						case 4 :
							*(RGBA_t *)dest = V_GetColor(texel);
							dest += 4;
							break;
					}
					break;
				case INTENSITY :
					*dest++ = src[(posx+FRACUNIT/2)>>FRACBITS];
					break;
				case INTENSITY_ALPHA : // assume dest bpp = 2
					*(UINT16*)dest = *((INT16 *)src + ((posx+FRACUNIT/2)>>FRACBITS));
					dest += 2;
					break;
				case RGB24 :
					break;  // not supported yet
				case RGBA32 : // assume dest bpp = 4
					dest += 4;
					*(UINT32 *)dest = *((UINT32 *)src + ((posx+FRACUNIT/2)>>FRACBITS));
					break;
			}
			posx += stepx;
		}
		posy += stepy;
	}
}

// -----------------+
// HWR_GetPic       : Download a Doom pic (raw row encoded with no 'holes')
// Returns          :
// -----------------+
GLPatch_t *HWR_GetPic(lumpnum_t lumpnum)
{
	GLPatch_t *grpatch;

	grpatch = W_GetGLPatch((UINT16)(lumpnum>>16), (UINT16)(lumpnum & 0xffff));

	if (!grpatch->mipmap.downloaded && !grpatch->mipmap.grInfo.data)
	{
		pic_t *pic;
		UINT8 *block;
		size_t len;
		INT32 newwidth, newheight;

		pic = W_CacheLumpNum(lumpnum, PU_STATIC);
		grpatch->width = SHORT(pic->width);
		grpatch->height = SHORT(pic->height);
		len = W_LumpLength(lumpnum) - sizeof (pic_t);

		grpatch->leftoffset = 0;
		grpatch->topoffset = 0;

		// find the good 3dfx size (boring spec)
		HWR_ResizeBlock (grpatch->width, grpatch->height, &grpatch->mipmap.grInfo);
		grpatch->mipmap.width = (UINT16)blockwidth;
		grpatch->mipmap.height = (UINT16)blockheight;

		if (pic->mode == PALETTE)
			grpatch->mipmap.grInfo.format = textureformat; // can be set by driver
		else
			grpatch->mipmap.grInfo.format = picmode2GR[pic->mode];

		Z_Free(grpatch->mipmap.grInfo.data);

		// allocate block
		block = MakeBlock(&grpatch->mipmap);

		// no rounddown, do not size up patches, so they don't look 'scaled'
		newwidth  = min(SHORT(pic->width),blockwidth);
		newheight = min(SHORT(pic->height),blockheight);

		if (grpatch->width  == blockwidth &&
			grpatch->height == blockheight &&
			format2bpp[grpatch->mipmap.grInfo.format] == format2bpp[picmode2GR[pic->mode]])
		{
			// no conversion needed
			M_Memcpy(grpatch->mipmap.grInfo.data, pic->data,len);
		}
		else
			HWR_DrawPicInCache(block, newwidth, newheight,
			                   blockwidth*format2bpp[grpatch->mipmap.grInfo.format],
			                   pic,
			                   format2bpp[grpatch->mipmap.grInfo.format]);

		Z_ChangeTag(pic, PU_CACHE);
		Z_ChangeTag(block, PU_HWRCACHE);

		grpatch->mipmap.flags = 0;
		grpatch->max_s = (float)newwidth  / (float)blockwidth;
		grpatch->max_t = (float)newheight / (float)blockheight;
	}
	HWD.pfnSetTexture(&grpatch->mipmap);
	//CONS_Printf("picloaded at %x as texture %d\n",grpatch->mipmap.grInfo.data, grpatch->mipmap.downloaded);

	return grpatch;
}

#endif //HWRENDER
