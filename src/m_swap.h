// Emacs style mode select   -*- C++ -*-
//-----------------------------------------------------------------------------
//
// Copyright (C) 1993-1996 by id Software, Inc.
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
/// \brief Endianess handling, swapping 16bit and 32bit

#ifndef __M_SWAP__
#define __M_SWAP__

// Endianess handling.
// WAD files are stored little endian.
#include <stdint.h>

/* Determine endianness robustly */
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
  #define SRB2_BIG_ENDIAN 1
#elif defined(_BYTE_ORDER) && defined(_BIG_ENDIAN) && (_BYTE_ORDER == _BIG_ENDIAN)
  #define SRB2_BIG_ENDIAN 1
#elif defined(BYTE_ORDER) && defined(BIG_ENDIAN) && (BYTE_ORDER == BIG_ENDIAN)
  #define SRB2_BIG_ENDIAN 1
#else
  #define SRB2_BIG_ENDIAN 0
#endif

#if SRB2_BIG_ENDIAN

static inline uint16_t SRB2_bswap16(uint16_t x) {
  return (uint16_t)((x << 8) | (x >> 8));
}
static inline uint32_t SRB2_bswap32(uint32_t x) {
  return __builtin_bswap32(x);
}

/* Preserve existing macro names used all over SRB2 */
#define SHORT(x) ((int16_t)SRB2_bswap16((uint16_t)(x)))
#define LONG(x)  ((int32_t)SRB2_bswap32((uint32_t)(x)))

#else

#define SHORT(x) (x)
#define LONG(x)  (x)

#endif

#endif /* __M_SWAP_H__ */
