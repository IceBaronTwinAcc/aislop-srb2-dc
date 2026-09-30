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
//-----------------------------------------------------------------------------
/// \file
/// \brief convert SRB2 map

#include "../doomdef.h"
#include "../doomstat.h"
#ifdef HWRENDER
#include "hw_glob.h"
#include "../r_local.h"
#include "../z_zone.h"
#include "../console.h"
#include "../v_video.h"
#include "../m_menu.h"
#include "../i_system.h"
#include "../m_argv.h"
#include "../i_video.h"
#include "../w_wad.h"

// --------------------------------------------------------------------------
// This is global data for planes rendering
// --------------------------------------------------------------------------

extrasubsector_t *extrasubsectors = NULL;

// newsubsectors are subsectors without segs, added for the plane polygons
#define NEWSUBSECTORS 50
static size_t totsubsectors;
size_t addsubsector;

typedef struct
{
	float x, y;
	float dx, dy;
} fdivline_t;

// ==========================================================================
//                                    FLOOR & CEILING CONVEX POLYS GENERATION
// ==========================================================================

//debug counters
static INT32 nobackpoly = 0;
static INT32 skipcut = 0;
static INT32 totalsubsecpolys = 0;

// --------------------------------------------------------------------------
// Polygon fast alloc / free
// --------------------------------------------------------------------------
//hurdler: quick fix for those who wants to play with larger wad

#define ZPLANALLOC
#ifndef ZPLANALLOC
//#define POLYPOOLSIZE 1024000 // may be much over what is needed
/// \todo check out how much is used
static size_t POLYPOOLSIZE = 1024000;

static UINT8 *gr_polypool = NULL;
static UINT8 *gr_ppcurrent;
static size_t gr_ppfree;
#else
// Plane polygons are bump-allocated from PU_HWRPLANE chunks instead of one
// zone block each: big maps build tens of thousands of tiny polygons, and the
// per-block zone/malloc overhead used to rival the polygon data itself.
// Polygons released while splitting are kept on per-size free lists for reuse.
// The chunks are released with the level's other PU_HWRPLANE memory.
#define POLYCHUNKSIZE (16*1024)
#define POLYFREELISTS 32
static UINT8 *gr_ppchunk;
static size_t gr_ppchunkfree;
static poly_t *gr_polyfree[POLYFREELISTS];

static void *HWR_PlaneAlloc(size_t size)
{
	void *p;

	size = (size + 3) & ~(size_t)3;
	if (size > gr_ppchunkfree)
	{
		if (size > POLYCHUNKSIZE/4)
			return Z_Malloc(size, PU_HWRPLANE, NULL);
		gr_ppchunk = Z_Malloc(POLYCHUNKSIZE, PU_HWRPLANE, NULL);
		gr_ppchunkfree = POLYCHUNKSIZE;
	}
	p = gr_ppchunk;
	gr_ppchunk += size;
	gr_ppchunkfree -= size;
	return p;
}
#endif

// only between levels, clear poly pool
static void HWR_ClearPolys(void)
{
#ifndef ZPLANALLOC
	gr_ppcurrent = gr_polypool;
	gr_ppfree = POLYPOOLSIZE;
#else
	// the previous level's chunks were freed with the PU_HWRPLANE tag
	gr_ppchunk = NULL;
	gr_ppchunkfree = 0;
	memset(gr_polyfree, 0, sizeof (gr_polyfree));
#endif
}

// allocate  pool for fast alloc of polys
void HWR_InitPolyPool(void)
{
#ifndef ZPLANALLOC
	INT32 pnum;

	//hurdler: quick fix for those who wants to play with larger wad
	if ((pnum = M_CheckParm("-polypoolsize")))
		POLYPOOLSIZE = atoi(myargv[pnum+1])*1024; // (in kb)

	CONS_Printf("HWR_InitPolyPool(): allocating %d bytes\n", POLYPOOLSIZE);
	gr_polypool = malloc(POLYPOOLSIZE);
	if (!gr_polypool)
		I_Error("HWR_InitPolyPool(): couldn't malloc polypool\n");
	HWR_ClearPolys();
#endif
}

