// Emacs style mode select   -*- C++ -*-
//-----------------------------------------------------------------------------
//
// Angle-based BSP visibility clipper for the hardware renderer.
// Ported from SRB2 Classic's hw_clip (PrBoom's OpenGL clipper).
//
//-----------------------------------------------------------------------------

#ifndef __HW_CLIP_H__
#define __HW_CLIP_H__

#include "../doomtype.h"
#include "../tables.h"

boolean gld_clipper_SafeCheckRange(angle_t startAngle, angle_t endAngle);
void gld_clipper_SafeAddClipRange(angle_t startangle, angle_t endangle);
void gld_clipper_Clear(void);
angle_t gld_FrustumAngle(angle_t tiltangle, float fovx, float yscale);

#endif
