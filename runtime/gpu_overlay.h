/* The calls Ranked's pages (gpu_set.c, gpu_set_pictures.c) draw with, over each presented picture: shapes of one colour, and the
 * parts of one picture. ovl_arena.c keeps them for a frame; what a renderer does with them is ovl_draw.h. Render thread only.
 * Not for nvn_vk_draw.c, which has an ovl_rect and an ovl_text of its own. */
#pragma once
#include "ovl_draw.h"

/* In the picture's pixels (0, 0 its top left): a rectangle, and a line of text whose letters are `size` pixels high.
 * Colours are 0xAABBGGRR (OVL_RGBA). ovl_text returns the y below the text. */
#define OVL_RGBA(r, g, b, a) ((unsigned)(r) | (unsigned)(g) << 8 | (unsigned)(b) << 16 | (unsigned)(a) << 24)
void ovl_rect(float x, float y, float w, float h, unsigned color);
/* A four-cornered shape: its corners in order around it (x, y pairs: top left, top right, bottom right, bottom left). */
void ovl_quad(const float p[8], unsigned color);
void ovl_quad_soft(const float p[8], unsigned color); /* ovl_quad with a 1-pixel feather on slanted edges */
/* Only the plain screens use these, shown where the game's own files can't be read. NOTHING IS DRAWN YET (no letters here): said once in the log */
float ovl_text(float x, float y, float size, unsigned color, const char *s);
float ovl_text_flat(float x, float y, float size, unsigned color, const char *s); /* ovl_text without the dark copy under the letters: for dark text on a bright ground */
/* A part of a picture: its pixels (sx, sy, sw x sh) in (x, y, dw x dh), under everything else drawn this frame; one picture a
 * frame, up to OVL_IMAGE_PARTS parts of it, drawn in order. rgba is w x h RGBA bytes (straight alpha) the caller keeps while it
 * shows; version changes whenever the pixels do. */
void ovl_image(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, float sx, float sy, float sw, float sh, float x, float y,
               float dw, float dh);
/* The same, its pixels multiplied by color (0xAABBGGRR); over: drawn over the quads (in order) instead of under them. */
void ovl_image_tint(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, float sx, float sy, float sw, float sh, float x,
                    float y, float dw, float dh, unsigned color, int over);
/* The same for any four corners (as ovl_quad's), from: where each is in the picture, in its pixels. */
void ovl_image_quad(const unsigned char *rgba, unsigned w, unsigned h, unsigned version, const float from[8], const float to[8], unsigned color, int over);
/* Said before the parts, each frame: the picture `version` is the one that was `from` but for these n parts (OVL_IMAGE_CHANGES
 * at most), of the same size. When `from` is what the graphics card has, only they are sent: a large picture whole is a late frame */
void ovl_image_changed(unsigned version, unsigned from, const OvlPart *part, int n);
/* A picture that is drawn soon, said every frame until then: it goes to the graphics card a piece a frame, for a large one takes longer
 * than a frame at once. ovl_image_changed first, as for one that is drawn */
void ovl_image_warm(const unsigned char *rgba, unsigned w, unsigned h, unsigned version);
