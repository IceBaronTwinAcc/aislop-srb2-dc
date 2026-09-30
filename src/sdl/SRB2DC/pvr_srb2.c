// Emacs style mode select   -*- C++ -*-
//-----------------------------------------------------------------------------
//
// Copyright (C) 2026
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
//-----------------------------------------------------------------------------
/// \file
/// \brief Native Dreamcast PowerVR implementation of the hardware driver API

#include <dc/asic.h>
#include <dc/flashrom.h>
#include <dc/pvr.h>
#include <dc/sq.h>
#include <dc/vblank.h>
#include <dc/video.h>
#include <kos/thread.h>
#include <arch/timer.h>
#include <malloc.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define _CREATE_DLL_
#include "../../doomdef.h"
#include "../../i_system.h"
#include "../../m_argv.h"
#include "../../screen.h"
#include "../../hardware/hw_drv.h"
#include "../../hardware/hw_main.h"
#include "../../w_wad.h"
#include "../../z_zone.h"
#include "pvr_srb2.h"

#define PVR_SCREEN_WIDTH 320
#define PVR_SCREEN_HEIGHT 240
#define PVR_MAX_POLY_VERTS 64
// Near plane plus the four guard-band planes can each add a vertex.
#define PVR_MAX_CLIPPED_VERTS (PVR_MAX_POLY_VERTS + 5)
// How far past the screen edges vertices may reach, in pixels. The TA
// misbins polygons with extreme screen coordinates on real hardware (it
// reports an object list pointer overflow and drops geometry), which
// happens with walls passing right beside the camera.
#define PVR_GUARD_BAND 512.0f
// The TA writes its own copy of every submitted polygon into this VRAM
// buffer (see PVR_TABytes), and real hardware silently drops everything
// past the end (ISP out of memory). Emulators don't enforce this limit, so
// PVR_SubmitPolygon keeps its own per-frame estimate under PVR_TA_BUDGET.
#define PVR_TA_VERTEX_BUFFER_SIZE (1024 * 1024)
#define PVR_TA_BUDGET (PVR_TA_VERTEX_BUFFER_SIZE - 32 * 1024)
// Extra sets of tile bins for tiles whose object pointer lists outgrow their
// first bin. Like the vertex buffer, real hardware drops geometry once these
// run out.
#define PVR_OPB_OVERFLOW_COUNT 6
// Per-list DMA buffers in main RAM; KOS double-buffers them, so each list
// gets half per frame. Polygons that don't fit are dropped. The OP list has
// no DMA buffer: opaque walls and flats go straight to the TA through the
// store queues while the frame is built (KOS hybrid mode). Big open rooms
// (THZ2) reach ~900 KB of OP data per frame, which would need ~2 MB of
// double-buffered main RAM.
#define PVR_TR_VERTEX_BUFFER_SIZE (256 * 1024)
#define PVR_PT_VERTEX_BUFFER_SIZE (256 * 1024)
#define PVR_PROFILE_INTERVAL 120
#define PVR_MAX_TEXTURE_DIMENSION 1024
#define PVR_HEADER_CACHE_SIZE 64
// Textures are evicted (least recently used first) once free texture VRAM
// drops below the threshold, until the target is free again. Uploads that
// still don't fit evict more and retry.
#define PVR_TEXTURE_EVICT_THRESHOLD (512 * 1024)
#define PVR_TEXTURE_EVICT_TARGET (1024 * 1024)

typedef struct
{
	float x;
	float y;
	float z;
	float u;
	float v;
} pvr_clipvert_t;

typedef struct
{
	UINT32 polygons;
	UINT32 triangles;
	UINT32 vertices;
	UINT32 headers;
	UINT32 texture_binds;
	UINT32 texture_uploads;
	size_t texture_bytes;
	uint64_t texture_us;
	uint64_t wait_us;
	uint64_t submit_us;
	uint64_t transform_us;
	uint64_t context_us;
	uint64_t project_us;
	uint64_t dma_us;
} pvr_profile_frame_t;

typedef struct
{
	UINT32 texture;
	FBITFIELD flags;
	pvr_list_t list;
	boolean bilinear;
	boolean valid;
	pvr_poly_hdr_t header;
} pvr_header_cache_entry_t;

static I_Error_t pvr_error;
static RGBA_t pvr_palette[256];
static FTextureInfo *pvr_texture_head;
static FTextureInfo *pvr_current_texture;
// 1 + CLUT bank overriding pvr_current_texture's own (see
// SetTexturePalette), or 0 for none.
static UINT32 pvr_current_bank;
static FTransform pvr_transform;
static boolean pvr_have_transform;
static boolean pvr_initialized;
static boolean pvr_scene_open;
static boolean pvr_bilinear = true;
static float pvr_fov = 90.0f;
static float pvr_near_clip = NZCLIP_PLANE;
static boolean pvr_fog_enabled = false;
// Depth-fog tint, updated from HWD_SET_RENDERDIST_FOGCOLOR (defaults to
// black until the game pushes an actual sky color).
static float pvr_fog_r = 0.0f, pvr_fog_g = 0.0f, pvr_fog_b = 0.0f;
// Frame clear color requested through ClearBuffer. A frame that renders a
// fogged 3D view clears to the fog color instead, so gaps past the render
// distance blend with the fog.
static float pvr_clear_r = 0.0f, pvr_clear_g = 0.0f, pvr_clear_b = 0.0f;
static boolean pvr_frame_fogged = false;
static float pvr_projection_scale = 1.0f;
static float pvr_projection_center_x;
static float pvr_projection_center_y;
static float pvr_projection_x;
static float pvr_projection_y;
typedef float pvr_sh4_matrix_t[4][4];

extern void mat_load(const pvr_sh4_matrix_t *src);

static pvr_sh4_matrix_t pvr_matrix __attribute__((aligned(32)));
static INT32 pvr_view_x;
static INT32 pvr_view_y;
// Output resolution: 320x240 (240p) or 640x480 (480p on VGA, else 480i).
// 2D and 3D coordinates are scaled to it; the game still runs at 320x200.
static INT32 pvr_screen_w = PVR_SCREEN_WIDTH;
static INT32 pvr_screen_h = PVR_SCREEN_HEIGHT;
static boolean pvr_high_res = true;
static INT32 pvr_pending_high_res = -1;
static INT32 pvr_refresh_rate = 60;
static INT32 pvr_view_w = PVR_SCREEN_WIDTH;
static INT32 pvr_view_h = PVR_SCREEN_HEIGHT;
// Staging area for one directly submitted OP polygon (header + strip).
static pvr_vertex_t pvr_direct_stage[1 + PVR_MAX_CLIPPED_VERTS] __attribute__((aligned(32)));
static size_t pvr_ta_bytes;
static size_t pvr_ta_peak;
static UINT8 pvr_tr_buffer[PVR_TR_VERTEX_BUFFER_SIZE] __attribute__((aligned(32)));
static UINT8 pvr_pt_buffer[PVR_PT_VERTEX_BUFFER_SIZE] __attribute__((aligned(32)));
static pvr_clipvert_t pvr_transformed[PVR_MAX_POLY_VERTS];
static pvr_clipvert_t pvr_clipped[PVR_MAX_CLIPPED_VERTS];
static pvr_clipvert_t pvr_guard_clipped[PVR_MAX_CLIPPED_VERTS];
static pvr_vertex_t pvr_projected[PVR_MAX_CLIPPED_VERTS];
static pvr_header_cache_entry_t pvr_header_cache[PVR_HEADER_CACHE_SIZE];
static pvr_header_cache_entry_t pvr_active_contexts[5];
static UINT32 pvr_twiddle_table[PVR_MAX_TEXTURE_DIMENSION];
static size_t pvr_twiddle_x[PVR_MAX_TEXTURE_DIMENSION];
static boolean pvr_profile_enabled;
static uint64_t pvr_upload_alloc_us, pvr_upload_convert_us, pvr_upload_load_us;
static boolean pvr_profile_detailed;
static UINT32 pvr_profile_frames;
static pvr_profile_frame_t pvr_profile_frame;
static pvr_profile_frame_t pvr_profile_total;
static uint64_t pvr_profile_frame_start;
static uint64_t pvr_profile_last_finish;
static uint64_t pvr_profile_interval_us;
static size_t pvr_list_bytes[5];
static size_t pvr_list_peak[5];
static UINT32 pvr_list_drops[5];
static UINT32 pvr_frame_number = 1;

static boolean pvr_mipmaps_enabled = true;
static UINT8 *pvr_mip_lut; // 4-bit-per-channel RGB -> nearest palette index
static UINT8 pvr_mip_rgb[256][3];

// Byte offset of an N x N level inside an 8bpp mipmapped texture, indexed
// by log2(N); the 1x1 level sits at offset 3 (hardware layout).
static const UINT32 pvr_mip_offset[11] =
{
	0x00003, 0x00004, 0x00008, 0x00018, 0x00058, 0x00158,
	0x00558, 0x01558, 0x05558, 0x15558, 0x55558
};

static pvr_ptr_t *pvr_deferred_frees;
static size_t pvr_deferred_free_count;
static size_t pvr_deferred_free_capacity;

// Waits until every finished scene has been rendered. pvr_wait_render_done()
// alone isn't enough right after pvr_scene_finish(): until the TA is done
// and the IRQ starts the render, render_busy is still clear.
static void PVR_WaitSubmittedScenes(void)
{
	pvr_wait_ready();
	pvr_wait_render_done();
}

// Texture VRAM referenced by the scene being built can't be released yet:
// the chunk allocator writes its free-list links into the freed VRAM (and
// may hand it to a new upload) before the PVR reads the texels, which shows
// up as stray pixels in the first texels of loading-screen fonts/borders.
static void PVR_ReleaseTextureMemory(UINT32 downloaded)
{
	if (!downloaded)
		return;
	if (pvr_scene_open)
	{
		if (pvr_deferred_free_count == pvr_deferred_free_capacity)
		{
			size_t capacity = pvr_deferred_free_capacity
				? pvr_deferred_free_capacity * 2 : 256;
			pvr_ptr_t *grown = realloc(pvr_deferred_frees,
				capacity * sizeof (*grown));

			if (grown)
			{
				pvr_deferred_frees = grown;
				pvr_deferred_free_capacity = capacity;
			}
		}
		if (pvr_deferred_free_count < pvr_deferred_free_capacity)
		{
			pvr_deferred_frees[pvr_deferred_free_count++] =
				(pvr_ptr_t)(uintptr_t)downloaded;
			return;
		}
	}
	pvr_mem_free((pvr_ptr_t)(uintptr_t)downloaded);
}

static void PVR_FlushDeferredFrees(void)
{
	size_t i;

	if (!pvr_deferred_free_count)
		return;
	PVR_WaitSubmittedScenes();
	for (i = 0; i < pvr_deferred_free_count; i++)
		pvr_mem_free(pvr_deferred_frees[i]);
	pvr_deferred_free_count = 0;
}

static void PVR_EvictUnusedTextures(boolean force)
{
	boolean evicted = false;

	if (!force && pvr_mem_available() >= PVR_TEXTURE_EVICT_THRESHOLD)
		return;

	pvr_wait_render_done();
	while (pvr_mem_available() < PVR_TEXTURE_EVICT_TARGET)
	{
		FTextureInfo **link, **oldest = NULL;
		FTextureInfo *texture;

		// Between scenes nothing new references textures yet, so a forced
		// eviction (e.g. while precaching a level, when every texture looks
		// used this frame) may take any of them.
		for (link = &pvr_texture_head; *link; link = &(*link)->nextmipmap)
		{
			texture = *link;
			if (texture->pvr_last_used == pvr_frame_number
				&& (!force || pvr_scene_open))
				continue;
			// <= prefers the oldest upload among equally stale textures.
			if (!oldest || texture->pvr_last_used <= (*oldest)->pvr_last_used)
				oldest = link;
		}
		if (!oldest)
			break;
		texture = *oldest;
		*oldest = texture->nextmipmap;
		// A texture the open scene hasn't referenced can be freed right away
		// (the previous render is done); deferring it would reclaim nothing
		// for the upload that forced this eviction.
		if (pvr_scene_open && texture->pvr_last_used != pvr_frame_number)
			pvr_mem_free((pvr_ptr_t)(uintptr_t)texture->downloaded);
		else
			PVR_ReleaseTextureMemory(texture->downloaded);
		texture->downloaded = 0;
		texture->nextmipmap = NULL;
		texture->pvr_last_used = 0;
		if (pvr_current_texture == texture)
			pvr_current_texture = NULL;
		evicted = true;
	}
	if (evicted)
		memset(pvr_header_cache, 0, sizeof (pvr_header_cache));
}

