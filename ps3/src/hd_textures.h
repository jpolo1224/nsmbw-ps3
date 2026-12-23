/* A texture pack's pictures in the renderer (hd_textures.cpp, gx_render.c). */
#ifndef HD_TEXTURES_H
#define HD_TEXTURES_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint32_t offset, w, h, pitch, levels, scale; int dxt5, linear; } HdView;
int hd_find(const void *data, uint32_t bytes, uint32_t fmt, uint32_t w, uint32_t h, int mipmapped, const void *tlut, uint32_t tlut_bytes);
int hd_view(int id, uint32_t w, uint32_t h, HdView *v);  /* 1 when it is there; asks for it when it is not */
int hd_tick(uint32_t frame);                             /* once a picture; 1 when new ones have come in */
int hd_drop(void);                                       /* graphics memory is needed: 1 if some will be free soon */
#ifdef __cplusplus
}
int hd_start();       /* looks for packs: how many pictures there are */
bool hd_have();
namespace settings_overlay::settings { bool TextureReplacements() noexcept; void SetTextureReplacements(bool on) noexcept; }  // settings.cpp
#endif
#endif
