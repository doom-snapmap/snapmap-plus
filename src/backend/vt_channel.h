/* Bounded virtual-texture PBR channel reader shared by megapreview.c (provider) and the material/FX
 * Asset Workbench stages (consumers). Kept separate from asset_export.h so export ABI stays unchanged.
 *
 * Mega2PageDecode outputs 5 x 128x128 RGBA planes (0x10000 bytes apart). Stock DOOM 2016 VT pages pack:
 *   physical plane 0: albedo RGB, normal X (alpha)
 *   physical plane 1: specular RGB, normal Y (alpha)
 *   physical plane 2: emissive mask (R), subsurface (G), cover (B), smoothness/power (A)
 *   physical plane 4: 128x128 BC6H_UF16 (0x4000 bytes) on unique .pages lightmap/albedo pages (hdr[0x0E] & 0x80)
 *
 * The reader unpacks those into five directly viewable RGBA8 PBR channels (SH_VT_PLANE_*). */
#ifndef BACKEND_VT_CHANNEL_H
#define BACKEND_VT_CHANNEL_H

#ifdef __cplusplus
extern "C" {
#endif

#define SH_VT_PLANE_ALBEDO     0
#define SH_VT_PLANE_NORMAL     1
#define SH_VT_PLANE_SPECULAR   2
#define SH_VT_PLANE_SMOOTHNESS 3
#define SH_VT_PLANE_EMISSIVE   4

typedef struct sh_vt_channel_info {
    int available;  /* 1 when decoder + VT source can serve this material */
    int is_pages;   /* 1 for unique .pages, 0 for .vmtr/.mega2 atlas */
    int rect[4];    /* {x, y, w, h} in atlas pixels, or {0, 0, pages_wide*120, pages_wide*120} */
} sh_vt_channel_info;

/* Decode PBR channel `plane` (SH_VT_PLANE_*) of a VMTR material (pages_stem == NULL/empty) or a
 * .pages material (pages_stem non-empty) to tightly packed RGBA8 (*w x *h, no larger than max_edge
 * a side; caller frees *rgba). When rgba == NULL, queries availability and fills out_info without
 * decoding pixels. Returns 1 on success/available, 0 when absent/no reader, -1 on decode failure. */
typedef int (*sh_vt_channel_fn)(const char *material, const char *pages_stem, int plane,
                                unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                                sh_vt_channel_info *out_info);

/* Implemented in asset_stage_material.c; registered by sh_megapreview_install when the native decoder is active. */
void sh_vt_channel_set_reader(sh_vt_channel_fn fn);
int  sh_vt_channel_read(const char *material, const char *pages_stem, int plane,
                        unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                        sh_vt_channel_info *out_info);

#ifdef __cplusplus
}
#endif

#endif /* BACKEND_VT_CHANNEL_H */