// Level precaching stops uploading once free texture VRAM would leave less
// than this, so the first frames don't immediately evict what it loaded.
size_t PVR_TexturePrecacheRoom(void)
{
	size_t available = pvr_mem_available();
	size_t reserve = PVR_TEXTURE_EVICT_TARGET + 256 * 1024;

	return available > reserve ? available - reserve : 0;
}

// KOS's own per-frame vertex buffer for a list is only HALF of the buffer we
// hand to pvr_set_vertbuf() (it splits it for double-buffering across
// frames), so that half is the true hard ceiling ("b->size[i]" in
// pvr_scene.c). At pvr_scene_finish() KOS unconditionally appends a 32-byte
// zero-marker after our last primitive (plus another 32 bytes if the list
// was otherwise empty) *without* checking capacity first, so cutting our own
// budget exactly to that half leaves no room for it and trips KOS's
// "b->ptr[i] <= b->size[i]" assertion (fatal crash) the moment a scene gets
// close to full. Reserve a safety margin well above that worst case (two
// full vertices' worth) so our own "buffer exhausted, drop polygons" path
// always triggers before KOS's trailer can overrun the real buffer.
#define PVR_LIST_CAPACITY_MARGIN (2 * sizeof (pvr_vertex_t) + 64)

static size_t PVR_ListCapacity(pvr_list_t list)
{
	switch (list)
	{
		case PVR_LIST_OP_POLY:
			return PVR_TA_BUDGET;
		case PVR_LIST_TR_POLY:
			return sizeof (pvr_tr_buffer) / 2 - PVR_LIST_CAPACITY_MARGIN;
		case PVR_LIST_PT_POLY:
			return sizeof (pvr_pt_buffer) / 2 - PVR_LIST_CAPACITY_MARGIN;
		default:
			return 0;
	}
}

static void PVR_InitTwiddleTable(void)
{
	UINT32 i;

	for (i = 0; i < PVR_MAX_TEXTURE_DIMENSION; i++)
	{
		UINT32 source = i;
		UINT32 result = 0;
		UINT32 bit;

		for (bit = 0; bit < 10; bit++)
		{
			result |= (source & 1) << (bit * 2);
			source >>= 1;
		}
		pvr_twiddle_table[i] = result;
	}
}

static void PVR_UpdateProjection(void)
{
	float fov = pvr_have_transform ? pvr_transform.fovxangle : pvr_fov;

	if (pvr_have_transform && pvr_transform.splitscreen
		&& pvr_transform.fovxangle == 90.0f)
		fov = 53.13f;
	pvr_projection_scale = 1.0f / tanf(fov * (float)M_PI / 360.0f);
	pvr_projection_center_x = pvr_view_x + pvr_view_w * 0.5f;
	pvr_projection_center_y = pvr_view_y + pvr_view_h * 0.5f;
	pvr_projection_x = pvr_projection_scale * pvr_view_w * 0.5f;
	pvr_projection_y = pvr_projection_scale * pvr_view_h * 0.5f;
}

// Fraction of the output height kept for the picture (the rest becomes
// black bars at the top and bottom) so CRTs that overscan vertically don't
// cut off the top and bottom lines; see HWD_SET_SCREENSIZE. The width is
// left alone.
static float pvr_screen_size = 1.0f;
static INT32 pvr_clip_rect[4] = {0, 0, BASEVIDWIDTH, BASEVIDHEIGHT};
// False until the renderer sets a clip rect; the boot screen is drawn before
// that and must use the whole picture.
static boolean pvr_clip_rect_set = false;

// Points the viewport at a sub-rectangle of the picture, given as fractions
// of the game screen, then refreshes the projection.
static void PVR_SetView(float x0, float y0, float x1, float y1)
{
	float w = (float)pvr_screen_w;
	float h = pvr_screen_h * pvr_screen_size;
	float oy = (pvr_screen_h - h) * 0.5f;

	pvr_view_x = (INT32)(x0 * w);
	pvr_view_y = (INT32)(oy + y0 * h);
	pvr_view_w = (INT32)(x1 * w) - pvr_view_x;
	pvr_view_h = (INT32)(oy + y1 * h) - pvr_view_y;
	PVR_UpdateProjection();
}

static void PVR_SetViewFromClipRect(void)
{
	float w = (float)max(1, vid.width), h = (float)max(1, vid.height);

	if (!pvr_clip_rect_set)
	{
		PVR_SetView(0.0f, 0.0f, 1.0f, 1.0f);
		return;
	}
	PVR_SetView(pvr_clip_rect[0] / w, pvr_clip_rect[1] / h,
		pvr_clip_rect[2] / w, pvr_clip_rect[3] / h);
}

static void PVR_BeginScene(void)
{
	if (!pvr_scene_open)
	{
		uint64_t start = pvr_profile_enabled ? timer_us_gettime64() : 0;

		pvr_wait_ready();
		if (pvr_profile_enabled)
			pvr_profile_frame.wait_us += timer_us_gettime64() - start;
		pvr_scene_begin();
		// Keep the OP list open for direct submission for the whole frame,
		// but release the store queues between polygons so other threads
		// (and texture uploads) can use them.
		pvr_list_begin(PVR_LIST_OP_POLY);
		sq_unlock();
		memset(pvr_list_bytes, 0, sizeof (pvr_list_bytes));
		pvr_ta_bytes = 0;
		memset(pvr_active_contexts, 0, sizeof (pvr_active_contexts));
		pvr_scene_open = true;
		pvr_profile_frame_start = start;
	}
}

static void PVR_ProfileFinishFrame(void)
{
	uint64_t now;
	pvr_stats_t stats;

	if (!pvr_profile_enabled)
		return;

	now = timer_us_gettime64();
	if (pvr_profile_frame_start)
		pvr_profile_frame.submit_us += now - pvr_profile_frame_start;
	if (pvr_profile_last_finish)
		pvr_profile_interval_us += now - pvr_profile_last_finish;
	pvr_profile_last_finish = now;

	pvr_profile_total.polygons += pvr_profile_frame.polygons;
	pvr_profile_total.triangles += pvr_profile_frame.triangles;
	pvr_profile_total.vertices += pvr_profile_frame.vertices;
	pvr_profile_total.headers += pvr_profile_frame.headers;
	pvr_profile_total.texture_binds += pvr_profile_frame.texture_binds;
	pvr_profile_total.texture_uploads += pvr_profile_frame.texture_uploads;
	pvr_profile_total.texture_bytes += pvr_profile_frame.texture_bytes;
	pvr_profile_total.texture_us += pvr_profile_frame.texture_us;
	pvr_profile_total.wait_us += pvr_profile_frame.wait_us;
	pvr_profile_total.submit_us += pvr_profile_frame.submit_us;
	pvr_profile_total.transform_us += pvr_profile_frame.transform_us;
	pvr_profile_total.context_us += pvr_profile_frame.context_us;
	pvr_profile_total.project_us += pvr_profile_frame.project_us;
	pvr_profile_total.dma_us += pvr_profile_frame.dma_us;
	pvr_profile_frames++;

	if (pvr_profile_frames == PVR_PROFILE_INTERVAL)
	{
		float divisor = (float)PVR_PROFILE_INTERVAL;
		float frame_ms = (float)pvr_profile_interval_us
			/ (1000.0f * (PVR_PROFILE_INTERVAL - 1));

		memset(&stats, 0, sizeof (stats));
		pvr_get_stats(&stats);
		I_OutputMsg("PVR profile: %.1f fps frame %.2fms submit %.2fms "
			"wait %.2fms GPU %.2f/%.2fms\n",
			frame_ms > 0.0f ? 1000.0f / frame_ms : 0.0f,
			frame_ms,
			(float)pvr_profile_total.submit_us / (1000.0f * divisor),
			(float)pvr_profile_total.wait_us / (1000.0f * divisor),
			(float)stats.reg_last_time / 1000000.0f,
			(float)stats.rnd_last_time / 1000000.0f);
		I_OutputMsg("PVR geometry: poly %.0f tri %.0f vert %.0f hdr %.0f "
			"bind %.0f upload %.2f/%.1fKB/%.2fms\n",
			(float)pvr_profile_total.polygons / divisor,
			(float)pvr_profile_total.triangles / divisor,
			(float)pvr_profile_total.vertices / divisor,
			(float)pvr_profile_total.headers / divisor,
			(float)pvr_profile_total.texture_binds / divisor,
			(float)pvr_profile_total.texture_uploads / divisor,
			(float)pvr_profile_total.texture_bytes / (1024.0f * divisor),
			(float)pvr_profile_total.texture_us / (1000.0f * divisor));
		I_OutputMsg("PVR upload phases: alloc %.2fms convert %.2fms load %.2fms\n",
			(float)pvr_upload_alloc_us / (1000.0f * divisor),
			(float)pvr_upload_convert_us / (1000.0f * divisor),
			(float)pvr_upload_load_us / (1000.0f * divisor));
		pvr_upload_alloc_us = pvr_upload_convert_us = pvr_upload_load_us = 0;
		I_OutputMsg("PVR memory: vertex %.1fKB VRAM %.1fKB free\n",
			(float)stats.vtx_buffer_used / 1024.0f,
			(float)(pvr_mem_available() / 1024));
		I_OutputMsg("PVR lists: peak TA~%uKB/%uKB OP %uKB TR %uKB/%uKB "
			"PT %uKB/%uKB drops OP %u TR %u PT %u\n",
			(unsigned)(pvr_ta_peak / 1024),
			(unsigned)(PVR_TA_BUDGET / 1024),
			(unsigned)(pvr_list_peak[PVR_LIST_OP_POLY] / 1024),
			(unsigned)(pvr_list_peak[PVR_LIST_TR_POLY] / 1024),
			(unsigned)(PVR_ListCapacity(PVR_LIST_TR_POLY) / 1024),
			(unsigned)(pvr_list_peak[PVR_LIST_PT_POLY] / 1024),
			(unsigned)(PVR_ListCapacity(PVR_LIST_PT_POLY) / 1024),
			(unsigned)pvr_list_drops[PVR_LIST_OP_POLY],
			(unsigned)pvr_list_drops[PVR_LIST_TR_POLY],
			(unsigned)pvr_list_drops[PVR_LIST_PT_POLY]);
		memset(pvr_list_peak, 0, sizeof (pvr_list_peak));
		pvr_ta_peak = 0;
		memset(pvr_list_drops, 0, sizeof (pvr_list_drops));
		if (pvr_profile_detailed)
			I_OutputMsg("PVR CPU: xform %.2fms context %.2fms project %.2fms "
				"DMA %.2fms\n",
				(float)pvr_profile_total.transform_us / (1000.0f * divisor),
				(float)pvr_profile_total.context_us / (1000.0f * divisor),
				(float)pvr_profile_total.project_us / (1000.0f * divisor),
				(float)pvr_profile_total.dma_us / (1000.0f * divisor));
		memset(&pvr_profile_total, 0, sizeof (pvr_profile_total));
		pvr_profile_frames = 0;
		pvr_profile_interval_us = 0;
		pvr_profile_last_finish = 0;
	}

	memset(&pvr_profile_frame, 0, sizeof (pvr_profile_frame));
	pvr_profile_frame_start = 0;
}

static UINT32 PVR_Color(const FSurfaceInfo *surface, FBITFIELD flags)
{
	RGBA_t color;

	if ((flags & PF_Modulated) && surface)
		color = surface->FlatColor;
	else
		color.rgba = 0xffffffff;

	if (flags & PF_Invisible)
		color.s.alpha = 0;

	return ((UINT32)color.s.alpha << 24)
		| ((UINT32)color.s.red << 16)
		| ((UINT32)color.s.green << 8)
		| color.s.blue;
}

static pvr_list_t PVR_ListForFlags(FBITFIELD flags)
{
	if ((flags & PF_Blending) == PF_Masked)
		return PVR_LIST_PT_POLY;
	if (flags & PF_Blending)
		return PVR_LIST_TR_POLY;
	return PVR_LIST_OP_POLY;
}

