/* What a renderer needs of the pages' drawing (ovl_arena.c), and nothing of the calls the pages draw with: those (gpu_overlay.h)
 * have the names of nvn_vk_draw.c's own ovl_rect and ovl_text. Render thread only. */
#pragma once

typedef struct OvlVertex { float x, y, u, v; unsigned color; } OvlVertex;   /* 20 bytes, as the settings menu's; color 0xAABBGGRR, straight alpha */
typedef struct OvlPart { unsigned x, y, w, h; } OvlPart;
#define OVL_IMAGE_CHANGES 16
#define OVL_IMAGE_PARTS 96

/* The picture's pixels, RGBA, w x h, valid until the next ovl_frame; version changes whenever they do */
typedef struct { const unsigned char *rgba; unsigned w, h, version; } OvlPicture;

/* All that is drawn for one presented picture of w x h pixels, in its pixels from its top left; lists of triangles, in this order:
 * under (the picture's parts under the shapes), quads (of one colour each: u, v 0.5 of a white texel), over (its parts over them). */
typedef struct {
    const OvlVertex *under, *quads, *over;
    unsigned n_under, n_quads, n_over;   /* vertices */
    OvlPicture picture;                  /* rgba NULL: none drawn */
    OvlPicture warm;                     /* one that is drawn soon: to be sent a piece a frame. rgba NULL: none */
} OvlFrame;

int ovl_on(void);                        /* 0: sets are off and SSBU_SET_PAGE_TEST isn't 1: nothing of all this runs */
/* Once a presented picture: the pages' own frame (keys, times), then what they draw now. 1: there is something in *f (vertices, or a picture
 * to warm); f is valid until the next call */
int ovl_frame(float w, float h, OvlFrame *f);
int ovl_page_up(void);                   /* 1: a page over all of the picture was drawn in the last ovl_frame: the ping isn't, then (it is beside the stars and plates of a fight) */
/* How many parts (*part) bring a picture that was version `has` of has_w x has_h up to p. 0: all of it is needed */
int ovl_changed(const OvlPicture *p, unsigned has, unsigned has_w, unsigned has_h, const OvlPart **part);