void HWR_FreePolyPool(void)
{
#ifndef ZPLANALLOC
	if (gr_polypool)
		free(gr_polypool);
	gr_polypool = NULL;
#endif
}

static poly_t *HWR_AllocPoly(INT32 numpts)
{
	poly_t *p;
	size_t size = sizeof (poly_t) + sizeof (polyvertex_t) * numpts;
#ifdef ZPLANALLOC
	if (numpts > 0 && numpts < POLYFREELISTS && gr_polyfree[numpts])
	{
		p = gr_polyfree[numpts];
		memcpy(&gr_polyfree[numpts], p->pts, sizeof (poly_t *));
	}
	else
		p = HWR_PlaneAlloc(size);
#else
#ifdef PARANOIA
	if (!gr_polypool)
		I_Error("Used gr_polypool without init!\n");
	if (!gr_ppcurrent)
		I_Error("gr_ppcurrent == NULL!\n");
#endif

	if (gr_ppfree < size)
		I_Error("HWR_AllocPoly(): no more memory %u bytes left, %u bytes needed\n\n%s\n",
		        gr_ppfree, size, "You can try the param -polypoolsize 2048 (or higher if needed)");

	p = (poly_t *)gr_ppcurrent;
	gr_ppcurrent += size;
	gr_ppfree -= size;
#endif
	p->numpts = numpts;
	return p;
}

static polyvertex_t *HWR_AllocVertex(void)
{
	polyvertex_t *p;
	size_t size = sizeof (polyvertex_t);
#ifdef ZPLANALLOC
	p = HWR_PlaneAlloc(size);
#else
	if (gr_ppfree < size)
		I_Error("HWR_AllocVertex(): no more memory %u bytes left, %u bytes needed\n\n%s\n",
		        gr_ppfree, size, "You can try the param -polypoolsize 2048 (or higher if needed)");

	p = (polyvertex_t *)gr_ppcurrent;
	gr_ppcurrent += size;
	gr_ppfree -= size;
#endif
	return p;
}

/// \todo polygons should be freed in reverse order for efficiency,
/// for now don't free because it doesn't free in reverse order
static void HWR_FreePoly(poly_t *poly)
{
#ifdef ZPLANALLOC
	// keep it for reuse by the next polygon with the same point count
	if (poly->numpts > 0 && poly->numpts < POLYFREELISTS)
	{
		memcpy(poly->pts, &gr_polyfree[poly->numpts], sizeof (poly_t *));
		gr_polyfree[poly->numpts] = poly;
	}
#else
	const size_t size = sizeof (poly_t) + sizeof (polyvertex_t) * poly->numpts;
	memset(poly, 0x00, size);
	//mempoly -= polysize;
#endif
}


// Distance tolerance (in map units) under which a polygon vertex counts as
// lying on a splitting line. The Dreamcast build uses -m4-single-only, so
// "double" is only single precision; the old intersection-based splitter
// compared intercepts for exact equality and could collapse a polygon to a
// single point, which then also shrank the node's bbox to that point and
// culled the subtree's walls and flats.
#define POLY_SPLIT_EPSILON 0.01f

static float *polydist = NULL;
static INT32 polydistsize = 0;

// Signed distance of each poly vertex from the line through (x, y) along
// (dx, dy). Negative is the right (front) side, matching R_PointOnSide.
static boolean PolyLineDistances(const poly_t *poly, float x, float y,
	float dx, float dy)
{
	float len = sqrtf(dx*dx + dy*dy);
	INT32 i;

	if (len <= 0.0f)
		return false;
	dx /= len;
	dy /= len;
	if (poly->numpts > polydistsize)
	{
		polydistsize = poly->numpts;
		polydist = realloc(polydist, polydistsize * sizeof (*polydist));
		if (!polydist)
			I_Error("PolyLineDistances: out of memory\n");
	}
	for (i = 0; i < poly->numpts; i++)
		polydist[i] = dx * (poly->pts[i].y - y) - dy * (poly->pts[i].x - x);
	return true;
}