static void PVR_ConfigureContext(pvr_poly_cxt_t *context, FBITFIELD flags,
	pvr_list_t list)
{
	boolean textured = !(flags & PF_NoTexture) && pvr_current_texture
		&& pvr_current_texture->downloaded;

	if (textured)
	{
		INT32 clamp = PVR_UVCLAMP_NONE;
		// Bilinear filtering blends raw texel values before the palette
		// lookup happens, so it produces garbage on paletted (index-based)
		// textures -- always sample those with nearest-neighbour instead.
		boolean can_filter = pvr_current_texture->pvr_bpp != 1;

		pvr_poly_cxt_txr(context, list,
			pvr_current_bank ? (PVR_TXRFMT_PAL8BPP
				| PVR_TXRFMT_8BPP_PAL(pvr_current_bank - 1))
				: pvr_current_texture->pvr_format,
			pvr_current_texture->width, pvr_current_texture->height,
			(pvr_ptr_t)(uintptr_t)pvr_current_texture->downloaded,
			(pvr_bilinear && can_filter) ? PVR_FILTER_BILINEAR : PVR_FILTER_NEAREST);

		if (!(pvr_current_texture->flags & TF_WRAPX)
			&& !(flags & PF_ForceWrapX))
			clamp |= PVR_UVCLAMP_U;
		if ((!(pvr_current_texture->flags & TF_WRAPY)
			&& !(flags & PF_ForceWrapY)) || (flags & PF_RemoveYWrap))
			clamp |= PVR_UVCLAMP_V;
		context->txr.uv_clamp = clamp;
		if (pvr_current_texture->pvr_mipmapped)
			context->txr.mipmap = PVR_MIPMAP_ENABLE;
		context->txr.alpha = PVR_TXRALPHA_ENABLE;
		context->txr.env = (flags & PF_Modulated)
			? PVR_TXRENV_MODULATEALPHA : PVR_TXRENV_REPLACE;
	}
	else
		pvr_poly_cxt_col(context, list);

	context->gen.culling = PVR_CULLING_NONE;
	context->gen.shading = PVR_SHADE_GOURAUD;
	// Depth-tested polys are real level geometry (walls/planes); apply the
	// same table fog used to mask the hw_renderdist BSP cutoff to them, but
	// never to 2D/HUD-style polys (PF_NoDepthTest), which aren't meant to
	// fade with distance.
	context->gen.fog_type = (pvr_fog_enabled && !(flags & PF_NoDepthTest))
		? PVR_FOG_TABLE : PVR_FOG_DISABLE;
	context->depth.comparison = (flags & PF_NoDepthTest)
		? PVR_DEPTHCMP_ALWAYS : PVR_DEPTHCMP_GEQUAL;
	context->depth.write = (flags & PF_Occlude)
		? PVR_DEPTHWRITE_ENABLE : PVR_DEPTHWRITE_DISABLE;

	if (list == PVR_LIST_TR_POLY)
	{
		context->gen.alpha = PVR_ALPHA_ENABLE;

		switch (flags & PF_Blending)
		{
			case PF_Additive & PF_Blending:
				context->blend.src = PVR_BLEND_SRCALPHA;
				context->blend.dst = PVR_BLEND_ONE;
				break;
			case PF_Environment & PF_Blending:
				context->blend.src = PVR_BLEND_ONE;
				context->blend.dst = PVR_BLEND_INVSRCALPHA;
				break;
			case PF_Substractive & PF_Blending:
				context->blend.src = PVR_BLEND_ZERO;
				context->blend.dst = PVR_BLEND_INVSRCALPHA;
				break;
			default:
				context->blend.src = PVR_BLEND_SRCALPHA;
				context->blend.dst = PVR_BLEND_INVSRCALPHA;
				break;
		}
	}
}

static const pvr_header_cache_entry_t *PVR_GetHeader(FBITFIELD flags,
	pvr_list_t list)
{
	boolean textured = !(flags & PF_NoTexture) && pvr_current_texture
		&& pvr_current_texture->downloaded;
	// VRAM addresses are 32-byte aligned; the low bits distinguish palette
	// bank overrides of the same texture data.
	UINT32 texture = textured
		? (pvr_current_texture->downloaded | pvr_current_bank) : 0;
	UINT32 hash = texture ^ (UINT32)flags ^ ((UINT32)list << 24)
		^ (pvr_bilinear ? 0x80000000U : 0);
	pvr_header_cache_entry_t *entry =
		&pvr_header_cache[(hash ^ (hash >> 11) ^ (hash >> 19))
			& (PVR_HEADER_CACHE_SIZE - 1)];

	if (!entry->valid || entry->texture != texture || entry->flags != flags
		|| entry->list != list || entry->bilinear != pvr_bilinear)
	{
		pvr_poly_cxt_t context;

		PVR_ConfigureContext(&context, flags, list);
		pvr_poly_compile(&entry->header, &context);
		entry->texture = texture;
		entry->flags = flags;
		entry->list = list;
		entry->bilinear = pvr_bilinear;
		entry->valid = true;
	}

	return entry;
}

static pvr_clipvert_t PVR_TransformVertex(const FOutVector *input)
{
	pvr_clipvert_t output;
	float x = input->x;
	float y = input->y;
	float z = input->z;

	if (pvr_have_transform)
	{
		register float tx __asm__("fr12") = x;
		register float ty __asm__("fr13") = y;
		register float tz __asm__("fr14") = z;
		__asm__ __volatile__(
			"fldi1 fr15\n"
			"ftrv xmtrx, fv12\n"
			: "=f" (tx), "=f" (ty), "=f" (tz)
			: "0" (tx), "1" (ty), "2" (tz)
			: "fr15");
		x = tx;
		y = ty;
		z = tz;
		output.x = x;
		output.y = y;
		output.z = z;
	}
	else
	{
		output.x = x;
		output.y = y;
		output.z = -z;
	}
	output.u = input->sow;
	output.v = input->tow;
	return output;
}

static pvr_clipvert_t PVR_IntersectNear(const pvr_clipvert_t *a,
	const pvr_clipvert_t *b)
{
	pvr_clipvert_t result;
	float scale = (-pvr_near_clip - a->z) / (b->z - a->z);

	result.x = a->x + (b->x - a->x) * scale;
	result.y = a->y + (b->y - a->y) * scale;
	result.z = -pvr_near_clip;
	result.u = a->u + (b->u - a->u) * scale;
	result.v = a->v + (b->v - a->v) * scale;
	return result;
}

static FUINT PVR_ClipNear(const pvr_clipvert_t *input, FUINT count,
	pvr_clipvert_t *output)
{
	FUINT i;
	FUINT outcount = 0;
	pvr_clipvert_t previous = input[count - 1];
	boolean previous_inside = previous.z <= -pvr_near_clip;

	for (i = 0; i < count; i++)
	{
		pvr_clipvert_t current = input[i];
		boolean current_inside = current.z <= -pvr_near_clip;

		if (current_inside != previous_inside)
			output[outcount++] = PVR_IntersectNear(&previous, &current);
		if (current_inside)
			output[outcount++] = current;

		previous = current;
		previous_inside = current_inside;
	}

	return outcount;
}

// Keeps the side of the plane a*x + b*y + c*(-z) >= 0. Every term is linear
// in view space, so interpolating all attributes linearly is exact.
static FUINT PVR_ClipPlane(const pvr_clipvert_t *input, FUINT count,
	pvr_clipvert_t *output, float a, float b, float c)
{
	FUINT i, outcount = 0;
	const pvr_clipvert_t *previous = &input[count - 1];
	float previous_d = a * previous->x + b * previous->y - c * previous->z;

	for (i = 0; i < count; i++)
	{
		const pvr_clipvert_t *current = &input[i];
		float current_d = a * current->x + b * current->y - c * current->z;

		if ((current_d >= 0.0f) != (previous_d >= 0.0f))
		{
			float t = previous_d / (previous_d - current_d);
			pvr_clipvert_t *v = &output[outcount++];

			v->x = previous->x + (current->x - previous->x) * t;
			v->y = previous->y + (current->y - previous->y) * t;
			v->z = previous->z + (current->z - previous->z) * t;
			v->u = previous->u + (current->u - previous->u) * t;
			v->v = previous->v + (current->v - previous->v) * t;
		}
		if (current_d >= 0.0f)
			output[outcount++] = *current;
		previous = current;
		previous_d = current_d;
	}
	return outcount;
}

// Frustum outcodes of a view-space vertex: bits 0-3 are the guard-band
// planes (left, right, top, bottom), bits 4-7 the same screen edges without
// the guard band, bit 8 the near plane. The planes pass through the eye, so
// the tests are exact for vertices at any depth.
#define PVR_OUT_GUARD 0x00fu
#define PVR_OUT_SCREEN 0x0f0u
#define PVR_OUT_NEAR 0x100u
#define PVR_CULL_MARGIN 2.0f

static inline UINT32 PVR_Outcode(const pvr_clipvert_t *v)
{
	const float x = v->x, y = v->y, w = -v->z;
	const float sx = pvr_projection_x * x, sy = pvr_projection_y * y;
	const float cx = pvr_projection_center_x, cy = pvr_projection_center_y;
	UINT32 code = 0;
	float left = sx + cx * w, right = (pvr_screen_w - cx) * w - sx;
	float top = cy * w - sy, bottom = sy + (pvr_screen_h - cy) * w;
	const float guard = PVR_GUARD_BAND * w, margin = PVR_CULL_MARGIN * w;

	if (left + guard < 0.0f) code |= 0x01;
	if (right + guard < 0.0f) code |= 0x02;
	if (top + guard < 0.0f) code |= 0x04;
	if (bottom + guard < 0.0f) code |= 0x08;
	if (left + margin < 0.0f) code |= 0x10;
	if (right + margin < 0.0f) code |= 0x20;
	if (top + margin < 0.0f) code |= 0x40;
	if (bottom + margin < 0.0f) code |= 0x80;
	if (w < pvr_near_clip) code |= PVR_OUT_NEAR;
	return code;
}

// Clips a polygon (already in front of the near plane) to the screen plus
// PVR_GUARD_BAND on every side. Returns the vertices to draw and their
// count in *count; most polygons pass through untouched.
static const pvr_clipvert_t *PVR_ClipGuardBand(const pvr_clipvert_t *input,
	FUINT *count, UINT32 outside)
{
	const float cx = pvr_projection_center_x, cy = pvr_projection_center_y;
	const float px = pvr_projection_x, py = pvr_projection_y;
	const float planes[4][3] =
	{
		{px, 0.0f, cx + PVR_GUARD_BAND},
		{-px, 0.0f, pvr_screen_w + PVR_GUARD_BAND - cx},
		{0.0f, -py, cy + PVR_GUARD_BAND},
		{0.0f, py, pvr_screen_h + PVR_GUARD_BAND - cy},
	};
	pvr_clipvert_t *buffers[2] = {pvr_guard_clipped, pvr_clipped};
	const pvr_clipvert_t *current = input;
	FUINT n = *count, i, plane;
	INT32 target = 0;

	for (plane = 0; plane < 4 && n >= 3; plane++)
	{
		const float a = planes[plane][0], b = planes[plane][1], c = planes[plane][2];

		if (!(outside & (1u << plane)))
			continue;
		for (i = 0; i < n; i++)
			if (a * current[i].x + b * current[i].y - c * current[i].z < 0.0f)
				break;
		if (i == n)
			continue;
		// Never write into the buffer being read.
		if (buffers[target] == current)
			target ^= 1;
		n = PVR_ClipPlane(current, n, buffers[target], a, b, c);
		current = buffers[target];
		target ^= 1;
	}
	*count = n;
	return current;
}

static void PVR_ProjectVertex(const pvr_clipvert_t *input, pvr_vertex_t *output)
{
	float inverse_z = -1.0f / input->z;

	output->x = pvr_projection_center_x
		+ input->x * inverse_z * pvr_projection_x;
	output->y = pvr_projection_center_y
		- input->y * inverse_z * pvr_projection_y;
	output->z = inverse_z;
	output->u = input->u;
	output->v = input->v;
	output->oargb = 0;
}

