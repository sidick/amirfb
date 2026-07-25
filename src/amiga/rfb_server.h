/*
 * rfb_server.h -- Phase 1 RFB server process for amirfb.card.
 *
 * Spawned via CreateNewProcTagList from InitCard (docs/proposal.md
 * "Execution model": card hooks never touch the network; all
 * bsdsocket/encoding work lives in this process). Phase 1 content is
 * deliberately simple -- one client at a time, periodic full-frame Raw
 * push on request, no dirty-region queue yet -- but the process/queue
 * boundary this establishes is what Phase 2 (issue #5) plugs a real
 * producer into.
 */
#ifndef AMIRFB_RFB_SERVER_H
#define AMIRFB_RFB_SERVER_H

#include <exec/types.h>

/* Process entry point (CreateNewProcTagList NP_Entry). Reads the shadow
 * framebuffer base from AmirfbServerSetFramebuffer() -- classic AmigaOS
 * has no NP_UserData tag, so a library-global is the standard way to
 * hand one piece of startup data to a freshly spawned process sharing
 * the same resident code/data segment. Single-board assumption: fine
 * for Phase 1 (this driver supports exactly one board instance). */
void AmirfbServerTask(void);

/* Call from InitCard before CreateNewProcTagList(NP_Entry=AmirfbServerTask). */
void AmirfbServerSetFramebuffer(UBYTE *framebuffer);

#endif /* AMIRFB_RFB_SERVER_H */