// Clips a convex poly (whose distances are in polydist) to one side of the
// line: side < 0 keeps the front (right) half, side > 0 the back half.
// Vertices within POLY_SPLIT_EPSILON of the line are kept on both sides.
static poly_t *ClipPolyToSide(const poly_t *poly, INT32 side)
{
	INT32 i, j, n = 0;
	poly_t *out;
	polyvertex_t *pv;

	for (i = 0; i < poly->numpts; i++)
	{
		float di = polydist[i] * side, dj;

		j = (i + 1 == poly->numpts) ? 0 : i + 1;
		dj = polydist[j] * side;
		if (di >= -POLY_SPLIT_EPSILON)
			n++;
		if ((di > POLY_SPLIT_EPSILON && dj < -POLY_SPLIT_EPSILON)
			|| (di < -POLY_SPLIT_EPSILON && dj > POLY_SPLIT_EPSILON))
			n++;
	}
	if (n < 3)
		return NULL;

	out = HWR_AllocPoly(n);
	pv = out->pts;
	for (i = 0; i < poly->numpts; i++)
	{
		float di = polydist[i] * side, dj;

		j = (i + 1 == poly->numpts) ? 0 : i + 1;
		dj = polydist[j] * side;
		if (di >= -POLY_SPLIT_EPSILON)
			*pv++ = poly->pts[i];
		if ((di > POLY_SPLIT_EPSILON && dj < -POLY_SPLIT_EPSILON)
			|| (di < -POLY_SPLIT_EPSILON && dj > POLY_SPLIT_EPSILON))
		{
			float t = di / (di - dj);

			pv->x = poly->pts[i].x + (poly->pts[j].x - poly->pts[i].x) * t;
			pv->y = poly->pts[i].y + (poly->pts[j].y - poly->pts[i].y) * t;
			pv->z = poly->pts[i].z + (poly->pts[j].z - poly->pts[i].z) * t;
			pv++;
		}
	}
	return out;
}

#if 0
//Hurdler: it's not used anymore
static boolean NearVertice (polyvertex_t *p1, polyvertex_t *p2)
{
#if 1
	float diff;
	diff = p2->x - p1->x;
	if (diff < -1.5f || diff > 1.5f)
		return false;
	diff = p2->y - p1->y;
	if (diff < -1.5f || diff > 1.5f)
		return false;
#else
	if (p1->x != p2->x)
		return false;
	if (p1->y != p2->y)
		return false;
#endif
	// p1 and p2 are considered the same vertex
	return true;
}
#endif

// if two vertice coords have a x and/or y difference
// of less or equal than 1 FRACUNIT, they are considered the same
// point. Note: hardcoded value, 1.0f could be anything else.
static boolean SameVertice (polyvertex_t *p1, polyvertex_t *p2)
{
#if 0
	float diff;
	diff = p2->x - p1->x;
	if (diff < -1.5f || diff > 1.5f)
		return false;
	diff = p2->y - p1->y;
	if (diff < -1.5f || diff > 1.5f)
		return false;
#else
	if (p1->x != p2->x)
		return false;
	if (p1->y != p2->y)
		return false;
#endif
	// p1 and p2 are considered the same vertex
	return true;
}


// split a _CONVEX_ polygon in two convex polygons
// outputs:
//   frontpoly : polygon on right side of bsp line
//   backpoly  : polygon on left side
//
static void SplitPoly (fdivline_t *bsp,         //splitting parametric line
                       poly_t *poly,            //the convex poly we split
                       poly_t **frontpoly,      //return one poly here
                       poly_t **backpoly)       //return the other here
{
	INT32 i;
	boolean hasfront = false, hasback = false;

	if (!PolyLineDistances(poly, bsp->x, bsp->y, bsp->dx, bsp->dy))
	{
		*frontpoly = poly;
		*backpoly = NULL;
		return;
	}
	for (i = 0; i < poly->numpts; i++)
	{
		if (polydist[i] < -POLY_SPLIT_EPSILON)
			hasfront = true;
		else if (polydist[i] > POLY_SPLIT_EPSILON)
			hasback = true;
	}

	// no split: the poly lies entirely on one side (or on the line, which
	// happens with 'broken' BSPs such as the deep water trick)
	if (!hasback)
	{
		*frontpoly = poly;
		*backpoly = NULL;
		return;
	}
	if (!hasfront)
	{
		*frontpoly = NULL;
		*backpoly = poly;
		return;
	}

	*frontpoly = ClipPolyToSide(poly, -1);
	*backpoly = ClipPolyToSide(poly, 1);
	HWR_FreePoly(poly);
}