// Conservative size of the TA's own copy of a strip: it stores the strip in
// blocks of up to 6 triangles, each with the 3-word ISP/TSP/TCW parameters
// and its vertices (the last two of a block are repeated in the next), at
// up to 6 words (X, Y, Z, U, V, colour) per vertex.
static size_t PVR_TABytes(FUINT strip_count)
{
	size_t blocks = (strip_count - 2 + 5) / 6;

	return blocks * 12 + (strip_count + 2 * (blocks - 1)) * 24;
}

static void PVR_SubmitPolygon(const pvr_clipvert_t *vertices, FUINT count,
	const FSurfaceInfo *surface, FBITFIELD flags)
{
	const pvr_header_cache_entry_t *header;
	pvr_header_cache_entry_t *active;
	pvr_poly_hdr_t *destination;
	pvr_vertex_t *strip;
	UINT32 color = PVR_Color(surface, flags);
	pvr_list_t list = PVR_ListForFlags(flags);
	FUINT i;
	FUINT strip_count;
	size_t submission_size;
	size_t ta_size;
	boolean header_changed;
	uint64_t profile_start = pvr_profile_detailed ? timer_us_gettime64() : 0;

	// Walls always arrive as PF_Masked, but most wall textures have no holes
	// and don't need the PT list's alpha test. Send those to the OP list:
	// it's cheaper for the PVR to render, and it keeps the PT list's vertex
	// budget free for real cutouts (big rooms used to overflow it and lose
	// walls).
	if (list == PVR_LIST_PT_POLY && !(flags & PF_NoTexture)
		&& pvr_current_texture && (pvr_current_texture->flags & TF_OPAQUE))
	{
		flags &= ~PF_Blending;
		list = PVR_LIST_OP_POLY;
	}
	// Solid sprites arrive as fully opaque PF_Translucent|PF_Occlude and rely
	// on GL's alpha test to keep their transparent texels out of the depth
	// buffer. The TR list has no alpha test, so the whole quad would write
	// depth and hide water/translucent geometry behind it; the PT list's
	// alpha test matches the GL behaviour.
	if (list == PVR_LIST_TR_POLY && (flags & PF_Occlude)
		&& (flags & PF_Blending) == PF_Translucent && (color >> 24) == 0xFF)
	{
		flags = (flags & ~PF_Blending) | PF_Masked;
		list = PVR_LIST_PT_POLY;
	}
	// The PVR renders whole lists in OP, PT, TR order regardless of
	// submission order, so an opaque 2D overlay (e.g. the continue screen's
	// black fill) would end up underneath the level's cutout and translucent
	// geometry. TR is drawn last and in submission order (autosort is off),
	// so keep every 2D poly there to preserve the painter's order.
	else if ((flags & PF_NoDepthTest) && list != PVR_LIST_TR_POLY)
	{
		flags = (flags & ~PF_Blending) | PF_Translucent;
		list = PVR_LIST_TR_POLY;
	}

	header = PVR_GetHeader(flags, list);
	if (pvr_profile_detailed)
		pvr_profile_frame.context_us += timer_us_gettime64() - profile_start;

	strip_count = count;
	PVR_BeginScene();
	active = &pvr_active_contexts[list];
	header_changed = !active->valid || active->texture != header->texture
		|| active->flags != header->flags
		|| active->bilinear != header->bilinear;
	submission_size = (header_changed ? sizeof (*destination) : 0)
		+ strip_count * sizeof (*strip);
	ta_size = PVR_TABytes(strip_count);
	if (pvr_list_bytes[list] + submission_size >= PVR_ListCapacity(list)
		|| pvr_ta_bytes + ta_size > PVR_TA_BUDGET)
	{
		// A genuinely busy scene (many sprites/transparent polys at once)
		// can fill a list's per-frame vertex budget. Historically this was
		// treated as fatal to avoid corrupting the TA FIFO, but crashing the
		// whole game over a transient overdraw spike is worse than dropping
		// the extra polygons for this frame: skip them and keep playing.
		static boolean warned[5];
		pvr_list_drops[list]++;
		if (!warned[list])
		{
			I_OutputMsg("PVR: list %d buffer exhausted (%lu bytes used), "
				"dropping polygons this frame\n",
				(INT32)list, (unsigned long)pvr_list_bytes[list]);
			warned[list] = true;
		}
		return;
	}
	destination = (list == PVR_LIST_OP_POLY)
		? (pvr_poly_hdr_t *)pvr_direct_stage : pvr_vertbuf_tail(list);
	if (header_changed)
	{
		*destination = header->header;
		active->texture = header->texture;
		active->flags = header->flags;
		active->bilinear = header->bilinear;
		active->valid = true;
		strip = (pvr_vertex_t *)(destination + 1);
		if (pvr_profile_enabled)
			pvr_profile_frame.headers++;
	}
	else
		strip = (pvr_vertex_t *)destination;

	if (pvr_profile_detailed)
		profile_start = timer_us_gettime64();
	if (count == 3)
	{
		for (i = 0; i < 3; i++)
			PVR_ProjectVertex(&vertices[i], &strip[i]);
	}
	else if (count == 4)
	{
		PVR_ProjectVertex(&vertices[1], &strip[0]);
		PVR_ProjectVertex(&vertices[2], &strip[1]);
		PVR_ProjectVertex(&vertices[0], &strip[2]);
		PVR_ProjectVertex(&vertices[3], &strip[3]);
	}
	else
	{
		// Convex polygon as a zig-zag strip: v0, v1, vN-1, v2, vN-2, ...
		// n vertices instead of the 3n-6 of a degenerate-joined fan.
		FUINT lo = 1, hi = count - 1;

		for (i = 0; i < count; i++)
			PVR_ProjectVertex(&vertices[i], &pvr_projected[i]);
		strip[0] = pvr_projected[0];
		for (strip_count = 1; strip_count < count; strip_count++)
			strip[strip_count] = pvr_projected[(strip_count & 1) ? lo++ : hi--];
	}
	for (i = 0; i < strip_count; i++)
	{
		strip[i].flags = PVR_CMD_VERTEX;
		strip[i].argb = color;
	}
	strip[strip_count - 1].flags = PVR_CMD_VERTEX_EOL;
	if (pvr_profile_detailed)
	{
		pvr_profile_frame.project_us += timer_us_gettime64() - profile_start;
		profile_start = timer_us_gettime64();
	}
	if (list == PVR_LIST_OP_POLY)
	{
		sq_lock((void *)PVR_TA_INPUT);
		sq_fast_cpy(SQ_MASK_DEST(PVR_TA_INPUT), pvr_direct_stage,
			submission_size >> 5);
		sq_unlock();
	}
	else
		pvr_vertbuf_written(list, submission_size);
	pvr_list_bytes[list] += submission_size;
	pvr_ta_bytes += ta_size;
	if (pvr_ta_bytes > pvr_ta_peak)
		pvr_ta_peak = pvr_ta_bytes;
	if (pvr_list_bytes[list] > pvr_list_peak[list])
		pvr_list_peak[list] = pvr_list_bytes[list];
	if (pvr_profile_detailed)
		pvr_profile_frame.dma_us += timer_us_gettime64() - profile_start;

	if (pvr_profile_enabled)
	{
		pvr_profile_frame.triangles += count - 2;
		pvr_profile_frame.vertices += strip_count;
	}
}

// Picks the timing for the current resolution and the requested refresh
// rate. VGA is always 60Hz (and progressive at 640x480); 50Hz uses KOS's
// PAL modes.
static void PVR_SetVideoMode(INT32 refresh_rate)
{
	boolean vga = vid_check_cable() == CT_VGA;

	pvr_refresh_rate = refresh_rate;
	pvr_screen_w = pvr_high_res ? 640 : 320;
	pvr_screen_h = pvr_high_res ? 480 : 240;
	if (pvr_high_res)
	{
		if (vga)
			vid_set_mode(DM_640x480_VGA, PM_RGB565);
		else if (refresh_rate == 50)
			vid_set_mode(DM_640x480_PAL_IL, PM_RGB565);
		else
			vid_set_mode(DM_640x480_NTSC_IL, PM_RGB565);
		return;
	}
	if (!vga && refresh_rate == 50)
	{
		vid_set_mode(DM_320x240_PAL, PM_RGB565);
		return;
	}

	vid_set_mode(DM_320x240, PM_RGB565);
	if (vid_mode && vid_mode->cable_type != CT_VGA
		&& !(vid_mode->flags & VID_PAL) && vid_mode->scanlines == 262)
	{
		// KOS's 240p NTSC timing starts the picture 7 lines lower than
		// retail software (and its own 480i mode), pushing the bottom of
		// the 2D HUD/menus off the display. Shift the bitmap and border
		// windows up to the standard position.
		vid_mode_t mode = *vid_mode;
		INT32 shift = (INT32)mode.bitmapy - 17;

		if (shift > 0)
		{
			mode.bitmapy -= shift;
			mode.bordery1 -= shift;
			mode.bordery2 -= shift;
			vid_set_mode_ex(&mode);
		}
	}
}

static INT32 pvr_last_renderdist = -1;

// Loads a truly linear distance fog table (0 at start, full at end). KOS's
// pvr_fog_table_linear() follows a steep power curve instead, which fogged
// geometry completely at about half the intended distance, so walls well
// inside the render distance vanished into the fog color.
// The PVR scales each pixel's 1/w (1/distance here) by the fog density
// register, clamps it to [1, 256), and looks it up in a 128-entry table
// whose entry i sits at 2^(i>>4) * (16 + (i&15)) / 16. With the density
// set to the end distance, entry 0 is exactly at the end.
static void PVR_LoadLinearFogTable(float start, float end)
{
	float table[129];
	INT32 i;

	for (i = 0; i <= 128; i++)
	{
		float scaled = (i == 128) ? 256.0f
			: (float)(1 << (i >> 4)) * (float)(16 + (i & 15)) / 16.0f;
		float distance = end / scaled;
		float f = (distance - start) / (end - start);

		table[i] = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
	}
	pvr_fog_far_depth(end);
	pvr_fog_table_custom(table);
}
static void PVR_UploadPalette(void);
EXPORT void HWRAPI(ClearMipMapCache) (void);
static boolean PVR_StartHardware(void);
static void PVR_RemoveFrameHooks(void);

// Switching resolution reallocates the framebuffers, so the PVR is shut
// down and brought back up between frames. Every texture is dropped and
// re-uploaded on demand; palettes and the fog table are restored.
static void PVR_ApplyPendingResolution(void)
{
	boolean high_res;

	if (pvr_pending_high_res < 0)
		return;
	high_res = pvr_pending_high_res != 0;
	pvr_pending_high_res = -1;
	if (high_res == pvr_high_res || !pvr_initialized)
	{
		pvr_high_res = high_res;
		return;
	}

	ClearMipMapCache();
	PVR_RemoveFrameHooks();
	pvr_shutdown();
	pvr_high_res = high_res;
	PVR_SetVideoMode(pvr_refresh_rate);
	if (!PVR_StartHardware())
		pvr_error("PVR: failed to reinitialize at %dx%d\n",
			pvr_screen_w, pvr_screen_h);
	PVR_UploadPalette();
	if (pvr_last_renderdist > 0)
	{
		pvr_fog_table_color(1.0f, pvr_fog_r, pvr_fog_g, pvr_fog_b);
		PVR_LoadLinearFogTable((float)pvr_last_renderdist * 0.5f,
			(float)pvr_last_renderdist);
	}
	PVR_SetViewFromClipRect();
	I_OutputMsg("PVR: output resolution %dx%d (%lu KB texture VRAM free)\n",
		pvr_screen_w, pvr_screen_h,
		(unsigned long)(pvr_mem_available() / 1024));
}

static boolean PVR_VideoModeIsPAL(void)
{
	return vid_mode && (vid_mode->flags & VID_PAL) != 0;
}

// KOS always holds a finished render until the next vertical blank before
// flipping to it. With V-SYNC off, the render-done interrupt runs KOS's own
// vblank flip logic straight away instead: the frame is shown (and the next
// render can start) immediately, at the cost of tearing.
void pvr_vblank_handler(uint32 code, void *data); // KOS internal

static volatile boolean pvr_vsync = true;
static boolean pvr_half_rate;
static volatile UINT32 pvr_vblank_count;
static UINT32 pvr_last_submit_vblank;
static int pvr_vblank_handle = -1;
static asic_evt_handler_entry_t pvr_kos_renderdone;

