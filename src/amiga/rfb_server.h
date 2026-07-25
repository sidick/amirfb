/*
 * rfb_server.h -- RFB server process for amirfb.card.
 *
 * Spawned via CreateNewProcTagList from InitCard (docs/proposal.md
 * "Execution model": card hooks never touch the network; all
 * bsdsocket/encoding work lives in this process).
 */
#ifndef AMIRFB_RFB_SERVER_H
#define AMIRFB_RFB_SERVER_H

#include <exec/types.h>

#include "../rfb/dirty_queue.h"

/* Process entry point (CreateNewProcTagList NP_Entry). Reads the shadow
 * framebuffer base from AmirfbServerSetFramebuffer() -- classic AmigaOS
 * has no NP_UserData tag, so a library-global is the standard way to
 * hand one piece of startup data to a freshly spawned process sharing
 * the same resident code/data segment. Single-board assumption: fine
 * for Phase 1 (this driver supports exactly one board instance). */
void AmirfbServerTask(void);

/* Call from InitCard before CreateNewProcTagList(NP_Entry=AmirfbServerTask). */
void AmirfbServerSetFramebuffer(UBYTE *framebuffer);

/* Card render hooks (P2, issue #6) call this after performing an
 * accelerated op via its *Default renderer, to record what changed for
 * RFB encoding synthesis. Never blocks (dirty_queue_push() never does),
 * safe from the rendering task's context including interrupt time --
 * see docs/proposal.md "Execution model" and src/rfb/dirty_queue.h. */
void AmirfbServerPushDirty(const dirty_rec *rec);

#endif /* AMIRFB_RFB_SERVER_H */