// use each seg of the poly as a partition line, keep only the
// part of the convex poly to the front of the seg (that is,
// the part inside the sector), the part behind the seg, is
// the void space and is cut out
//
static poly_t *CutOutSubsecPoly(seg_t *lseg, INT32 count, poly_t *poly)
{
	// for each seg of the subsector
	for (; count--; lseg++)
	{
		line_t *line = lseg->linedef;
		float x1 = FIXED_TO_FLOAT(lseg->side ? line->v2->x : line->v1->x);
		float y1 = FIXED_TO_FLOAT(lseg->side ? line->v2->y : line->v1->y);
		float x2 = FIXED_TO_FLOAT(lseg->side ? line->v1->x : line->v2->x);
		float y2 = FIXED_TO_FLOAT(lseg->side ? line->v1->y : line->v2->y);
		boolean hasback = false;
		poly_t *front;
		INT32 i;

		if (!PolyLineDistances(poly, x1, y1, x2 - x1, y2 - y1))
			continue;
		for (i = 0; i < poly->numpts; i++)
			if (polydist[i] > POLY_SPLIT_EPSILON)
				hasback = true;
		if (!hasback)
			continue;

		// keep the part in front of the seg (inside the sector); if the
		// cut would leave nothing, the seg is inconsistent with the BSP,
		// so keep the poly as it is
		front = ClipPolyToSide(poly, -1);
		if (!front)
		{
			skipcut++;
			continue;
		}
		HWR_FreePoly(poly);
		poly = front;
	}
	return poly;
}

// At this point, the poly should be convex and the exact
// layout of the subsector, it is not always the case,
// so continue to cut off the poly into smaller parts with
// each seg of the subsector.
//
static inline void HWR_SubsecPoly(INT32 num, poly_t *poly)
{
	INT16 count;
	subsector_t *sub;
	seg_t *lseg;

	sscount++;

	sub = &subsectors[num];
	count = sub->numlines;
	lseg = &segs[sub->firstline];

	if (poly)
	{
		poly = CutOutSubsecPoly (lseg,count,poly);
		totalsubsecpolys++;
		//extra data for this subsector
		extrasubsectors[num].planepoly = poly;
	}
}

// the bsp divline have not enouth presition
// search for the segs source of this divline
static inline void SearchDivline(node_t *bsp, fdivline_t *divline)
{
#if 0 // MAR - If you don't use the same partition line that the BSP uses, the front/back polys won't match the subsectors in the BSP!
#endif
	divline->x = FIXED_TO_FLOAT(bsp->x);
	divline->y = FIXED_TO_FLOAT(bsp->y);
	divline->dx = FIXED_TO_FLOAT(bsp->dx);
	divline->dy = FIXED_TO_FLOAT(bsp->dy);
}

//Hurdler: implement a loading status
static size_t ls_count = 0;
static UINT8 ls_percent = 0;
static tic_t ls_lastdraw = 0;