static void PVR_RenderDoneHandler(uint32 code, void *data)
{
	(void)data;
	if (pvr_kos_renderdone.hdl)
		pvr_kos_renderdone.hdl(code, pvr_kos_renderdone.data);
	if (!pvr_vsync)
		pvr_vblank_handler(code, NULL);
}

static void PVR_VBlankCounter(uint32 code, void *data)
{
	(void)code;
	(void)data;
	pvr_vblank_count++;
}

static volatile UINT32 pvr_ta_errors[PVR_TA_ERROR_TYPES];
static volatile UINT32 pvr_ta_vertex_peak, pvr_ta_opb_peak;

static const uint16_t pvr_ta_error_events[PVR_TA_ERROR_TYPES] =
{
	ASIC_EVT_PVR_ISP_OUTOFMEM,
	ASIC_EVT_PVR_PARAM_OUTOFMEM,
	ASIC_EVT_PVR_OPB_OUTOFMEM,
	ASIC_EVT_PVR_TA_INPUT_ERR,
	ASIC_EVT_PVR_TA_INPUT_OVERFLOW,
};

static void PVR_TAErrorHandler(uint32 code, void *data)
{
	size_t i;

	(void)data;
	for (i = 0; i < PVR_TA_ERROR_TYPES; i++)
		if (pvr_ta_error_events[i] == code)
			pvr_ta_errors[i]++;
}

// Each list-done interrupt samples how far the TA has written into its
// vertex (ISP/TSP parameter) buffer and its object pointer overflow area,
// then passes the event on to KOS.
static const uint16_t pvr_list_done_events[] =
{
	ASIC_EVT_PVR_OPAQUEDONE,
	ASIC_EVT_PVR_TRANSDONE,
	ASIC_EVT_PVR_PTDONE,
};
#define PVR_LIST_DONE_EVENTS (sizeof (pvr_list_done_events) / sizeof (*pvr_list_done_events))
static asic_evt_handler_entry_t pvr_kos_listdone[PVR_LIST_DONE_EVENTS];

static void PVR_ListDoneHandler(uint32 code, void *data)
{
	INT32 vertex = (INT32)(PVR_GET(PVR_TA_VERTBUF_POS) - PVR_GET(PVR_TA_VERTBUF_START));
	UINT32 opb_init = PVR_GET(PVR_TA_OPB_INIT);
	UINT32 opb_pos = PVR_GET(PVR_TA_OPB_POS);
	INT32 opb;
	size_t i;

	// The next-OPB register is documented as a byte address, but KOS's own
	// debug output treats it as a word address; accept either.
	if (opb_pos < opb_init)
		opb_pos <<= 2;
	opb = (INT32)(opb_pos - opb_init);

	(void)data;
	if (vertex > (INT32)pvr_ta_vertex_peak)
		pvr_ta_vertex_peak = (UINT32)vertex;
	if (opb > (INT32)pvr_ta_opb_peak)
		pvr_ta_opb_peak = (UINT32)opb;
	for (i = 0; i < PVR_LIST_DONE_EVENTS; i++)
		if (pvr_list_done_events[i] == code && pvr_kos_listdone[i].hdl)
			pvr_kos_listdone[i].hdl(code, pvr_kos_listdone[i].data);
}

// Reports the TA buffer peaks and error counts since the last call. Only meaningful on real hardware: emulators neither advance the
// TA write pointers nor raise these errors.
void PVR_GetTAStats(pvr_ta_stats_t *stats)
{
	size_t i;

	stats->vertex_peak_kb = pvr_ta_vertex_peak / 1024;
	stats->vertex_size_kb = PVR_TA_VERTEX_BUFFER_SIZE / 1024;
	stats->opb_peak_kb = pvr_ta_opb_peak / 1024;
	stats->opb_size_kb = (PVR_GET(PVR_TA_OPB_END) - PVR_GET(PVR_TA_OPB_INIT)) / 1024;
	for (i = 0; i < PVR_TA_ERROR_TYPES; i++)
	{
		stats->errors[i] = pvr_ta_errors[i];
		pvr_ta_errors[i] = 0;
	}
	pvr_ta_vertex_peak = pvr_ta_opb_peak = 0;
}

static void PVR_InstallFrameHooks(void)
{
	size_t i;

	pvr_kos_renderdone = asic_evt_set_handler(ASIC_EVT_PVR_RENDERDONE_TSP,
		PVR_RenderDoneHandler, NULL);
	for (i = 0; i < PVR_TA_ERROR_TYPES; i++)
	{
		asic_evt_set_handler(pvr_ta_error_events[i], PVR_TAErrorHandler, NULL);
		asic_evt_enable(pvr_ta_error_events[i], ASIC_IRQ_DEFAULT);
	}
	for (i = 0; i < PVR_LIST_DONE_EVENTS; i++)
		pvr_kos_listdone[i] = asic_evt_set_handler(pvr_list_done_events[i],
			PVR_ListDoneHandler, NULL);
	if (pvr_vblank_handle < 0)
		pvr_vblank_handle = vblank_handler_add(PVR_VBlankCounter, NULL);
}

static void PVR_RemoveFrameHooks(void)
{
	size_t i;

	for (i = 0; i < PVR_TA_ERROR_TYPES; i++)
	{
		asic_evt_disable(pvr_ta_error_events[i], ASIC_IRQ_DEFAULT);
		asic_evt_set_handler(pvr_ta_error_events[i], NULL, NULL);
	}
	for (i = 0; i < PVR_LIST_DONE_EVENTS; i++)
	{
		if (pvr_kos_listdone[i].hdl)
			asic_evt_set_handler(pvr_list_done_events[i],
				pvr_kos_listdone[i].hdl, pvr_kos_listdone[i].data);
		pvr_kos_listdone[i].hdl = NULL;
	}
	if (pvr_kos_renderdone.hdl)
		asic_evt_set_handler(ASIC_EVT_PVR_RENDERDONE_TSP,
			pvr_kos_renderdone.hdl, pvr_kos_renderdone.data);
	pvr_kos_renderdone.hdl = NULL;
	if (pvr_vblank_handle >= 0)
		vblank_handler_remove(pvr_vblank_handle);
	pvr_vblank_handle = -1;
}

// The half refresh rate limit keeps every frame on screen for at least two
// vertical blanks (30fps at 60Hz, 25fps at 50Hz), giving even frame pacing
// instead of the 35Hz game tic rate's uneven mix of one- and two-vblank
// frames.
static void PVR_WaitForFrameSlot(void)
{
	if (!pvr_half_rate)
		return;
	while ((UINT32)(pvr_vblank_count - pvr_last_submit_vblank) < 2)
		thd_sleep(1);
	pvr_last_submit_vblank = pvr_vblank_count;
}

// Brings up the PVR for the current video mode; also used to rebuild it
// after a resolution change.
static boolean PVR_StartHardware(void)
{
	pvr_init_params_t params =
	{
		{PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_32,
		 PVR_BINSIZE_0, PVR_BINSIZE_16},
		PVR_TA_VERTEX_BUFFER_SIZE,
		1,
		0,
		1,
		PVR_OPB_OVERFLOW_COUNT,
		0
	};

	if (pvr_init(&params) < 0)
		return false;
	PVR_InstallFrameHooks();

	pvr_set_vertbuf(PVR_LIST_TR_POLY, pvr_tr_buffer, sizeof (pvr_tr_buffer));
	pvr_set_vertbuf(PVR_LIST_PT_POLY, pvr_pt_buffer, sizeof (pvr_pt_buffer));
	pvr_set_bg_color(0.0f, 0.0f, 0.0f);
	memset(pvr_header_cache, 0, sizeof (pvr_header_cache));
	pvr_set_pal_format(PVR_PAL_ARGB4444);
	return true;
}

EXPORT boolean HWRAPI(Init) (I_Error_t ErrorFunction)
{
	pvr_error = ErrorFunction;
	PVR_RemoveFrameHooks();
	pvr_shutdown();
	PVR_SetVideoMode(flashrom_get_region() == FLASHROM_REGION_EUROPE ? 50 : 60);
	if (!PVR_StartHardware())
		return false;
	PVR_SetView(0.0f, 0.0f, 1.0f, 1.0f);
	PVR_InitTwiddleTable();
#ifdef DC_RUNTIME_PROFILE
	pvr_profile_enabled = true;
	pvr_profile_detailed = true;
#else
	pvr_profile_enabled = M_CheckParm("-pvrprofile") != 0;
	pvr_profile_detailed = M_CheckParm("-pvrprofiledetail") != 0;
#endif
	if (pvr_profile_detailed)
		pvr_profile_enabled = true;
	PVR_UpdateProjection();
	pvr_initialized = true;
	I_OutputMsg("Native Dreamcast PowerVR renderer initialized at %dx%d "
		"(%lu KB texture VRAM free)\n", pvr_screen_w, pvr_screen_h,
		(unsigned long)(pvr_mem_available() / 1024));
	if (pvr_profile_enabled)
		I_OutputMsg("PVR profiling enabled\n");
	return true;
}

boolean PVR_SetMode(INT32 width, INT32 height)
{
	(void)width;
	(void)height;
	PVR_SetView(0.0f, 0.0f, 1.0f, 1.0f);
	HWR_Startup();
	return pvr_initialized;
}

// Covers the bars above and below the shrunken picture with black. The TR
// list is drawn last and in submission order, so this lands on top of the
// frame.
static void PVR_DrawScreenBorder(void)
{
	float h = pvr_screen_h * pvr_screen_size;
	float y0 = (float)(INT32)((pvr_screen_h - h) * 0.5f);
	float sw = (float)pvr_screen_w, sh = (float)pvr_screen_h;
	float y1 = sh - y0;
	const float rects[2][4] =
	{
		{0.0f, 0.0f, sw, y0}, {0.0f, y1, sw, sh},
	};
	float cx = pvr_projection_center_x, cy = pvr_projection_center_y;
	float px = pvr_projection_x, py = pvr_projection_y;
	FSurfaceInfo surface;
	pvr_clipvert_t quad[4];
	INT32 i, j;

	if (pvr_screen_size >= 1.0f)
		return;
	// Make PVR_ProjectVertex pass screen coordinates straight through.
	pvr_projection_center_x = pvr_projection_center_y = 0.0f;
	pvr_projection_x = 1.0f;
	pvr_projection_y = -1.0f;
	surface.FlatColor.rgba = 0;
	surface.FlatColor.s.alpha = 0xFF;
	for (i = 0; i < 2; i++)
	{
		for (j = 0; j < 4; j++)
		{
			quad[j].x = (j == 1 || j == 2) ? rects[i][2] : rects[i][0];
			quad[j].y = (j >= 2) ? rects[i][3] : rects[i][1];
			quad[j].z = -1.0f;
			quad[j].u = quad[j].v = 0.0f;
		}
		PVR_SubmitPolygon(quad, 4, &surface,
			PF_NoTexture | PF_Modulated | PF_NoDepthTest | PF_Translucent);
	}
	pvr_projection_center_x = cx;
	pvr_projection_center_y = cy;
	pvr_projection_x = px;
	pvr_projection_y = py;
}

void PVR_FinishUpdate(boolean waitvbl)
{
	pvr_vsync = waitvbl;
	if (!pvr_scene_open)
		return;

	PVR_DrawScreenBorder();

	if (pvr_frame_fogged)
		pvr_set_bg_color(pvr_fog_r, pvr_fog_g, pvr_fog_b);
	else
		pvr_set_bg_color(pvr_clear_r, pvr_clear_g, pvr_clear_b);
	pvr_frame_fogged = false;

	// Close the directly submitted OP list (pvr_list_finish releases the
	// store queue lock that pvr_list_begin took).
	sq_lock((void *)PVR_TA_INPUT);
	pvr_list_finish();
	PVR_WaitForFrameSlot();
	pvr_scene_finish();
	pvr_scene_open = false;
	PVR_FlushDeferredFrees();
	PVR_ApplyPendingResolution();
	PVR_EvictUnusedTextures(false);
	PVR_ProfileFinishFrame();
	pvr_frame_number++;
	if (!pvr_frame_number)
		pvr_frame_number = 1;
}

