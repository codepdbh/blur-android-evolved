/* blur_guest.h - included by every generated Blur translation unit. */
#ifndef BLUR_GUEST_H
#define BLUR_GUEST_H
#include <setjmp.h>
/* Host setjmp in the frame of the lifted function (see scripts/blur_lifter.py). */
#define RECOMP_HOST_SETJMP(p) setjmp(*(jmp_buf *)(p))
#endif