// poly : the convex polygon that encloses all child subsectors
static void WalkBSPNode(INT32 bspnum, poly_t *poly, UINT16 *leafnode, fixed_t *bbox)
{
	node_t *bsp;
	poly_t *backpoly, *frontpoly;
	fdivline_t fdivline;
	polyvertex_t *pt;
	INT32 i;

	// Found a subsector?
	if (bspnum & NF_SUBSECTOR)
	{
		if (bspnum == -1)
		{
			// BP: i think this code is useless and wrong because
			// - bspnum==-1 happens only when numsubsectors == 0
			// - it can't happens in bsp recursive call since bspnum is a INT32 and children is UINT16
			// - the BSP is complet !! (there just can have subsector without segs) (i am not sure of this point)

			// do we have a valid polygon ?
			if (poly && poly->numpts > 2)
			{
				CONS_Printf("Adding a new subsector\n");
				if (addsubsector == numsubsectors + NEWSUBSECTORS)
					I_Error("WalkBSPNode: not enough addsubsectors\n");
				else if (addsubsector > 0x7fff)
					I_Error("WalkBSPNode: addsubsector > 0x7fff\n");
				*leafnode = (UINT16)((UINT16)addsubsector | NF_SUBSECTOR);
				extrasubsectors[addsubsector].planepoly = poly;
				addsubsector++;
			}

			//add subsectors without segs here?
			//HWR_SubsecPoly(0, NULL);
		}
		else
		{
			HWR_SubsecPoly(bspnum&(~NF_SUBSECTOR), poly);
			//Hurdler: implement a loading status

			// A full-screen redraw and page flip per 2% step used to rival
			// the polygon work itself; refresh a few times a second instead.
			if (ls_count-- <= 0)
			{
				ls_count = numsubsectors/50;
				++ls_percent;
				if (ls_percent == 1 || I_GetTime() - ls_lastdraw >= TICRATE/4)
				{
					char s[16];
					int x, y;

					ls_lastdraw = I_GetTime();
					I_OsPolling();
					CON_Drawer();
					sprintf(s, "%d%%", ls_percent<<1);
					x = BASEVIDWIDTH/2;
					y = BASEVIDHEIGHT/2;
					V_DrawPatchFill(W_CachePatchName("SRB2BACK",PU_CACHE));
					M_DrawTextBox(x-58, y-8, 13, 1);
					V_DrawString(x-50, y, V_YELLOWMAP, "Loading...");
					V_DrawString(x+50-V_StringWidth(s), y, V_YELLOWMAP, s);

					I_UpdateNoVsync();
				}
			}
		}
		// Grow (never shrink) the nodebuilder's bbox to cover the plane
		// polygon. The bbox also drives BSP visibility culling, so a
		// degenerate polygon must not make the subsector's walls vanish.
		poly = extrasubsectors[bspnum&~NF_SUBSECTOR].planepoly;
		if (poly)
			for (i = 0, pt = poly->pts; i < poly->numpts; i++,pt++)
				M_AddToBox(bbox, FLOAT_TO_FIXED(pt->x), FLOAT_TO_FIXED(pt->y));

		return;
	}

	bsp = &nodes[bspnum];
	SearchDivline(bsp, &fdivline);
	if (poly)
		SplitPoly(&fdivline, poly, &frontpoly, &backpoly);
	else
		frontpoly = backpoly = NULL;
	poly = NULL;

	//debug
	if (!backpoly)
		nobackpoly++;

	// Recursively divide front space. The front poly can only be missing
	// with a broken BSP; still walk the subtree so its bboxes are merged.
	WalkBSPNode(bsp->children[0], frontpoly, &bsp->children[0],bsp->bbox[0]);

	// copy child bbox
	M_Memcpy(bbox, bsp->bbox[0], 4*sizeof (fixed_t));

	// Recursively divide back space.
	// Correct back bbox to include floor/ceiling convex polygon
	WalkBSPNode(bsp->children[1], backpoly, &bsp->children[1],
		bsp->bbox[1]);

	// enlarge bbox with seconde child
	M_AddToBox(bbox, bsp->bbox[1][BOXLEFT  ],
		bsp->bbox[1][BOXTOP   ]);
	M_AddToBox(bbox, bsp->bbox[1][BOXRIGHT ],
		bsp->bbox[1][BOXBOTTOM]);
}