void PVR_Shutdown(void)
{
	if (!pvr_initialized)
		return;
	PVR_FinishUpdate(pvr_vsync);
	ClearMipMapCache();
	PVR_RemoveFrameHooks();
	pvr_shutdown();
	pvr_initialized = false;
}

EXPORT void HWRAPI(FinishUpdate) (INT32 waitvbl)
{
	PVR_FinishUpdate((boolean)waitvbl);
}

// --------------------------------------------------------------------------
// Push the software palette into the PVR's hardware CLUT. Every 8bpp
// texture samples bank 1, the palette with HWR_PATCHES_CHROMAKEY_COLORINDEX
// forced fully transparent; textures that must stay opaque have that index
// replaced by its look-alike at upload (see SetTexture). This lets plain
// palette-indexed graphics (the vast majority of SRB2's art) upload to VRAM
// as native 8bpp PVR_TXRFMT_PAL8BPP textures instead of being expanded to
// 16-bit truecolor, halving both VRAM usage and twiddle/DMA cost.
//
// The other three 8bpp banks hold translated copies of that palette for
// translation colormaps (player/skin colors, boss flash, text colors): a
// translated sprite then shares the untranslated sprite's VRAM texture and
// just points its poly header at the translated bank, instead of being
// decoded and uploaded again as a separate colormapped texture.
// --------------------------------------------------------------------------
#define PVR_PALETTE_BANK_CHROMAKEY 1
#define PVR_PALETTE_TRANSLATED_BANKS 3

static const UINT8 pvr_translated_bank[PVR_PALETTE_TRANSLATED_BANKS] = {0, 2, 3};

static const UINT8 *pvr_bank_colormap[PVR_PALETTE_TRANSLATED_BANKS];
static UINT32 pvr_bank_last_used[PVR_PALETTE_TRANSLATED_BANKS];

static UINT32 PVR_PaletteEntry(INT32 index)
{
	return (UINT32)((pvr_palette[index].s.alpha >> 4) << 12)
		| ((UINT32)(pvr_palette[index].s.red >> 4) << 8)
		| ((UINT32)(pvr_palette[index].s.green >> 4) << 4)
		| (UINT32)(pvr_palette[index].s.blue >> 4);
}

static void PVR_UploadTranslatedBank(INT32 slot)
{
	const UINT8 *colormap = pvr_bank_colormap[slot];
	INT32 base = pvr_translated_bank[slot] * 256;
	INT32 i;

	// Mirrors HWR_DrawPatchInCache: real chromakey-colored texels were
	// already replaced by HWR_CHROMAKEY_EQUIVALENTCOLORINDEX in the texture.
	for (i = 0; i < 256; i++)
		pvr_set_pal_entry(base + i, i == HWR_PATCHES_CHROMAKEY_COLORINDEX
			? 0 : PVR_PaletteEntry(colormap[i]));
}

static void PVR_UploadPalette(void)
{
	INT32 i;

	for (i = 0; i < 256; i++)
	{
		UINT32 entry = PVR_PaletteEntry(i);

		pvr_set_pal_entry(PVR_PALETTE_BANK_CHROMAKEY * 256 + i,
			i == HWR_PATCHES_CHROMAKEY_COLORINDEX ? 0 : entry);
	}
	for (i = 0; i < PVR_PALETTE_TRANSLATED_BANKS; i++)
		if (pvr_bank_colormap[i])
			PVR_UploadTranslatedBank(i);
}

// Draw the current (8bpp, chromakeyed) texture through colormap. Returns
// false when no bank can take it this frame; the caller then falls back to
// a separately uploaded colormapped texture.
EXPORT boolean HWRAPI(SetTexturePalette) (const UINT8 *colormap)
{
	INT32 i, slot = -1;

	if (!pvr_current_texture || !pvr_current_texture->downloaded
		|| pvr_current_texture->pvr_bpp != 1)
		return false;

	for (i = 0; i < PVR_PALETTE_TRANSLATED_BANKS; i++)
		if (pvr_bank_colormap[i] == colormap)
			break;
	if (i < PVR_PALETTE_TRANSLATED_BANKS)
		slot = i;
	else
	{
		for (i = 0; i < PVR_PALETTE_TRANSLATED_BANKS; i++)
			if (slot < 0 || pvr_bank_last_used[i] < pvr_bank_last_used[slot])
				slot = i;
		// The CLUT is read at render time, so a bank referenced by this
		// scene can't be rewritten; one referenced by the previous scene
		// may still be rendering, so wait that out (rare: only when more
		// than two colormaps alternate).
		if (pvr_bank_last_used[slot] == pvr_frame_number)
			return false;
		if (pvr_bank_last_used[slot] + 1 == pvr_frame_number)
			pvr_wait_render_done();
		pvr_bank_colormap[slot] = colormap;
		PVR_UploadTranslatedBank(slot);
	}
	pvr_bank_last_used[slot] = pvr_frame_number;
	pvr_current_bank = 1 + pvr_translated_bank[slot];
	return true;
}

// Paletted textures pick up a new palette through the CLUT for free; only
// 16-bit textures (whose colors were baked from the old palette at upload
// time) have to be dropped and re-uploaded.
static void PVR_EvictTruecolorTextures(void)
{
	FTextureInfo **link = &pvr_texture_head;
	boolean evicted = false;

	while (*link)
	{
		FTextureInfo *texture = *link;

		if (texture->pvr_bpp == 1)
		{
			link = &texture->nextmipmap;
			continue;
		}
		if (!evicted && !pvr_scene_open)
			PVR_WaitSubmittedScenes();
		*link = texture->nextmipmap;
		PVR_ReleaseTextureMemory(texture->downloaded);
		texture->downloaded = 0;
		texture->nextmipmap = NULL;
		texture->pvr_last_used = 0;
		if (pvr_current_texture == texture)
			pvr_current_texture = NULL;
		evicted = true;
	}
	if (evicted)
		memset(pvr_header_cache, 0, sizeof (pvr_header_cache));
}

// Drops every uploaded level wall/flat so it gets re-uploaded with (or
// without) a mipmap chain after the mipmap option changes.
static void PVR_EvictMipmappableTextures(void)
{
	FTextureInfo **link = &pvr_texture_head;
	boolean evicted = false;

	while (*link)
	{
		FTextureInfo *texture = *link;

		if (!(texture->flags & TF_MIPMAPPABLE))
		{
			link = &texture->nextmipmap;
			continue;
		}
		if (!evicted && !pvr_scene_open)
			PVR_WaitSubmittedScenes();
		*link = texture->nextmipmap;
		PVR_ReleaseTextureMemory(texture->downloaded);
		texture->downloaded = 0;
		texture->nextmipmap = NULL;
		texture->pvr_last_used = 0;
		if (pvr_current_texture == texture)
			pvr_current_texture = NULL;
		evicted = true;
	}
	if (evicted)
		memset(pvr_header_cache, 0, sizeof (pvr_header_cache));
}

// Smaller mip levels are averaged in RGB against the base PLAYPAL and mapped
// back to the nearest palette index. Palette flashes and fades still work,
// since they only change the CLUT the indices are looked up in.
static boolean PVR_InitMipLUT(void)
{
	lumpnum_t lump;
	const UINT8 *playpal;
	INT32 i, r, g, b;

	if (pvr_mip_lut)
		return true;
	lump = W_CheckNumForName("PLAYPAL");
	if (lump == LUMPERROR || W_LumpLength(lump) < 768)
		return false;
	pvr_mip_lut = malloc(4096);
	if (!pvr_mip_lut)
		return false;
	playpal = W_CacheLumpNum(lump, PU_STATIC);
	for (i = 0; i < 256; i++)
	{
		pvr_mip_rgb[i][0] = playpal[i * 3];
		pvr_mip_rgb[i][1] = playpal[i * 3 + 1];
		pvr_mip_rgb[i][2] = playpal[i * 3 + 2];
	}
	Z_Free((void *)playpal);

	for (r = 0; r < 16; r++)
		for (g = 0; g < 16; g++)
			for (b = 0; b < 16; b++)
			{
				INT32 best = 0, best_distance = 0x7FFFFFFF;

				for (i = 0; i < 256; i++)
				{
					INT32 dr, dg, db, distance;

					if (i == HWR_PATCHES_CHROMAKEY_COLORINDEX)
						continue;
					dr = pvr_mip_rgb[i][0] - r * 17;
					dg = pvr_mip_rgb[i][1] - g * 17;
					db = pvr_mip_rgb[i][2] - b * 17;
					distance = dr * dr * 3 + dg * dg * 4 + db * db * 2;
					if (distance < best_distance)
					{
						best_distance = distance;
						best = i;
					}
				}
				pvr_mip_lut[(r << 8) | (g << 4) | b] = (UINT8)best;
			}
	return true;
}

// Halves a size*2 square level of palette indices into size x size. A texel
// becomes the chromakey (a hole) only when most of its 2x2 source block is.
static void PVR_DownsampleIndexed(const UINT8 *source, UINT8 *destination,
	UINT32 size, boolean chromakeyed)
{
	const UINT32 stride = size * 2;
	UINT32 x, y;

	for (y = 0; y < size; y++)
	{
		const UINT8 *row0 = source + (size_t)y * 2 * stride;
		const UINT8 *row1 = row0 + stride;

		for (x = 0; x < size; x++)
		{
			UINT8 texels[4];
			UINT32 i, opaque = 0, r = 0, g = 0, b = 0;

			texels[0] = row0[x * 2];
			texels[1] = row0[x * 2 + 1];
			texels[2] = row1[x * 2];
			texels[3] = row1[x * 2 + 1];
			if (texels[0] == texels[1] && texels[0] == texels[2]
				&& texels[0] == texels[3])
			{
				*destination++ = texels[0];
				continue;
			}
			for (i = 0; i < 4; i++)
			{
				if (chromakeyed && texels[i] == HWR_PATCHES_CHROMAKEY_COLORINDEX)
					continue;
				r += pvr_mip_rgb[texels[i]][0];
				g += pvr_mip_rgb[texels[i]][1];
				b += pvr_mip_rgb[texels[i]][2];
				opaque++;
			}
			if (opaque < 2)
			{
				*destination++ = HWR_PATCHES_CHROMAKEY_COLORINDEX;
				continue;
			}
			r = (r / opaque + 8) >> 4;
			g = (g / opaque + 8) >> 4;
			b = (b / opaque + 8) >> 4;
			*destination++ = pvr_mip_lut[(min(r, 15) << 8)
				| (min(g, 15) << 4) | min(b, 15)];
		}
	}
}

// Writes a size x size linear level into its twiddled position.
static void PVR_TwiddleSquare8(const UINT8 *source, UINT8 *destination,
	UINT32 size)
{
	UINT32 x, y;

	for (y = 0; y < size; y++)
		for (x = 0; x < size; x++)
			destination[pvr_twiddle_table[y] | (pvr_twiddle_table[x] << 1)] =
				*source++;
}

// Fills in every level below the base. Returns false when scratch memory
// is unavailable.
static boolean PVR_BuildMipChain(const FTextureInfo *texture, UINT8 *upload)
{
	const UINT32 base = texture->width;
	const boolean chromakeyed = (texture->flags & TF_CHROMAKEYED) != 0;
	UINT8 *scratch = malloc(((size_t)base * base) / 4 + ((size_t)base * base) / 16 + 1);
	const UINT8 *previous = texture->grInfo.data;
	UINT8 *levels[2];
	UINT32 size, level;
	INT32 flip = 0;

	if (!scratch)
		return false;
	levels[0] = scratch;
	levels[1] = scratch + ((size_t)base * base) / 4;
	for (size = base / 2, level = 0; (1U << level) < base; level++)
		;
	for (; size >= 1; size /= 2)
	{
		UINT8 *current = levels[flip];

		level--;
		PVR_DownsampleIndexed(previous, current, size, chromakeyed);
		PVR_TwiddleSquare8(current, upload + pvr_mip_offset[level], size);
		previous = current;
		flip ^= 1;
	}
	free(scratch);
	return true;
}

