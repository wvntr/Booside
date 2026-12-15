/* Track O (options), first set: config\graphics.ini. See gfx_options.c and plan\phases\O1_options.md. */
#ifndef GFX_OPTIONS_H
#define GFX_OPTIONS_H
typedef struct {
    char path[260];
    int renderer;            /* 0 Vulkan (default), 1 OpenGL                               env HL_RENDERER=vk|gl wins */
    int window_mode;         /* 0 windowed, 1 borderless (desktop size), 2 fullscreen (borderless, topmost, covering the monitor) */
    int width, height;       /* client size of the windowed mode */
    int present;             /* 0 clock (mailbox, else immediate, paced by our 60 Hz clock), 1 vsync on (fifo), 2 vsync off (immediate), 3 mailbox;   env HL_VK_PRESENT wins */
    char gpu[64];            /* "" = discrete first; an index of the printed list, or a part of the device name   env HL_VK_DEVICE wins */
    int scale_native;
    float scale;             /* internal resolution scale asked for (Vulkan: nvn_vk_draw.c rs_scale, 0.25 .. 2.0 since PR #8 (stephenjayakar); env HL_VK_SCALE wins) */
    int handheld;            /* 1: the game is told it runs handheld = it makes its own 1280x720 render targets instead of 1920x1080 */
    int aniso;               /* 0 = the game's own value; 2, 4, 8, 16 = at least that on samplers that filter between mip levels */
    int menu_runs;           /* menu_pause = off: the game goes on while the F1 window is open (pcmenu.c) */
    int overlay;             /* 1: frame rate and frame time on the picture (pcmenu.c pcmenu_perf), in the title bar and a "frame-time:" log line every second */
    int shader_skip;         /* shader_wait: 0 hold (a draw waits for its shader or pipeline: the frame is late), 1 skip (near a fight the draw is left out until they are ready; nvn_vk_m4.c skip_on; env HL_VK_NOHOLD wins) */
    int bc7_textures;       /* #54: 1 (default) = textures from `dump2native textures`' pack where it has them (nvn_gl.c pack_on). Env HL_BC7_TEXTURES wins */
    int profile;            /* 0 custom (the keys as written), 1 low: scale, aniso and present are set by the profile (gfx_options.c) */
    int shader_prepare;     /* track V session 14 (appended: older objects keep their offsets): 0 first_run (the game is held at its first frame until every shader of the game's data is prepared, once per GPU + driver), 1 background (as before), 2 off;  env HL_VK_PREPARE wins */
    int aspect_stretch;     /* [Recomps#1] aspect = keep (0, default: the picture keeps its shape, black bars on a wider or taller
                               window, e.g. an ultrawide monitor) | stretch (1: it fills the window); nvn_vk_draw.c present (Vulkan) */
    int frame_rate;         /* [lm3] frame_rate = 30 .. 960 (30 = the game as made; above 30 paced by gfx_pace_rate: lm3_imports.c lm3_image_options, display.c display_set_interval) */
    int hdr;                /* [Recomps#1] hdr = auto (0: HDR output while Windows HDR is on for the window's monitor) | off (1) | on (2: always);
                               nvn_vk_draw.c hdr_* (Vulkan on Windows; finding 147) */
    int hdr_scrgb;          /* [Recomps#1] hdr_format = hdr10 (0: 10-bit PQ, BT.2020) | scrgb (1: 16-bit floating point, linear) */
    float hdr_paper_white;  /* [Recomps#1] hdr_paper_white: the game's white in nits (80 .. 1000); 0 = auto: Windows' SDR content brightness */
    int hdr_srgb;           /* [Recomps#1] hdr_gamma = 2.2 (0: the game's values read as an SDR monitor shows them) | srgb (1: as Windows shows SDR apps) */
    float texture_lod_bias; /* [witchtime] the mip bias, -1 (0 = the game's own; no key since 2026-11-10); added to every sampler that uses
                             * mip maps (nvn_vk_draw.c sampler_get); env HL_TEXTURE_LOD_BIAS wins */
    int model_lod_high;     /* [witchtime] model_lod = game (0) | highest (1); game_shim_eh.c h_model_lod through HL_MODEL_LOD */
    int no_film_grain;      /* [witchtime] film_grain = on (the game's own) | off; nvn_vk_m4.c stage_fx */
    int no_deband;          /* [moonriver] issue 74: deband = on (default) | off; nvn_vk_draw.c deband_want (env HL_DEBAND wins) */
    float aspect_ratio;     /* [witchtime] aspect_ratio = 16:9 (0: the game's own) | auto (-1: the monitor's shape, gfx_aspect_window) | <w>:<h>: the shape of the game's screen, at the next start; handed on as
                             * RECOMPS_ASPECT (game_shim_eh.c, r2_imports.c, nvn_vk_draw.c rs_xstretch), which wins when set */
    int hud_centre;         /* [witchtime] hud_area = screen (0: wider than 16:9 the HUD's corners go to the screen's edges) | 16:9 (1: kept in the middle);
                             * handed on as RECOMPS_HUD_CENTRE=1 (game_shim_eh.c h_ui_element) */
    int hide_hud;           /* [lm3] hud = on | off (1: no health, money or map in story play; game_shim_eh.c hud_hidden through lm3_imports.c), live (#118) */
    int upscaler;           /* [witchtime] issue 118: upscaler = off (0) | 1..5 FSR 3.1 (native AA .. ultra performance) | 6..10 DLSS (DLAA .. ultra performance)
                               | 11..15 FSR 4 (native AA .. ultra performance) | 16..20 XeSS (native AA .. ultra performance); env HL_UPSCALER wins */
    float sharpness;        /* [witchtime] sharpness = 0 .. 100 (0 = off; RCAS after any upscaler, nvn_vk_fsr.c); env HL_SHARPNESS wins */
    int frame_gen_no_hud;   /* [witchtime] frame_generation_hud = on | off: off = generator is not given the picture without the HUD (nvn_vk_fg.c fg_draw) */
    int frame_gen_on, frame_gen_kind;      /* [witchtime] the file's frame_generation = off | on and frame_generator = fsr (1) | dlss (2) */
    int frame_gen;          /* [witchtime] what runs: 0 off | 1 fsr | 2 dlss (nvn_vk_fg.c); env HL_FRAMEGEN = off | on | fsr | dlss | test (3) wins */
    float hdr_peak;         /* [witchtime] hdr_peak: the scene's brightest parts in nits with HDR on (80 .. 10000); 0 = auto (nvn_vk_draw.c hdr_var) */
    char language[16];      /* [lm3] language = auto ("") | en-US | en-GB | es | es-419 | fr | fr-CA | de | it | nl | ja | ko | zh-Hans | zh-Hant;
                             * env HL_LANGUAGE wins; read by nnmisc.c desired_language */
    int surround;           /* [lm3] #132 audio_output = stereo (0) | surround (1: the game's 6 channels go to the device, nnaudio.c); env HL_AUDIO_CHANNELS wins */
    float volume;           /* volume = 0 .. 200 in the file, 0 .. 2 here (1 = the game's own level; above it loud passages can clip); live (nnaudio.c convert) */
    float shadow_scale;     /* [lm3] issue 106: shadow map resolution multiplier (1, 2, 4; Vulkan: nvn_vk_draw.c rs_shadow_scale; env HL_SHADOW_SCALE wins) */
    int item_snap, fast_doors, fast_menus, snappy_moves, run_key;
    int ray_tracing;        /* [hotelluigi] ray_tracing = off (0) | path_tracing (1) | hybrid (2); Vulkan hardware RT (experimental); env HL_RAY_TRACING wins */
} GfxOptions;
const GfxOptions *gfx_options(void);      /* any thread; read once (the file is written with defaults when it does not exist) */
void gfx_pace_rate_changed(void);
int gfx_pace_rate(void);                  /* [Recomps#1] the rate display.c paces the game at: 60, or frame_rate above 60 (HL_PACE_120=0: 60 and the lifted limiter) */
int gfx_ini_refresh(const char *path);                   /* [witchtime] a new version's comments and keys in the player's file, values kept; 1 = rewritten */
void gfx_aspect_window(int w, int h);     /* [witchtime] aspect_ratio = auto: the monitor's size, before the game starts (display.c) */
void gfx_window_size(int mw, int mh, int *w, int *h);      /* [lm3] the windowed client size: the picture's shape, inside the screen's free area mw x mh */
int gfx_ini_get(const char *key, char *out, size_t n);      /* [witchtime] graphics.ini's value of a key as the reader sees it; 0 = not in the file */
int gfx_option_set(const char *key, const char *val);     /* [witchtime] rewrite the key in graphics.ini (comments and other keys kept), take over the live keys; 0 = not written */
#endif