// FIXME: use Z_Malloc() STATIC ?
void HWR_FreeExtraSubsectors(void)
{
	if (extrasubsectors)
		free(extrasubsectors);
	extrasubsectors = NULL;
}

#define MAXDIST 1.5f
// BP: can't move vertex: DON'T change polygon geometry! (convex)
//#define MOVEVERTEX
static boolean PointInSeg(polyvertex_t *a,polyvertex_t *v1,polyvertex_t *v2)
{
	register float ax,ay,bx,by,cx,cy,d,norm;
	register polyvertex_t *p;

	// check bbox of the seg first
	if (v1->x > v2->x)
	{
		p = v1;
		v1 = v2;
		v2 = p;
	}

	if (a->x < v1->x-MAXDIST || a->x > v2->x+MAXDIST)
		return false;

	if (v1->y > v2->y)
	{
		p = v1;
		v1 = v2;
		v2 = p;
	}
	if (a->y < v1->y-MAXDIST || a->y > v2->y+MAXDIST)
		return false;

	// v1 = origine
	ax= v2->x-v1->x;
	ay= v2->y-v1->y;
	norm = (float)hypot(ax, ay);
	ax /= norm;
	ay /= norm;
	bx = a->x-v1->x;
	by = a->y-v1->y;
	//d = a.b
	d =ax*bx+ay*by;
	// bound of the seg
	if (d < 0 || d > norm)
		return false;
	//c = d.1a-b
	cx = ax*d-bx;
	cy = ay*d-by;
#ifdef MOVEVERTEX
	if (cx*cx+cy*cy <= MAXDIST*MAXDIST)
	{
		// ajust a little the point position
		a->x = ax*d+v1->x;
		a->y = ay*d+v1->y;
		// anyway the correction is not enouth
		return true;
	}
	return false;
#else
	return cx*cx+cy*cy <= MAXDIST*MAXDIST;
#endif
}

static INT32 numsplitpoly;

static void SearchSegInBSP(INT32 bspnum,polyvertex_t *p,poly_t *poly)
{
	poly_t  *q;
	INT32     j,k;

	if (bspnum & NF_SUBSECTOR)
	{
		if (bspnum!=-1)
		{
			bspnum&=~NF_SUBSECTOR;
			q = extrasubsectors[bspnum].planepoly;
			if (poly == q || !q)
				return;
			for (j = 0; j < q->numpts; j++)
			{
				k = j+1;
				if (k == q->numpts) k = 0;
				if (!SameVertice(p, &q->pts[j])
					&& !SameVertice(p, &q->pts[k])
					&& PointInSeg(p, &q->pts[j],
						&q->pts[k]))
				{
					poly_t *newpoly = HWR_AllocPoly(q->numpts+1);
					INT32 n;

					for (n = 0; n <= j; n++)
						newpoly->pts[n] = q->pts[n];
					newpoly->pts[k] = *p;
					for (n = k+1; n < newpoly->numpts; n++)
						newpoly->pts[n] = q->pts[n-1];
					numsplitpoly++;
					extrasubsectors[bspnum].planepoly =
						newpoly;
					HWR_FreePoly(q);
					return;
				}
			}
		}
		return;
	}

	if ((FIXED_TO_FLOAT(nodes[bspnum].bbox[0][BOXBOTTOM])-MAXDIST <= p->y) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[0][BOXTOP   ])+MAXDIST >= p->y) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[0][BOXLEFT  ])-MAXDIST <= p->x) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[0][BOXRIGHT ])+MAXDIST >= p->x))
		SearchSegInBSP(nodes[bspnum].children[0],p,poly);

	if ((FIXED_TO_FLOAT(nodes[bspnum].bbox[1][BOXBOTTOM])-MAXDIST <= p->y) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[1][BOXTOP   ])+MAXDIST >= p->y) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[1][BOXLEFT  ])-MAXDIST <= p->x) &&
	    (FIXED_TO_FLOAT(nodes[bspnum].bbox[1][BOXRIGHT ])+MAXDIST >= p->x))
		SearchSegInBSP(nodes[bspnum].children[1],p,poly);
}