EXPORT void HWRAPI(PVRSetPalette) (RGBA_t *palette, RGBA_t *gamma)
{
	static RGBA_t previous[256];
	INT32 i;

	for (i = 0; i < 256; i++)
	{
		pvr_palette[i].s.red = (UINT8)min(255,
			(palette[i].s.red * gamma->s.red) / 127);
		pvr_palette[i].s.green = (UINT8)min(255,
			(palette[i].s.green * gamma->s.green) / 127);
		pvr_palette[i].s.blue = (UINT8)min(255,
			(palette[i].s.blue * gamma->s.blue) / 127);
		pvr_palette[i].s.alpha = palette[i].s.alpha;
	}
	PVR_UploadPalette();
	// Level loads reset the palette to the one already in use; keep the
	// converted truecolor textures then.
	if (memcmp(previous, pvr_palette, sizeof (previous)))
	{
		memcpy(previous, pvr_palette, sizeof (previous));
		PVR_EvictTruecolorTextures();
	}
}

EXPORT void HWRAPI(ClearMipMapCache) (void)
{
	FTextureInfo *texture = pvr_texture_head;

	if (!pvr_scene_open)
		PVR_WaitSubmittedScenes();
	while (texture)
	{
		FTextureInfo *next = texture->nextmipmap;
		PVR_ReleaseTextureMemory(texture->downloaded);
		texture->downloaded = 0;
		texture->nextmipmap = NULL;
		texture->pvr_last_used = 0;
		texture = next;
	}
	pvr_texture_head = NULL;
	pvr_current_texture = NULL;
	memset(pvr_header_cache, 0, sizeof (pvr_header_cache));
}

EXPORT void HWRAPI(SetTexture) (FTextureInfo *texture)
{
	UINT8 *converted;
	UINT8 *destination;
	pvr_ptr_t allocation;
	size_t pixels;
	size_t bytes_per_pixel;
	size_t bytes;
	size_t upload_bytes;
	UINT32 x;
	UINT32 y;
	UINT32 minimum;
	UINT32 mask;
	size_t block_size;
	size_t base_offset = 0;
	boolean mipmapped;
	uint64_t upload_start = pvr_profile_enabled ? timer_us_gettime64() : 0;

	pvr_current_texture = texture;
	pvr_current_bank = 0;
	if (pvr_profile_enabled)
		pvr_profile_frame.texture_binds++;
	if (texture)
		texture->pvr_last_used = pvr_frame_number;
	if (!texture || texture->downloaded)
		return;

	if (texture->width < 8 || texture->height < 8
		|| texture->width > PVR_MAX_TEXTURE_DIMENSION
		|| texture->height > PVR_MAX_TEXTURE_DIMENSION
		|| (texture->width & (texture->width - 1))
		|| (texture->height & (texture->height - 1)))
		pvr_error("PVR: invalid texture dimensions %ux%u\n",
			texture->width, texture->height);

	// Plain palette-indexed graphics (the overwhelming majority of SRB2's
	// walls, flats and sprites) upload directly to the PVR's native 8bpp
	// paletted format instead of being expanded to 16-bit truecolor -- this
	// halves both VRAM usage and twiddle/DMA cost. Formats needing per-pixel
	// alpha (AP_88, alpha/intensity, RGBA) still get expanded to ARGB4444.
	bytes_per_pixel = texture->grInfo.format == GR_TEXFMT_P_8 ? 1 : 2;
	texture->pvr_bpp = (UINT8)bytes_per_pixel;
	texture->pvr_format = bytes_per_pixel == 1
		? (PVR_TXRFMT_PAL8BPP | PVR_TXRFMT_8BPP_PAL(PVR_PALETTE_BANK_CHROMAKEY))
		: PVR_TXRFMT_ARGB4444;

	// The PVR only mipmaps square textures, so non-square walls keep a
	// single level.
	mipmapped = pvr_mipmaps_enabled && bytes_per_pixel == 1
		&& (texture->flags & TF_MIPMAPPABLE)
		&& texture->width == texture->height && PVR_InitMipLUT();

	pixels = (size_t)texture->width * texture->height;
retry_without_mipmaps:
	base_offset = 0;
	if (mipmapped)
	{
		UINT32 level = 0;

		while ((1U << level) < texture->width)
			level++;
		base_offset = pvr_mip_offset[level];
	}
	bytes = base_offset + pixels * bytes_per_pixel;
	upload_bytes = (bytes + 31) & ~(size_t)31;
	minimum = min(texture->width, texture->height);
	mask = minimum - 1;
	block_size = (size_t)minimum * minimum;
	for (x = 0; x < texture->width; x++)
		pvr_twiddle_x[x] = (pvr_twiddle_table[x & mask] << 1)
			+ (x / minimum) * block_size;

	allocation = pvr_mem_malloc(upload_bytes);
	if (!allocation)
	{
		// Uploads between the per-frame eviction checks (level precache, a
		// scene full of new textures) can still run VRAM dry.
		PVR_EvictUnusedTextures(true);
		allocation = pvr_mem_malloc(upload_bytes);
	}
	if (!allocation)
	{
		size_t available = pvr_mem_available();

		pvr_error("PVR: texture memory exhausted (need %lu bytes, %lu free)\n",
			(unsigned long)upload_bytes,
			(unsigned long)available);
		return;
	}

	converted = memalign(32, upload_bytes);
	if (!converted && mipmapped)
	{
		// Mip levels are written a byte at a time, which VRAM can't take.
		pvr_mem_free(allocation);
		mipmapped = false;
		goto retry_without_mipmaps;
	}
	texture->pvr_mipmapped = (UINT8)mipmapped;
	if (pvr_profile_enabled)
		pvr_upload_alloc_us += timer_us_gettime64() - upload_start;
	destination = converted ? converted : (UINT8 *)allocation;
	if (mipmapped)
		memset(converted, 0, upload_bytes);
	else if (converted && upload_bytes != bytes)
		memset(converted + bytes, 0, upload_bytes - bytes);
	destination += base_offset;

	if (texture->grInfo.format == GR_TEXFMT_P_8
		&& !(texture->flags & TF_CHROMAKEYED))
	{
		// Opaque textures (skies) share the chromakey bank, so swap the
		// chromakey index for its equivalent color, as chromakeyed textures
		// already had done while being composited.
		UINT8 *source = texture->grInfo.data;

		for (x = 0; x < pixels; x++)
			if (source[x] == HWR_PATCHES_CHROMAKEY_COLORINDEX)
				source[x] = HWR_CHROMAKEY_EQUIVALENTCOLORINDEX;
	}

	if (texture->grInfo.format == GR_TEXFMT_P_8 && !(texture->height & 1))
	{
		// Twiddle bit 0 is the y LSB, so texels (x, y) and (x, y+1) of an
		// even row are adjacent bytes: emit them as one 16-bit store. Locals
		// only, since byte stores would otherwise force the compiler to
		// reload texture fields and the source pointer on every texel.
		const UINT8 *source = texture->grInfo.data;
		const UINT32 width = texture->width;
		const UINT32 height = texture->height;
		const size_t *twiddle_x = pvr_twiddle_x;
		UINT16 *destination16 = (UINT16 *)(void *)destination;

		for (y = 0; y < height; y += 2)
		{
			const UINT8 *row0 = source + (size_t)y * width;
			const UINT8 *row1 = row0 + width;
			UINT16 *out = destination16 + ((pvr_twiddle_table[y & mask]
				+ (y / minimum) * block_size) >> 1);

			for (x = 0; x < width; x++)
				out[twiddle_x[x] >> 1] =
					(UINT16)(row0[x] | ((UINT16)row1[x] << 8));
		}
	}
	else if (texture->grInfo.format == GR_TEXFMT_P_8)
	{
		const UINT8 *source = texture->grInfo.data;
		for (y = 0; y < texture->height; y++)
		{
			size_t row = pvr_twiddle_table[y & mask]
				+ (y / minimum) * block_size;

			for (x = 0; x < texture->width; x++)
				destination[row + pvr_twiddle_x[x]] =
					source[(size_t)y * texture->width + x];
		}
	}
	else if (texture->grInfo.format == GR_TEXFMT_AP_88)
	{
		UINT16 *destination16 = (UINT16 *)(void *)destination;
		const UINT8 *source = texture->grInfo.data;
		for (y = 0; y < texture->height; y++)
		{
			size_t row = pvr_twiddle_table[y & mask]
				+ (y / minimum) * block_size;

			for (x = 0; x < texture->width; x++)
			{
				size_t source_index = ((size_t)y * texture->width + x) * 2;
				UINT8 index = source[source_index];
				UINT8 alpha = source[source_index + 1];

				destination16[row + pvr_twiddle_x[x]] =
					(UINT16)(((alpha >> 4) << 12)
					| ((pvr_palette[index].s.red >> 4) << 8)
					| ((pvr_palette[index].s.green >> 4) << 4)
					| (pvr_palette[index].s.blue >> 4));
			}
		}
	}
	else if (texture->grInfo.format == GR_TEXFMT_ALPHA_INTENSITY_88)
	{
		UINT16 *destination16 = (UINT16 *)(void *)destination;
		const UINT8 *source = texture->grInfo.data;
		for (y = 0; y < texture->height; y++)
		{
			size_t row = pvr_twiddle_table[y & mask]
				+ (y / minimum) * block_size;

			for (x = 0; x < texture->width; x++)
			{
				size_t source_index = ((size_t)y * texture->width + x) * 2;
				UINT8 intensity = source[source_index];
				UINT8 alpha = source[source_index + 1];

				destination16[row + pvr_twiddle_x[x]] =
					(UINT16)(((alpha >> 4) << 12)
					| ((intensity >> 4) << 8)
					| ((intensity >> 4) << 4)
					| (intensity >> 4));
			}
		}
	}
	else if (texture->grInfo.format == GR_RGBA)
	{
		UINT16 *destination16 = (UINT16 *)(void *)destination;
		const RGBA_t *source = texture->grInfo.data;
		for (y = 0; y < texture->height; y++)
		{
			size_t row = pvr_twiddle_table[y & mask]
				+ (y / minimum) * block_size;

			for (x = 0; x < texture->width; x++)
			{
				const RGBA_t *pixel = &source[(size_t)y * texture->width + x];

				destination16[row + pvr_twiddle_x[x]] =
					(UINT16)(((pixel->s.alpha >> 4) << 12)
					| ((pixel->s.red >> 4) << 8)
					| ((pixel->s.green >> 4) << 4)
					| (pixel->s.blue >> 4));
			}
		}
	}
	else
	{
		pvr_mem_free(allocation);
		if (converted)
			free(converted);
		pvr_error("PVR: unsupported texture format %ld\n",
			(long)texture->grInfo.format);
		return;
	}

	if (mipmapped && !PVR_BuildMipChain(texture, converted))
	{
		// Without scratch memory, fall back to a single level.
		free(converted);
		pvr_mem_free(allocation);
		mipmapped = false;
		goto retry_without_mipmaps;
	}

	uint64_t convert_end = pvr_profile_enabled ? timer_us_gettime64() : 0;
	if (pvr_profile_enabled)
	{
		pvr_upload_convert_us += convert_end - upload_start;
		if (convert_end - upload_start > 2000)
			I_OutputMsg("PVR slowupload: %ux%u fmt %ld %luus\n", texture->width, texture->height,
				(long)texture->grInfo.format, (unsigned long)(convert_end - upload_start));
	}
	if (converted)
	{
		// A plain SQ-based copy (pvr_txr_load) is a better fit than DMA
		// here: these are individual, usually small (a few KB) sprite/wall
		// texture uploads scattered throughout the frame on a cache miss,
		// not one large bulk transfer. The DMA path's per-call setup and
		// blocking-completion wait is fixed overhead that dominates at this
		// size -- profiling showed ~10ms+ per miss regardless of texture
		// size, consistent with DMA-channel wait/setup cost rather than
		// actual transfer time. pvr_txr_load() does a synchronous SQ copy
		// with none of that overhead.
		pvr_txr_load(converted, allocation, (uint32_t)upload_bytes);
		free(converted);
	}
	if (pvr_profile_enabled)
		pvr_upload_load_us += timer_us_gettime64() - convert_end;

	texture->downloaded = (UINT32)(uintptr_t)allocation;
	texture->nextmipmap = pvr_texture_head;
	pvr_texture_head = texture;
	if (pvr_profile_enabled)
	{
		pvr_profile_frame.texture_uploads++;
		pvr_profile_frame.texture_bytes += upload_bytes;
		pvr_profile_frame.texture_us += timer_us_gettime64() - upload_start;
	}
}

