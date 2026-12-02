/* Shared by the generated DirectSound thunks (dsound_thunks.c) and the hand-written parts (dsound.c). */
#pragma once

#include <dsound.h>

#include "com.h"
#include "dsound_gen.h"

/* Call tracing: failures are always logged (first 100); RECOMP_DS_TRACE=1 logs every call. */
void dsound_trace(Ctx *c, const char *method, HRESULT r);