// search for T-intersection problem
// BP : It can be mush more faster doing this at the same time of the splitpoly
// but we must use a different structure : polygone pointing on segs
// segs pointing on polygone and on vertex (too mush complicated, well not
// realy but i am soo lasy), the methode discibed is also better for segs presition
static INT32 SolveTProblem(void)
{
	poly_t *p;
	INT32 i;
	size_t l;

	if (cv_grsolvetjoin.value == 0)
		return 0;

	if (cv_debug)
		CONS_Printf("Solving T-joins. This may take a while. Please wait...\n");
	CON_Drawer(); //let the user know what we are doing
	I_FinishUpdate(); // page flip or blit buffer

	numsplitpoly = 0;

	for (l = 0; l < addsubsector; l++)
	{
		p = extrasubsectors[l].planepoly;
		if (p)
			for (i = 0; i < p->numpts; i++)
				SearchSegInBSP((INT32)numnodes-1, &p->pts[i], p);
	}
	//CONS_Printf("numsplitpoly %d\n", numsplitpoly);
	return numsplitpoly;
}

#define NEARDIST (0.75f)
#define MYMAX    (10000000000000.0f)

/* Adjust true segs (from the segs lump) to be exactely the same as
 * plane polygone segs
 * This also convert fixed_t point of segs in float (in moste case
 * it share the same vertice
 */
static void AdjustSegs(void)
{
	size_t i, count;
	INT32 j;
	seg_t *lseg;
	poly_t *p;
	INT32 v1found = 0, v2found = 0;
	float nearv1, nearv2;

	for (i = 0; i < numsubsectors; i++)
	{
		count = subsectors[i].numlines;
		lseg = &segs[subsectors[i].firstline];
		p = extrasubsectors[i].planepoly;
		if (!p)
			continue;
		for (; count--; lseg++)
		{
			float distv1,distv2,tmp;
			nearv1 = nearv2 = MYMAX;

#ifdef POLYOBJECTS
			// Don't touch polyobject segs. We'll compensate
			// for this when we go about drawing them. -Jazz
			if (lseg->polyseg)
				continue;
#endif

			for (j = 0; j < p->numpts; j++)
			{
				distv1 = p->pts[j].x - FIXED_TO_FLOAT(lseg->v1->x);
				tmp    = p->pts[j].y - FIXED_TO_FLOAT(lseg->v1->y);
				distv1 = distv1*distv1+tmp*tmp;
				if (distv1 <= nearv1)
				{
					v1found = j;
					nearv1 = distv1;
				}
				// the same with v2
				distv2 = p->pts[j].x - FIXED_TO_FLOAT(lseg->v2->x);
				tmp    = p->pts[j].y - FIXED_TO_FLOAT(lseg->v2->y);
				distv2 = distv2*distv2+tmp*tmp;
				if (distv2 <= nearv2)
				{
					v2found = j;
					nearv2 = distv2;
				}
			}
			if (nearv1 <= NEARDIST*NEARDIST)
				// share vertice with segs
				lseg->v1 = (vertex_t *)&(p->pts[v1found]);
			else
			{
				// BP: here we can do better, using PointInSeg and compute
				// the right point position also split a polygone side to
				// solve a T-intersection, but too mush work

				// convert fixed vertex to float vertex
				polyvertex_t *pv = HWR_AllocVertex();
				pv->x = FIXED_TO_FLOAT(lseg->v1->x);
				pv->y = FIXED_TO_FLOAT(lseg->v1->y);
				lseg->v1 = (vertex_t *)pv;
			}
			if (nearv2 <= NEARDIST*NEARDIST)
				lseg->v2 = (vertex_t *)&(p->pts[v2found]);
			else
			{
				polyvertex_t *pv = HWR_AllocVertex();
				pv->x = FIXED_TO_FLOAT(lseg->v2->x);
				pv->y = FIXED_TO_FLOAT(lseg->v2->y);
				lseg->v2 = (vertex_t *)pv;
			}

			// recompute length
			{
				float x,y;
				x = ((polyvertex_t *)lseg->v2)->x - ((polyvertex_t *)lseg->v1)->x
					+ FIXED_TO_FLOAT(FRACUNIT/2);
				y = ((polyvertex_t *)lseg->v2)->y - ((polyvertex_t *)lseg->v1)->y
					+ FIXED_TO_FLOAT(FRACUNIT/2);
				lseg->flength = sqrtf(x*x + y*y);
				// BP: debug see this kind of segs
				//if (nearv2 > NEARDIST*NEARDIST || nearv1 > NEARDIST*NEARDIST)
				//    lseg->length = 1;
			}
		}
	}
}