EXPORT void HWRAPI(DrawPolygon) (FSurfaceInfo *surface,
	FOutVector *vertices, FUINT count, FBITFIELD flags)
{
	FUINT clipped_count;
	FUINT i;
	uint64_t profile_start;
	UINT32 code_and = ~0u, code_or = 0;

	if (count < 3 || (flags & PF_MD2))
		return;

	if (count > PVR_MAX_POLY_VERTS)
	{
		// Flats can have far more vertices than the transform/clip buffers
		// hold (hw_main allows up to MAXPLANEVERTICES). They are convex
		// fans, so draw them as consecutive sub-fans around vertex 0.
		static FOutVector subfan[PVR_MAX_POLY_VERTS];
		static boolean warned = false;
		FUINT first;

		if (!warned)
		{
			I_OutputMsg("PVR: splitting %u-vertex polygon into sub-fans\n",
				(unsigned)count);
			warned = true;
		}
		for (first = 1; first + 1 < count; first += PVR_MAX_POLY_VERTS - 2)
		{
			FUINT n = count - first;

			if (n > PVR_MAX_POLY_VERTS - 1)
				n = PVR_MAX_POLY_VERTS - 1;
			subfan[0] = vertices[0];
			memcpy(&subfan[1], &vertices[first], n * sizeof (*subfan));
			DrawPolygon(surface, subfan, n + 1, flags);
		}
		return;
	}

	if (pvr_profile_enabled)
		pvr_profile_frame.polygons++;
	profile_start = pvr_profile_detailed ? timer_us_gettime64() : 0;
	for (i = 0; i < count; i++)
	{
		UINT32 code;

		pvr_transformed[i] = PVR_TransformVertex(&vertices[i]);
		code = PVR_Outcode(&pvr_transformed[i]);
		code_and &= code;
		code_or |= code;
	}

	if (pvr_profile_detailed)
		pvr_profile_frame.transform_us += timer_us_gettime64() - profile_start;
	// Entirely outside one frustum plane: nothing of it can be on screen.
	if (code_and & (PVR_OUT_SCREEN | PVR_OUT_NEAR))
		return;
	if (!(code_or & PVR_OUT_NEAR))
	{
		const pvr_clipvert_t *clipped;

		clipped_count = count;
		clipped = (code_or & PVR_OUT_GUARD)
			? PVR_ClipGuardBand(pvr_transformed, &clipped_count, code_or)
			: pvr_transformed;
		if (clipped_count >= 3)
			PVR_SubmitPolygon(clipped, clipped_count, surface, flags);
	}
	else
	{
		clipped_count = PVR_ClipNear(pvr_transformed, count, pvr_clipped);
		if (clipped_count >= 3)
		{
			const pvr_clipvert_t *clipped =
				PVR_ClipGuardBand(pvr_clipped, &clipped_count, PVR_OUT_GUARD);

			if (clipped_count >= 3)
				PVR_SubmitPolygon(clipped, clipped_count, surface, flags);
		}
	}
}

EXPORT void HWRAPI(Draw2DLine) (F2DCoord *v1, F2DCoord *v2, RGBA_t color)
{
	FOutVector line[4];
	FSurfaceInfo surface;
	float dx = v2->x - v1->x;
	float dy = v2->y - v1->y;
	float length = sqrtf(dx * dx + dy * dy);
	float ox;
	float oy;
	INT32 i;

	if (length == 0.0f)
		return;

	ox = -dy / length / PVR_SCREEN_WIDTH;
	oy = dx / length / PVR_SCREEN_HEIGHT;
	line[0].x = v1->x + ox; line[0].y = v1->y + oy;
	line[1].x = v2->x + ox; line[1].y = v2->y + oy;
	line[2].x = v2->x - ox; line[2].y = v2->y - oy;
	line[3].x = v1->x - ox; line[3].y = v1->y - oy;
	for (i = 0; i < 4; i++)
	{
		line[i].z = 1.0f;
		line[i].sow = line[i].tow = 0.0f;
	}
	surface.FlatColor = color;
	DrawPolygon(&surface, line, 4,
		PF_NoTexture | PF_Modulated | PF_NoDepthTest | PF_Translucent);
}

EXPORT void HWRAPI(SetBlend) (FBITFIELD flags)
{
	(void)flags;
}

EXPORT void HWRAPI(ClearBuffer) (FBOOLEAN color_mask, FBOOLEAN depth_mask,
	FRGBAFloat *color)
{
	(void)depth_mask;
	if (color_mask && color)
	{
		pvr_clear_r = color->red;
		pvr_clear_g = color->green;
		pvr_clear_b = color->blue;
	}
}

EXPORT void HWRAPI(ReadRect) (INT32 x, INT32 y, INT32 width, INT32 height,
	INT32 dst_stride, UINT16 *dst_data)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)dst_stride;
	(void)dst_data;
}

EXPORT void HWRAPI(GClipRect) (INT32 minx, INT32 miny, INT32 maxx,
	INT32 maxy, float nearclip)
{
	pvr_near_clip = max(0.01f, nearclip);
	pvr_clip_rect[0] = minx;
	pvr_clip_rect[1] = miny;
	pvr_clip_rect[2] = maxx;
	pvr_clip_rect[3] = maxy;
	pvr_clip_rect_set = true;
	PVR_SetViewFromClipRect();
}

EXPORT void HWRAPI(SetSpecialState) (hwdspecialstate_t state, INT32 value)
{
	switch (state)
	{
		case HWD_SET_FOV:
			pvr_fov = (float)value;
			PVR_UpdateProjection();
			break;
		case HWD_SET_TEXTUREFILTERMODE:
			pvr_bilinear = value != HWD_SET_TEXTUREFILTER_POINTSAMPLED;
			break;
		case HWD_SET_REFRESHRATE:
			if (pvr_initialized && vid_check_cable() != CT_VGA
				&& PVR_VideoModeIsPAL() != (value == 50))
			{
				// Only the scan timing changes; the framebuffer size and
				// the PVR's render targets stay the same.
				if (!pvr_scene_open)
					PVR_WaitSubmittedScenes();
				PVR_SetVideoMode(value);
			}
			break;
		case HWD_SET_RESOLUTION:
			// Applied after the current frame, see PVR_FinishUpdate().
			pvr_pending_high_res = value >= 480;
			break;
		case HWD_SET_SCREENSIZE:
			pvr_screen_size = (float)min(100, max(50, value)) / 100.0f;
			PVR_SetViewFromClipRect();
			break;
		case HWD_SET_HALFRATE:
			pvr_half_rate = value != 0;
			pvr_last_submit_vblank = pvr_vblank_count - 2;
			break;
		case HWD_SET_MIPMAPS:
			if (pvr_mipmaps_enabled != (value != 0))
			{
				pvr_mipmaps_enabled = value != 0;
				PVR_EvictMipmappableTextures();
			}
			break;
		case HWD_SET_RENDERDIST:
		{
			// Rebuilds the PVR hardware fog table so distant geometry fades
			// to the background color before hw_renderdist's hard BSP
			// cutoff, masking it instead of showing a pop/hole. The table
			// write is fairly heavy (128 hardware register writes), so this
			// only runs when the distance actually changes, not every frame.
			boolean was_enabled = pvr_fog_enabled;

			// Sent once per rendered 3D view, so it also marks this frame.
			pvr_frame_fogged = value > 0;
			if (value == pvr_last_renderdist)
				break;
			pvr_last_renderdist = value;
			pvr_fog_enabled = value > 0;
			if (pvr_fog_enabled)
			{
				pvr_fog_table_color(1.0f, pvr_fog_r, pvr_fog_g, pvr_fog_b);
				PVR_LoadLinearFogTable((float)value * 0.5f, (float)value);
			}
			if (pvr_fog_enabled != was_enabled)
			{
				// fog_type is baked into cached headers but isn't part of
				// their hash key, so flip'ing it stale invalidates them.
				FUINT i;
				for (i = 0; i < PVR_HEADER_CACHE_SIZE; i++)
					pvr_header_cache[i].valid = false;
			}
			break;
		}
		case HWD_SET_RENDERDIST_FOGCOLOR:
		{
			// Packed 0xRRGGBB, same format as HWD_SET_FOG_COLOR.
			pvr_fog_r = ((value >> 16) & 0xFF) / 255.0f;
			pvr_fog_g = ((value >> 8) & 0xFF) / 255.0f;
			pvr_fog_b = (value & 0xFF) / 255.0f;
			// Only the color register needs updating (cheap); the fade
			// table itself doesn't depend on the color.
			if (pvr_fog_enabled)
				pvr_fog_table_color(1.0f, pvr_fog_r, pvr_fog_g, pvr_fog_b);
			break;
		}
		default:
			break;
	}
}

EXPORT void HWRAPI(SetTransform) (FTransform *transform)
{
	if (transform)
	{
		float yaw = (transform->angley + 270.0f) * (float)M_PI / 180.0f;
		float pitch = transform->anglex * (float)M_PI / 180.0f;
		float sy = sinf(yaw);
		float cy = cosf(yaw);
		float sp = sinf(pitch);
		float cp = cosf(pitch);

		pvr_transform = *transform;
		float m00 = transform->scalex * cy;
		float m02 = transform->scalex * sy;
		float m10 = transform->scaley * sp * sy;
		float m11 = transform->scaley * cp;
		float m12 = -transform->scaley * sp * cy;
		float m20 = transform->scalez * cp * sy;
		float m21 = -transform->scalez * sp;
		float m22 = -transform->scalez * cp * cy;

		pvr_matrix[0][0] = m00;
		pvr_matrix[0][1] = m10;
		pvr_matrix[0][2] = m20;
		pvr_matrix[0][3] = 0.0f;
		pvr_matrix[1][0] = 0.0f;
		pvr_matrix[1][1] = m11;
		pvr_matrix[1][2] = m21;
		pvr_matrix[1][3] = 0.0f;
		pvr_matrix[2][0] = m02;
		pvr_matrix[2][1] = m12;
		pvr_matrix[2][2] = m22;
		pvr_matrix[2][3] = 0.0f;
		pvr_matrix[3][0] = -m00 * transform->x - m02 * transform->y;
		pvr_matrix[3][1] = -m10 * transform->x - m11 * transform->z
			- m12 * transform->y;
		pvr_matrix[3][2] = -m20 * transform->x - m21 * transform->z
			- m22 * transform->y;
		pvr_matrix[3][3] = 1.0f;
		mat_load(&pvr_matrix);
		pvr_have_transform = true;
	}
	else
		pvr_have_transform = false;
	PVR_UpdateProjection();
}

EXPORT void HWRAPI(DrawMD2) (INT32 *commands, md2_frame_t *frame,
	FTransform *position, float scale)
{
	(void)commands;
	(void)frame;
	(void)position;
	(void)scale;
}

EXPORT void HWRAPI(DrawMD2i) (INT32 *commands, md2_frame_t *frame,
	UINT32 duration, UINT32 tics, md2_frame_t *nextframe,
	FTransform *position, float scale, UINT8 flipped, UINT8 *color)
{
	(void)commands;
	(void)frame;
	(void)duration;
	(void)tics;
	(void)nextframe;
	(void)position;
	(void)scale;
	(void)flipped;
	(void)color;
}

EXPORT INT32 HWRAPI(GetTextureUsed) (void)
{
	FTextureInfo *texture;
	INT32 total = 0;

	for (texture = pvr_texture_head; texture; texture = texture->nextmipmap)
		total += texture->width * texture->height * texture->pvr_bpp
			+ (texture->pvr_mipmapped ? texture->width * texture->height / 3 : 0);
	return total;
}

EXPORT INT32 HWRAPI(GetRenderVersion) (void)
{
	return VERSION;
}

#ifdef SHUFFLE
EXPORT void HWRAPI(PostImgRedraw) (float points[SCREENVERTS][SCREENVERTS][2])
{
	(void)points;
}

EXPORT void HWRAPI(StartScreenWipe) (void) {}
EXPORT void HWRAPI(EndScreenWipe) (void) {}
EXPORT void HWRAPI(DoScreenWipe) (float alpha) { (void)alpha; }
EXPORT void HWRAPI(DrawIntermissionBG) (void) {}
EXPORT void HWRAPI(MakeScreenTexture) (void) {}
#endif