// call this routine after the BSP of a Doom wad file is loaded,
// and it will generate all the convex polys for the hardware renderer
void HWR_CreatePlanePolygons(INT32 bspnum)
{
	poly_t *rootp;
	polyvertex_t *rootpv;
	size_t i;
	fixed_t rootbbox[4];

	if (cv_debug)
		CONS_Printf("Creating polygons, please wait...\n");
	ls_count = ls_percent = 0; // reset the loading status
	CON_Drawer(); //let the user know what we are doing
	I_FinishUpdate(); // page flip or blit buffer

	HWR_ClearPolys();

	// find min/max boundaries of map
	//CONS_Printf("Looking for boundaries of map...\n");
	M_ClearBox(rootbbox);
	for (i = 0;i < numvertexes; i++)
		M_AddToBox(rootbbox, vertexes[i].x, vertexes[i].y);

	//CONS_Printf("Generating subsector polygons... %d subsectors\n", numsubsectors);

	HWR_FreeExtraSubsectors();
	// allocate extra data for each subsector present in map
	totsubsectors = numsubsectors + NEWSUBSECTORS;
	extrasubsectors = calloc(totsubsectors, sizeof (*extrasubsectors));
	if (extrasubsectors == NULL)
		I_Error("couldn't malloc extrasubsectors totsubsectors %"PRIdS"\n", totsubsectors);

	// allocate table for back to front drawing of subsectors
	/*gr_drawsubsectors = (INT16 *)malloc(sizeof (*gr_drawsubsectors) * totsubsectors);
	if (!gr_drawsubsectors)
		I_Error("couldn't malloc gr_drawsubsectors\n");*/

	// number of the first new subsector that might be added
	addsubsector = numsubsectors;

	// construct the initial convex poly that encloses the full map
	rootp = HWR_AllocPoly(4);
	rootpv = rootp->pts;

	rootpv->x = FIXED_TO_FLOAT(rootbbox[BOXLEFT  ]);
	rootpv->y = FIXED_TO_FLOAT(rootbbox[BOXBOTTOM]);  //lr
	rootpv++;
	rootpv->x = FIXED_TO_FLOAT(rootbbox[BOXLEFT  ]);
	rootpv->y = FIXED_TO_FLOAT(rootbbox[BOXTOP   ]);  //ur
	rootpv++;
	rootpv->x = FIXED_TO_FLOAT(rootbbox[BOXRIGHT ]);
	rootpv->y = FIXED_TO_FLOAT(rootbbox[BOXTOP   ]);  //ul
	rootpv++;
	rootpv->x = FIXED_TO_FLOAT(rootbbox[BOXRIGHT ]);
	rootpv->y = FIXED_TO_FLOAT(rootbbox[BOXBOTTOM]);  //ll
	rootpv++;

	WalkBSPNode(bspnum, rootp, NULL,rootbbox);

	i = SolveTProblem();
	//CONS_Printf("%d point div a polygone line\n",i);
	AdjustSegs();

	//debug debug..
	//if (nobackpoly)
	//    CONS_Printf("no back polygon %u times\n",nobackpoly);
	//"(should happen only with the deep water trick)"
	//if (skipcut)
	//    CONS_Printf("%u cuts were skipped because of only one point\n",skipcut);

	//CONS_Printf("done: %u total subsector convex polygons\n", totalsubsecpolys);
}

#endif //HWRENDER
