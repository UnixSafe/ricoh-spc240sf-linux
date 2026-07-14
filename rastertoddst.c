/*
 * rastertoddst — CUPS filter for the Ricoh Aficio SP C240SF (DDST/GDI).
 *
 * Native C implementation. Reads application/vnd.cups-raster from stdin,
 * halftones each page to 1-bit per channel via an ordered Bayer 8x8
 * matrix, JBIG-encodes each plane using libjbig (jbigkit), and writes the
 * proprietary DDST stream to stdout.
 *
 * Stream layout (see DDST_FORMAT.md):
 *   GDIJ(120) GJET(168)  [GDIP(64) [GDIB(32) + K + Y + M + C]*]  JIDG(4)
 *
 * All multi-byte header fields are big-endian.
 *
 * Build: see Makefile. Requires libcups, libcupsimage, libjbig.
 */

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cups/cups.h>
#include <cups/raster.h>
#include <jbig.h>

/* --- DDST constants -------------------------------------------------- */

#define MAGIC_GJET "GJET"
#define MAGIC_GDIJ "GDIJ"
#define MAGIC_GDIP "GDIP"
#define MAGIC_GDIB "GDIB"
#define MAGIC_END  "JIDG"

#define GJET_LEN   0xA8u  /* 168 */
#define GDIJ_LEN   0x78u  /* 120 */
#define GDIP_LEN   0x40u  /*  64 */
#define GDIB_LEN   0x20u  /*  32 */

#define BAND_HEIGHT 256u  /* lines per band */

/* Media size codes (byte at GDIP+0x08). */
struct media_code {
    const char *name;
    uint8_t     code;
};

static const struct media_code MEDIA_TABLE[] = {
    {"Letter",     0x01},
    {"Legal",      0x05},
    {"Executive",  0x07},
    {"A3",         0x08},
    {"A4",         0x09},
    {"A5",         0x0B},
    {"A6",         0x46},
    {"B4",         0x0C},
    {"B5",         0x0D}, /* JIS B5 */
    {"JISB5",      0x0D},
    {"B6",         0x58}, /* JIS B6 */
    {"FS",         0x10},
    {"Folio",      0x0F},
    {"Foolscap",   0x0E},
    {"Env10",      0x14},
    {"Monarch",    0x25},
    {"EnvMonarch", 0x25},
    {"DL",         0x1B}, /* EnvDL */
    {"EnvDL",      0x1B},
    {"C5",         0x1C}, /* EnvC5 */
    {"EnvC5",      0x1C},
    {"C6",         0x1F}, /* EnvC6 */
    {"EnvC6",      0x1F},
    {"Ledger",     0x11},
    {"HalfLetter", 0x06},
    {"Kai8",       0x5C},
    {"Kai16",      0x5D},
    {"Postcard",   0x2B},
    {"ReplyPaid",  0x45},
    {"Custom",     0xFF},
    {NULL, 0},
};

static uint8_t media_code_for(const char *name)
{
    for (const struct media_code *m = MEDIA_TABLE; m->name; m++)
        if (strcasecmp(m->name, name) == 0)
            return m->code;
    return 0x09; /* A4 fallback (code 0x09) */
}

/* Map a page's point dimensions (from cupsPageSize) to a media size code,
 * matching either orientation within a small tolerance. Returns 0 when the
 * geometry does not match a known size (caller then uses the job option). */
static uint8_t media_code_from_points(unsigned w, unsigned h)
{
    static const struct { unsigned w, h; uint8_t code; } sizes[] = {
        {595,  842, 0x09}, /* A4 */
        {612,  792, 0x01}, /* Letter */
        {612, 1008, 0x05}, /* Legal */
        {420,  595, 0x0B}, /* A5 */
        {516,  729, 0x0D}, /* B5 (JIS) */
        {363,  516, 0x58}, /* B6 (JIS) */
        {298,  420, 0x46}, /* A6 */
        {522,  756, 0x07}, /* Executive */
        {297,  684, 0x14}, /* Env #10 */
        {279,  540, 0x25}, /* Env Monarch */
        {312,  624, 0x1B}, /* Env DL */
        {459,  649, 0x1C}, /* Env C5 */
        {323,  459, 0x1F}, /* Env C6 */
        {284,  419, 0x2B}, /* Postcard */
    };
    const unsigned tol = 3;  /* cupsPageSize is float; truncation loses ~1pt */
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        unsigned sw = sizes[i].w, sh = sizes[i].h;
        int portrait  = (w + tol >= sw && w <= sw + tol &&
                         h + tol >= sh && h <= sh + tol);
        int landscape = (w + tol >= sh && w <= sh + tol &&
                         h + tol >= sw && h <= sw + tol);
        if (portrait || landscape)
            return sizes[i].code;
    }
    return 0;
}

static uint8_t tray_code_for(const char *name)
{
    if (strcasecmp(name, "Automatic") == 0 || strcasecmp(name, "Auto") == 0)
        return 0x00;
    if (strcasecmp(name, "Manual") == 0 || strcasecmp(name, "Bypass") == 0)
        return 0x01;
    if (strcasecmp(name, "Tray1") == 0 || strcasecmp(name, "Tray 1") == 0 || strcasecmp(name, "1") == 0)
        return 0x02;
    if (strcasecmp(name, "Tray2") == 0 || strcasecmp(name, "Tray 2") == 0 || strcasecmp(name, "2") == 0)
        return 0x03;
    if (strcasecmp(name, "Tray3") == 0 || strcasecmp(name, "Tray 3") == 0 || strcasecmp(name, "3") == 0)
        return 0x04;
    if (strcasecmp(name, "Tray4") == 0 || strcasecmp(name, "Tray 4") == 0 || strcasecmp(name, "4") == 0)
        return 0x05;
    return 0x00; /* default automatic */
}

static uint8_t paper_type_code_for(const char *name)
{
    if (strcasecmp(name, "PlainRecycled") == 0) return 0x00;
    if (strcasecmp(name, "Plain") == 0 || strcasecmp(name, "Plain Paper") == 0 || strcasecmp(name, "Normal") == 0) return 0x01;
    if (strcasecmp(name, "Recycled") == 0 || strcasecmp(name, "Recycled Paper") == 0) return 0x02;
    if (strcasecmp(name, "Color") == 0 || strcasecmp(name, "Colour") == 0) return 0x03;
    if (strcasecmp(name, "Letterhead") == 0) return 0x04;
    if (strcasecmp(name, "Preprinted") == 0) return 0x05;
    if (strcasecmp(name, "Prepunched") == 0) return 0x06;
    if (strcasecmp(name, "Labels") == 0 || strcasecmp(name, "Label") == 0) return 0x07;
    if (strcasecmp(name, "Bond") == 0) return 0x08;
    if (strcasecmp(name, "Cardstock") == 0 || strcasecmp(name, "Card") == 0) return 0x09;
    if (strcasecmp(name, "Thick") == 0 || strcasecmp(name, "Thick Paper") == 0) return 0x0C;
    if (strcasecmp(name, "Thick160") == 0) return 0x0D;
    if (strcasecmp(name, "Envelope") == 0) return 0x0E;
    if (strcasecmp(name, "Thin") == 0 || strcasecmp(name, "Thin Paper") == 0) return 0x0F;
    if (strcasecmp(name, "Plain90") == 0) return 0x10;
    if (strcasecmp(name, "Thinner") == 0) return 0x12;
    return 0x01; /* default Plain */
}

static uint8_t cups_media_position_to_tray(unsigned int cupsMediaPosition)
{
    switch (cupsMediaPosition) {
        case 1: return 0x02; /* Tray 1 */
        case 2: return 0x03; /* Tray 2 */
        case 3: return 0x04; /* Tray 3 */
        case 4: return 0x01; /* Bypass / Manual */
        case 5: return 0x05; /* Tray 4 / Fallback */
        default: return 0x00; /* Auto */
    }
}

static uint8_t cups_media_type_to_paper_type(unsigned int cupsMediaType)
{
    switch (cupsMediaType) {
        case 0: return 0x01; /* Plain */
        case 1: return 0x0C; /* Thick */
        case 2: return 0x0F; /* Thin */
        case 3: return 0x02; /* Recycled */
        case 4: return 0x0E; /* Envelope */
        case 5: return 0x07; /* Labels */
        default: return 0x01; /* default Plain */
    }
}

/* The macOS filter converts the integer CUPS PageSize (PostScript points) to
 * micrometres through double precision, rounds to float, then truncates. */
static uint32_t points_to_microns(unsigned points)
{
    float microns = (float)(((double)points / 72.0) * 25.4 * 1000.0);
    return (uint32_t)microns;
}

/* --- Byte writers ---------------------------------------------------- */

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFF);
}

/* --- Growable buffer for JBIG callback ------------------------------- */

typedef struct {
    uint8_t *data;
    size_t   size;
    size_t   cap;
} buf_t;

static void buf_init(buf_t *b)
{
    b->cap = 1 << 16;
    b->size = 0;
    b->data = malloc(b->cap);
    if (!b->data) {
        fputs("rastertoddst: out of memory\n", stderr);
        exit(1);
    }
}

static void buf_reset(buf_t *b)
{
    b->size = 0;
}

static void buf_free(buf_t *b)
{
    free(b->data);
    b->data = NULL;
    b->size = b->cap = 0;
}

static void buf_append(buf_t *b, const uint8_t *src, size_t n)
{
    if (b->size + n > b->cap) {
        size_t newcap = b->cap;
        while (newcap < b->size + n)
            newcap *= 2;
        b->data = realloc(b->data, newcap);
        if (!b->data) {
            fputs("rastertoddst: out of memory in buf_append\n", stderr);
            exit(1);
        }
        b->cap = newcap;
    }
    memcpy(b->data + b->size, src, n);
    b->size += n;
}

static void jbig_out_cb(unsigned char *start, size_t len, void *arg)
{
    buf_append((buf_t *)arg, start, len);
}

/* --- JBIG encode one packed-1bit MSB plane --------------------------- */

/* Encodes a w×h 1-bit MSB-first packed bitmap into a BIE. Encoder
 * parameters: order=0x03, options=0x40 (JBG_LRLTWO), L0=256.
 *
 * Ricoh's djz_Compress pads the BID (everything after the 20-byte BIH) to
 * a multiple of 32 bytes. The padded size is what GDIB must advertise. */
static void jbig_encode(buf_t *out, uint8_t *plane,
                        unsigned long w, unsigned long h)
{
    if (w == 0 || h == 0)
        return;
    size_t start = out->size;
    struct jbg_enc_state enc;
    uint8_t *planes[1] = { plane };
    jbg_enc_init(&enc, w, h, 1, planes, jbig_out_cb, out);
    jbg_enc_options(&enc, 0x03, 0x40, BAND_HEIGHT, 0, 0);
    jbg_enc_out(&enc);
    jbg_enc_free(&enc);

    size_t len = out->size - start;
    if (len > 20) {
        size_t bid = len - 20;
        size_t pad = ((bid + 31u) & ~(size_t)31u) - bid;
        if (pad) {
            static const uint8_t zeros[32] = {0};
            buf_append(out, zeros, pad);
        }
    }
}

/* --- Bayer 8×8 ordered dither, 8bpp coverage → 1bit MSB --------------- */

static const uint8_t BAYER8[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42},
    {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38},
    {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41},
    {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37},
    {63, 31, 55, 23, 61, 29, 53, 21},
};

/* The Ricoh macOS driver ships one binary screening table per toner.  A
 * screen file starts with a NUL-terminated ASCII header:
 *
 *     1 <width> <height> 8 1\0
 *
 * It is followed by width*height entries of 32 bytes each.  Each entry is
 * a 256-bit mask: bit N says whether that screen cell is marked for input
 * coverage N.  Keeping this representation (rather than reducing it to a
 * tone curve) preserves both the vendor density response and dot geometry.
 * These files are optional and are never embedded in this clean-room
 * filter; the installer may extract them from a user-supplied Ricoh driver.
 */
typedef struct {
    uint8_t *levels;
    unsigned width;
    unsigned height;
} ricoh_screen_t;

typedef struct {
    ricoh_screen_t c;
    ricoh_screen_t m;
    ricoh_screen_t y;
    ricoh_screen_t k;
    int enabled;
} ricoh_screen_set_t;

static void ricoh_screen_free(ricoh_screen_t *screen)
{
    free(screen->levels);
    memset(screen, 0, sizeof(*screen));
}

static void ricoh_screen_set_free(ricoh_screen_set_t *set)
{
    ricoh_screen_free(&set->c);
    ricoh_screen_free(&set->m);
    ricoh_screen_free(&set->y);
    ricoh_screen_free(&set->k);
    set->enabled = 0;
}

static int ricoh_screen_load_file(const char *path, ricoh_screen_t *screen)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return 0;

    char header[80];
    size_t header_len = 0;
    int ch;
    while (header_len + 1 < sizeof(header) && (ch = fgetc(fp)) != EOF) {
        header[header_len++] = (char)ch;
        if (ch == '\0')
            break;
    }
    if (header_len == 0 || header[header_len - 1] != '\0') {
        fclose(fp);
        return 0;
    }

    unsigned version, width, height, levels_bits, output_bits;
    if (sscanf(header, "%u %u %u %u %u", &version, &width, &height,
               &levels_bits, &output_bits) != 5 ||
        version != 1 || levels_bits != 8 || output_bits != 1 ||
        width == 0 || height == 0 || width > 4096 || height > 4096 ||
        (size_t)width > SIZE_MAX / (size_t)height / 32u) {
        fclose(fp);
        return 0;
    }

    size_t payload_size = (size_t)width * height * 32u;
    uint8_t *payload = malloc(payload_size);
    if (!payload) {
        fclose(fp);
        return 0;
    }
    int valid = fread(payload, 1, payload_size, fp) == payload_size &&
                fgetc(fp) == EOF;
    fclose(fp);
    if (!valid) {
        free(payload);
        return 0;
    }

    screen->levels = payload;
    screen->width = width;
    screen->height = height;
    return 1;
}

static int ricoh_screen_load_from_dir(const char *dir, const char *name,
                                      ricoh_screen_t *screen)
{
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n > 0 && (size_t)n < sizeof(path) &&
        ricoh_screen_load_file(path, screen))
        return 1;

    /* Also accept the macOS Resources directory itself. */
    n = snprintf(path, sizeof(path), "%s/Screens/%s", dir, name);
    return n > 0 && (size_t)n < sizeof(path) &&
           ricoh_screen_load_file(path, screen);
}

static int ricoh_screen_set_load(ricoh_screen_set_t *set)
{
    const char *env_dir = getenv("RASTERTODDST_SCREEN_DIR");
    static const char *default_dirs[] = {
        "/usr/share/ricoh-spc240sf/screens",
        "/usr/share/ricoh-spc240sf",
        NULL,
    };

    memset(set, 0, sizeof(*set));
    for (unsigned candidate = 0;; candidate++) {
        const char *dir;
        if (env_dir && *env_dir) {
            if (candidate > 0)
                break;
            dir = env_dir;
        } else {
            dir = default_dirs[candidate];
            if (!dir)
                break;
        }

        if (ricoh_screen_load_from_dir(dir, "RPSC4SC1_Mac.bin", &set->c) &&
            ricoh_screen_load_from_dir(dir, "RPSC4SM1_Mac.bin", &set->m) &&
            ricoh_screen_load_from_dir(dir, "RPSC4SY1_Mac.bin", &set->y) &&
            ricoh_screen_load_from_dir(dir, "RPSC4SK1_Mac.bin", &set->k)) {
            set->enabled = 1;
            fprintf(stderr, "DEBUG: rastertoddst: Ricoh screens enabled from %s\n",
                    dir);
            return 1;
        }
        ricoh_screen_set_free(set);
    }

    if (env_dir && *env_dir)
        fprintf(stderr,
                "WARNING: rastertoddst: incomplete/invalid Ricoh screen set in %s; using Bayer fallback\n",
                env_dir);
    return 0;
}

static const ricoh_screen_t *ricoh_screen_for_plane(
    const ricoh_screen_set_t *set, uint8_t id)
{
    if (!set->enabled)
        return NULL;
    switch (id) {
        case 'C': return &set->c;
        case 'M': return &set->m;
        case 'Y': return &set->y;
        case 'K': return &set->k;
        default:  return NULL;
    }
}

/* Halftone an 8bpp coverage plane (rows of width 'src_width', stride
 * 'src_stride') into a packed-1bit MSB-first plane of width 'pad_width'
 * padded with zeros (= no ink). 'h' is the band height in scanlines.
 * The destination buffer must be (pad_width/8) * h bytes. */
static void halftone_plane(const uint8_t *src, unsigned src_width,
                           unsigned src_stride, unsigned h,
                           unsigned pad_width, unsigned y_offset,
                           uint8_t *dst)
{
    const unsigned dst_stride = pad_width / 8;
    memset(dst, 0, (size_t)dst_stride * h);
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * src_stride;
        uint8_t *drow = dst + (size_t)y * dst_stride;
        const uint8_t *thr_row = BAYER8[(y + y_offset) & 7];
        for (unsigned x = 0; x < src_width; x++) {
            unsigned t = (unsigned)thr_row[x & 7] * 4 + 2;
            if (row[x] > t)
                drow[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
        }
        /* Padding pixels [src_width..pad_width) stay 0 (no ink). */
    }
}

static void halftone_plane_ricoh(const uint8_t *src, unsigned src_width,
                                 unsigned src_stride, unsigned h,
                                 unsigned pad_width, unsigned y_offset,
                                 const ricoh_screen_t *screen, uint8_t *dst)
{
    const unsigned dst_stride = pad_width / 8;
    memset(dst, 0, (size_t)dst_stride * h);
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * src_stride;
        uint8_t *drow = dst + (size_t)y * dst_stride;
        unsigned sy = (y + y_offset) % screen->height;
        for (unsigned x = 0; x < src_width; x++) {
            uint8_t level = row[x];
            unsigned sx = x % screen->width;
            size_t cell = (size_t)sy * screen->width + sx;
            uint8_t bits = screen->levels[cell * 32u + (level >> 3)];
            if (bits & (uint8_t)(0x80u >> (level & 7u)))
                drow[x >> 3] |= (uint8_t)(0x80u >> (x & 7));
        }
    }
}

/* --- Plane separation ------------------------------------------------ */

/* LittleCMS is loaded at runtime so systems without the optional Ricoh ICC
 * profile retain the original dependency-light RGB fallback.  These are the
 * small ABI declarations used here; their values/signatures are stable in
 * LittleCMS 2.x. */
typedef void *lcms_profile_t;
typedef void *lcms_transform_t;
typedef unsigned int lcms_u32;

#define LCMS_PT_RGB       4u
#define LCMS_PT_CMYK      6u
#define LCMS_COLORSPACE(s) ((lcms_u32)(s) << 16)
#define LCMS_CHANNELS(c)   ((lcms_u32)(c) << 3)
#define LCMS_BYTES(b)      ((lcms_u32)(b))
#define LCMS_TYPE_RGB_8  (LCMS_COLORSPACE(LCMS_PT_RGB)  | LCMS_CHANNELS(3) | LCMS_BYTES(1))
#define LCMS_TYPE_CMYK_8 (LCMS_COLORSPACE(LCMS_PT_CMYK) | LCMS_CHANNELS(4) | LCMS_BYTES(1))
#define LCMS_INTENT_PERCEPTUAL 0u

typedef struct {
    void *library;
    lcms_profile_t input_profile;
    lcms_profile_t output_profile;
    lcms_transform_t transform;
    lcms_profile_t (*create_srgb_profile)(void);
    lcms_profile_t (*open_profile)(const char *, const char *);
    lcms_transform_t (*create_transform)(lcms_profile_t, lcms_u32,
                                         lcms_profile_t, lcms_u32,
                                         lcms_u32, lcms_u32);
    void (*do_transform)(lcms_transform_t, const void *, void *, lcms_u32);
    void (*delete_transform)(lcms_transform_t);
    int (*close_profile)(lcms_profile_t);
} ricoh_color_management_t;

static int load_lcms_symbol(void *library, const char *name,
                            void *function_slot, size_t slot_size)
{
    void *symbol = dlsym(library, name);
    if (!symbol || slot_size != sizeof(symbol))
        return 0;
    memcpy(function_slot, &symbol, sizeof(symbol));
    return 1;
}

static void ricoh_color_management_free(ricoh_color_management_t *cm)
{
    if (cm->transform && cm->delete_transform)
        cm->delete_transform(cm->transform);
    if (cm->input_profile && cm->close_profile)
        cm->close_profile(cm->input_profile);
    if (cm->output_profile && cm->close_profile)
        cm->close_profile(cm->output_profile);
    if (cm->library)
        dlclose(cm->library);
    memset(cm, 0, sizeof(*cm));
}

static int ricoh_color_management_load(ricoh_color_management_t *cm)
{
    const char *env_profile = getenv("RASTERTODDST_COLOR_PROFILE");
    static const char *default_profiles[] = {
        "/usr/share/ricoh-spc240sf/RICOH Aficio SP C240SF CS.icc",
        "/usr/share/ricoh-spc240sf/Ricoh-Aficio-SP-C240SF.icc",
        "/usr/share/ricoh-spc240sf/color/RICOH Aficio SP C240SF CS.icc",
        NULL,
    };
    const char *profile_path = NULL;

    if (env_profile && *env_profile) {
        profile_path = env_profile;
    } else {
        for (unsigned i = 0; default_profiles[i]; i++) {
            if (access(default_profiles[i], R_OK) == 0) {
                profile_path = default_profiles[i];
                break;
            }
        }
    }
    memset(cm, 0, sizeof(*cm));
    if (!profile_path)
        return 0;

    cm->library = dlopen("liblcms2.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!cm->library)
        cm->library = dlopen("liblcms2.so", RTLD_NOW | RTLD_LOCAL);
    if (!cm->library ||
        !load_lcms_symbol(cm->library, "cmsCreate_sRGBProfile",
                          &cm->create_srgb_profile,
                          sizeof(cm->create_srgb_profile)) ||
        !load_lcms_symbol(cm->library, "cmsOpenProfileFromFile",
                          &cm->open_profile, sizeof(cm->open_profile)) ||
        !load_lcms_symbol(cm->library, "cmsCreateTransform",
                          &cm->create_transform, sizeof(cm->create_transform)) ||
        !load_lcms_symbol(cm->library, "cmsDoTransform",
                          &cm->do_transform, sizeof(cm->do_transform)) ||
        !load_lcms_symbol(cm->library, "cmsDeleteTransform",
                          &cm->delete_transform, sizeof(cm->delete_transform)) ||
        !load_lcms_symbol(cm->library, "cmsCloseProfile",
                          &cm->close_profile, sizeof(cm->close_profile))) {
        fprintf(stderr,
                "WARNING: rastertoddst: LittleCMS2 unavailable/incompatible; using RGB fallback\n");
        ricoh_color_management_free(cm);
        return 0;
    }

    cm->input_profile = cm->create_srgb_profile();
    cm->output_profile = cm->open_profile(profile_path, "r");
    if (cm->input_profile && cm->output_profile) {
        cm->transform = cm->create_transform(
            cm->input_profile, LCMS_TYPE_RGB_8,
            cm->output_profile, LCMS_TYPE_CMYK_8,
            LCMS_INTENT_PERCEPTUAL, 0);
    }
    if (!cm->transform) {
        fprintf(stderr,
                "WARNING: rastertoddst: cannot use Ricoh ICC profile %s; using RGB fallback\n",
                profile_path);
        ricoh_color_management_free(cm);
        return 0;
    }

    fprintf(stderr, "DEBUG: rastertoddst: Ricoh ICC enabled: %s\n",
            profile_path);
    return 1;
}

static int rgb_to_cmyk_planes_managed(ricoh_color_management_t *cm,
                                      const uint8_t *src,
                                      unsigned src_stride,
                                      unsigned w, unsigned h,
                                      unsigned channels,
                                      uint8_t *c, uint8_t *m,
                                      uint8_t *y, uint8_t *k)
{
    if (!cm->transform)
        return 0;

    uint8_t *rgb_row = channels == 3 ? NULL : malloc((size_t)w * 3u);
    uint8_t *cmyk_row = malloc((size_t)w * 4u);
    if ((channels != 3 && !rgb_row) || !cmyk_row) {
        free(rgb_row);
        free(cmyk_row);
        fputs("WARNING: rastertoddst: no memory for ICC conversion; using RGB fallback\n",
              stderr);
        return 0;
    }

    for (unsigned yy = 0; yy < h; yy++) {
        const uint8_t *input = src + (size_t)yy * src_stride;
        if (channels != 3) {
            for (unsigned xx = 0; xx < w; xx++) {
                rgb_row[xx * 3 + 0] = input[xx * channels + 0];
                rgb_row[xx * 3 + 1] = input[xx * channels + 1];
                rgb_row[xx * 3 + 2] = input[xx * channels + 2];
            }
            input = rgb_row;
        }
        cm->do_transform(cm->transform, input, cmyk_row, w);
        for (unsigned xx = 0; xx < w; xx++) {
            size_t dst = (size_t)yy * w + xx;
            c[dst] = cmyk_row[xx * 4 + 0];
            m[dst] = cmyk_row[xx * 4 + 1];
            y[dst] = cmyk_row[xx * 4 + 2];
            k[dst] = cmyk_row[xx * 4 + 3];
        }
    }
    free(rgb_row);
    free(cmyk_row);
    return 1;
}

/* Extract the i-th channel from a chunky 8bpp row into a contiguous
 * 8bpp single-channel plane. 'channels' is the chunky stride per pixel. */
static void extract_channel(const uint8_t *src, unsigned src_stride,
                            unsigned width, unsigned height,
                            unsigned channels, unsigned channel_index,
                            uint8_t *dst)
{
    for (unsigned y = 0; y < height; y++) {
        const uint8_t *row = src + (size_t)y * src_stride + channel_index;
        uint8_t *drow = dst + (size_t)y * width;
        for (unsigned x = 0; x < width; x++)
            drow[x] = row[x * channels];
    }
}

/* Convert chunky RGB (24bpp) to four contiguous 8bpp CMYK planes.
 * Uses textbook UCR: K = min(C,M,Y), then subtract. */
static void rgb_to_cmyk_planes(const uint8_t *src, unsigned src_stride,
                               unsigned w, unsigned h,
                               uint8_t *c, uint8_t *m,
                               uint8_t *y, uint8_t *k)
{
    for (unsigned yy = 0; yy < h; yy++) {
        const uint8_t *row = src + (size_t)yy * src_stride;
        for (unsigned xx = 0; xx < w; xx++) {
            uint8_t r_v = row[xx * 3 + 0];
            uint8_t g_v = row[xx * 3 + 1];
            uint8_t b_v = row[xx * 3 + 2];
            uint8_t c_v = (uint8_t)(255 - r_v);
            uint8_t m_v = (uint8_t)(255 - g_v);
            uint8_t y_v = (uint8_t)(255 - b_v);
            uint8_t k_v = c_v < m_v ? c_v : m_v;
            if (y_v < k_v) k_v = y_v;
            size_t idx = (size_t)yy * w + xx;
            c[idx] = (uint8_t)(c_v - k_v);
            m[idx] = (uint8_t)(m_v - k_v);
            y[idx] = (uint8_t)(y_v - k_v);
            k[idx] = k_v;
        }
    }
}

/* Convert RGB/RGBA luminance to K coverage for a forced monochrome job. */
static void rgb_to_k_plane(const uint8_t *src, unsigned src_stride,
                           unsigned w, unsigned h, unsigned channels,
                           uint8_t *k)
{
    for (unsigned yy = 0; yy < h; yy++) {
        const uint8_t *row = src + (size_t)yy * src_stride;
        for (unsigned xx = 0; xx < w; xx++) {
            unsigned r = row[xx * channels + 0];
            unsigned g = row[xx * channels + 1];
            unsigned b = row[xx * channels + 2];
            unsigned luminance = (77u * r + 150u * g + 29u * b + 128u) >> 8;
            k[(size_t)yy * w + xx] = (uint8_t)(255u - luminance);
        }
    }
}

/* Approximate CMYK to monochrome while preserving both black text and
 * coloured objects. Inputs and output are ink coverage (0=none, 255=solid). */
static void cmyk_to_k_plane(const uint8_t *src, unsigned src_stride,
                            unsigned w, unsigned h, uint8_t *k)
{
    for (unsigned yy = 0; yy < h; yy++) {
        const uint8_t *row = src + (size_t)yy * src_stride;
        for (unsigned xx = 0; xx < w; xx++) {
            unsigned c = row[xx * 4 + 0];
            unsigned m = row[xx * 4 + 1];
            unsigned y = row[xx * 4 + 2];
            unsigned black = row[xx * 4 + 3];
            unsigned chroma = (77u * c + 150u * m + 29u * y + 128u) >> 8;
            unsigned coverage = black + chroma;
            k[(size_t)yy * w + xx] = (uint8_t)(coverage > 255u ? 255u : coverage);
        }
    }
}

static uint8_t *rotate_raster_180(const uint8_t *src, unsigned stride,
                                  unsigned w, unsigned h, unsigned pixel_bytes)
{
    size_t total = (size_t)stride * h;
    uint8_t *dst = calloc(1, total);
    if (!dst)
        return NULL;
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            const uint8_t *sp = src + (size_t)y * stride + (size_t)x * pixel_bytes;
            uint8_t *dp = dst + (size_t)(h - 1u - y) * stride +
                          (size_t)(w - 1u - x) * pixel_bytes;
            memcpy(dp, sp, pixel_bytes);
        }
    }
    return dst;
}

/* --- Per-plane worker for parallel halftone + JBIG -------------------- */

typedef struct {
    /* Input */
    const uint8_t *plane;       /* 8bpp coverage, src_stride per row */
    unsigned       src_width;
    unsigned       src_stride;
    unsigned       height;
    unsigned       pad_width;
    unsigned       y_offset;    /* absolute y of the band's first line */
    uint8_t        id;          /* 'K' / 'Y' / 'M' / 'C' for debug */
    const ricoh_screen_t *screen; /* optional exact Ricoh toner screen */
    /* Scratch + output (owned by main thread, reused per band) */
    uint8_t       *halftone;    /* band_byte_stride * BAND_HEIGHT */
    buf_t          out;
} plane_worker_t;

static void *plane_worker_fn(void *arg)
{
    plane_worker_t *w = arg;
    if (w->screen) {
        halftone_plane_ricoh(w->plane, w->src_width, w->src_stride,
                             w->height, w->pad_width, w->y_offset,
                             w->screen, w->halftone);
    } else {
        halftone_plane(w->plane, w->src_width, w->src_stride, w->height,
                       w->pad_width, w->y_offset, w->halftone);
    }
    jbig_encode(&w->out, w->halftone, w->pad_width, w->height);
    return NULL;
}

static int threads_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("RASTERTODDST_THREADS");
        cached = (v && strcmp(v, "0") == 0) ? 0 : 1;
    }
    return cached;
}

static void run_plane_workers(plane_worker_t *workers, int count)
{
    if (count <= 1 || !threads_enabled()) {
        for (int i = 0; i < count; i++)
            plane_worker_fn(&workers[i]);
        return;
    }
    pthread_t tids[4];
    for (int i = 0; i < count; i++) {
        if (pthread_create(&tids[i], NULL, plane_worker_fn, &workers[i]) != 0) {
            /* Thread creation failure: run remaining synchronously to avoid
             * stalling the job. */
            for (int j = i; j < count; j++)
                plane_worker_fn(&workers[j]);
            for (int j = 0; j < i; j++)
                pthread_join(tids[j], NULL);
            return;
        }
    }
    for (int i = 0; i < count; i++)
        pthread_join(tids[i], NULL);
}

/* --- Page state ------------------------------------------------------ */

typedef struct {
    uint8_t *c;  /* 8bpp coverage plane, w*h bytes each */
    uint8_t *m;
    uint8_t *y;
    uint8_t *k;
    int      color; /* 1 if all 4 planes used, 0 if K only */
} planes_t;

static void planes_alloc(planes_t *p, unsigned w, unsigned h, int color)
{
    size_t n = (size_t)w * h;
    p->color = color;
    p->k = malloc(n);
    if (!p->k) goto oom;
    if (color) {
        p->c = malloc(n);
        p->m = malloc(n);
        p->y = malloc(n);
        if (!p->c || !p->m || !p->y) goto oom;
    } else {
        p->c = p->m = p->y = NULL;
    }
    return;
oom:
    fputs("rastertoddst: out of memory allocating planes\n", stderr);
    exit(1);
}

static void planes_free(planes_t *p)
{
    free(p->c); free(p->m); free(p->y); free(p->k);
    p->c = p->m = p->y = p->k = NULL;
}

/* --- Header writers -------------------------------------------------- */

/* NSCalendarDate(DestinyDate)::destinyDate from the macOS filter. This is a
 * DOS-like local date/time packed into one 32-bit value. Ricoh deliberately
 * keeps only six year bits, so mirror that quirk exactly. */
static uint32_t ddst_datetime_now(void)
{
    time_t now = time(NULL);
    struct tm local;
    if (now == (time_t)-1 || localtime_r(&now, &local) == NULL)
        return 0x08800000u; /* 1980-01-01 00:00:00 */

    unsigned year = (unsigned)(local.tm_year + 1900);
    if (year < 1980) year = 1980;
    return (((uint32_t)(local.tm_sec / 2) & 0x1fu)      ) |
           (((uint32_t)local.tm_min       & 0x3fu) <<  5) |
           (((uint32_t)local.tm_hour      & 0x1fu) << 11) |
           (((uint32_t)(year - 1980)      & 0x3fu) << 16) |
           (((uint32_t)(local.tm_mon + 1) & 0x0fu) << 23) |
           (((uint32_t)local.tm_mday      & 0x1fu) << 27);
}

static void write_gjet(FILE *out, const char *title, const char *user_code)
{
    uint8_t buf[GJET_LEN] = {0};
    memcpy(buf + 0x00, MAGIC_GJET, 4);
    put_be32(buf + 0x04, GJET_LEN);

    char host[64] = {0};
    if (gethostname(host, sizeof(host) - 1) != 0)
        strncpy(host, "localhost", sizeof(host) - 1);
    memcpy(buf + 0x08, host, strnlen(host, 64));
    memcpy(buf + 0x48, title ? title : "Document",
           strnlen(title ? title : "Document", 64));
    /* This is Ricoh's optional accounting code, not the Unix login. */
    if (user_code)
        memcpy(buf + 0x98, user_code, strnlen(user_code, 16));
    fwrite(buf, 1, GJET_LEN, out);
}

static void write_gdij(FILE *out, unsigned copies, int color,
                       int duplex, int collate, const char *title)
{
    uint8_t buf[GDIJ_LEN] = {0};
    memcpy(buf + 0x00, MAGIC_GDIJ, 4);
    put_be32(buf + 0x04, GDIJ_LEN);
    buf[0x08] = 0x00;
    buf[0x09] = 0x64;  /* format version 100 */
    /* The macOS filter reads cups_page_header2_t.NumCopies here. */
    put_be16(buf + 0x0A, (uint16_t)copies);
    /* 0x10 = duplex byte (0x00 simplex, 0x02 duplex);
     * 0x11 = collate byte (0x00 off, 0x08 on).
     * Ground truth: macOS startPage (disasm_trace.txt lines 425-446). The
     * simplex branch computes AX=collate?0x0800:0 and jumps OVER the rolw
     * byte-swap, so it stores 0x00 at byte 0x10 and collate?0x08:0x00 at
     * byte 0x11 (the 0x08 in the legacy "0x0800" is the collate bit, not a
     * duplex marker). The duplex branch byte-swaps and stores 0x02 at 0x10.
     * Collate is independent of duplex. */
    buf[0x10] = duplex ? 0x02 : 0x00;
    buf[0x11] = collate ? 0x08 : 0x00;
    put_be16(buf + 0x12, 0x00A8);
    put_be32(buf + 0x14, ddst_datetime_now());
    buf[0x18] = color ? 0x01 : 0x00;
    /* 0x20/0x21: the macOS filter sets AH=0x01, AL=ditherBPP-1, byte-swaps
     * (rolw) then stores little-endian (disasm_trace.txt 478-484), so the
     * file bytes are [0x20]=0x01, [0x21]=ditherBPP-1. NOT a big-endian word. */
    buf[0x20] = 0x01;
    buf[0x21] = 0x00;  /* ditherBPP - 1; ditherBPP is 1 (1-bit halftone) */
    /* 0x22/0x23: constant 0x0200 stored little-endian (disasm 486:
     * `movw $0x200`, no byte-swap) -> file bytes [0x22]=0x00, [0x23]=0x02. */
    buf[0x22] = 0x00;
    buf[0x23] = 0x02;

    /* szFileName in the original structure: the CUPS document/job title. */
    const char *name = title ? title : "Document";
    memcpy(buf + 0x38, name, strnlen(name, 64));
    fwrite(buf, 1, GDIJ_LEN, out);
}

static void write_gdip(FILE *out, unsigned width, unsigned height,
                       int color, uint8_t media_code, uint8_t tray_code, uint8_t paper_type,
                       int duplex, unsigned page_index, unsigned band_count,
                       uint32_t paper_w_microns, uint32_t paper_h_microns)
{
    uint8_t buf[GDIP_LEN] = {0};
    memcpy(buf + 0x00, MAGIC_GDIP, 4);
    put_be32(buf + 0x04, GDIP_LEN);
    buf[0x08] = media_code;
    buf[0x09] = tray_code;
    buf[0x0A] = paper_type;
    /* buf[0x0B] is reserved (zero) */
    put_be16(buf + 0x0C, (uint16_t)width);
    put_be16(buf + 0x0E, (uint16_t)height);
    buf[0x20] = color ? 0x04 : 0x01;
    
    /* RasterFilter::run passes a zero-based page index to startPage. Duplex
     * side identifiers are pair-swapped: 0,1,2,3 -> 1,0,3,2. */
    if (duplex) {
        buf[0x21] = (page_index & 1u) ? 0x0D : 0x05;
        unsigned side = (page_index & 1u) ? (page_index - 1) : (page_index + 1);
        put_be16(buf + 0x22, (uint16_t)side);
    } else {
        buf[0x21] = 0x01;
        put_be16(buf + 0x22, (uint16_t)page_index);
    }
    
    put_be16(buf + 0x36, (uint16_t)band_count);
    put_be32(buf + 0x38, paper_w_microns);
    put_be32(buf + 0x3C, paper_h_microns);
    fwrite(buf, 1, GDIP_LEN, out);
}

static void write_gdib(FILE *out,
                       uint32_t k_size, uint32_t y_size,
                       uint32_t m_size, uint32_t c_size,
                       unsigned band_w, unsigned band_h,
                       int first_band, int last_band, int last_of_page)
{
    uint8_t buf[GDIB_LEN] = {0};
    memcpy(buf + 0x00, MAGIC_GDIB, 4);
    uint32_t flags = 0;
    if (first_band) flags |= 1;
    if (last_band)  flags |= 2;
    put_be32(buf + 0x04, flags);
    put_be32(buf + 0x08, k_size);
    put_be32(buf + 0x0C, y_size);
    put_be32(buf + 0x10, m_size);
    put_be32(buf + 0x14, c_size);
    put_be16(buf + 0x18, (uint16_t)band_w);
    put_be16(buf + 0x1A, (uint16_t)band_h);
    buf[0x1E] = last_of_page ? 1 : 0;
    fwrite(buf, 1, GDIB_LEN, out);
}

/* --- Options parsing ------------------------------------------------- */

static char *opt_value(const char *options, const char *key, char *out, size_t n)
{
    /* Match "key=value" or "key" tokens. Boolean keys (no '=') return "true". */
    size_t klen = strlen(key);
    const char *p = options;
    while (*p) {
        while (*p == ' ') p++;
        const char *start = p;
        while (*p && *p != ' ') p++;
        size_t tlen = (size_t)(p - start);
        if (tlen == klen && strncmp(start, key, klen) == 0) {
            strncpy(out, "true", n - 1);
            out[n - 1] = 0;
            return out;
        }
        if (tlen > klen + 1 &&
            strncmp(start, key, klen) == 0 &&
            start[klen] == '=') {
            size_t vlen = tlen - klen - 1;
            if (vlen >= n) vlen = n - 1;
            memcpy(out, start + klen + 1, vlen);
            out[vlen] = 0;
            return out;
        }
    }
    out[0] = 0;
    return out;
}

/* --- Main ------------------------------------------------------------ */

int main(int argc, char *argv[])
{
    if (argc < 6) {
        fputs("Usage: rastertoddst job-id user title copies options [filename]\n", stderr);
        return 1;
    }
    const char *title = argv[3];
    const char *opts  = argv[5];

    /* Open input: file argv[6] if provided, else stdin. */
    int infd = 0;
    if (argc >= 7) {
        infd = open(argv[6], O_RDONLY);
        if (infd < 0) {
            fprintf(stderr, "rastertoddst: cannot open %s: %s\n",
                    argv[6], strerror(errno));
            return 1;
        }
    }

    cups_raster_t *ras = cupsRasterOpen(infd, CUPS_RASTER_READ);
    if (!ras) {
        fputs("rastertoddst: cupsRasterOpen failed\n", stderr);
        return 1;
    }

    char media_name[64];
    opt_value(opts, "PageSize", media_name, sizeof(media_name));
    if (!media_name[0]) opt_value(opts, "media", media_name, sizeof(media_name));
    if (!media_name[0]) strcpy(media_name, "A4");
    uint8_t media_opt = media_code_for(media_name);  /* job-level fallback */

    char tray_name[64];
    opt_value(opts, "InputSlot", tray_name, sizeof(tray_name));
    if (!tray_name[0]) opt_value(opts, "InputTray", tray_name, sizeof(tray_name));

    char type_name[64];
    opt_value(opts, "MediaType", type_name, sizeof(type_name));
    if (!type_name[0]) opt_value(opts, "PaperType", type_name, sizeof(type_name));

    char duplex_s[16];
    opt_value(opts, "Duplex", duplex_s, sizeof(duplex_s));
    int duplex = duplex_s[0] && strcasecmp(duplex_s, "None") != 0 &&
                 strcasecmp(duplex_s, "false") != 0;

    char tumble_s[16];
    opt_value(opts, "Tumble", tumble_s, sizeof(tumble_s));
    int tumble = (strcasecmp(tumble_s, "true") == 0);

    char collate_s[16];
    opt_value(opts, "Collate", collate_s, sizeof(collate_s));
    int collate = (strcasecmp(collate_s, "true") == 0);

    char colormodel[16];
    opt_value(opts, "ColorModel", colormodel, sizeof(colormodel));
    int force_mono = (strcasecmp(colormodel, "Gray") == 0) ||
                     (strcasecmp(colormodel, "Mono") == 0) ||
                     (strcasecmp(colormodel, "Black") == 0);

    char user_code[17];
    opt_value(opts, "UserCode", user_code, sizeof(user_code));

    ricoh_color_management_t color_management;
    ricoh_color_management_load(&color_management);
    ricoh_screen_set_t screen_set;
    ricoh_screen_set_load(&screen_set);

    int sent_job_headers = 0;
    unsigned page_index = 0;
    char *pending_duplex_page = NULL;
    size_t pending_duplex_size = 0;

    cups_page_header2_t hdr;
    while (cupsRasterReadHeader2(ras, &hdr)) {
        unsigned w = hdr.cupsWidth;
        unsigned h = hdr.cupsHeight;
        unsigned bpp = hdr.cupsBitsPerPixel;
        unsigned bpl = hdr.cupsBytesPerLine;
        unsigned cs  = hdr.cupsColorSpace;

        int color = !force_mono &&
                    (cs == CUPS_CSPACE_RGB || cs == CUPS_CSPACE_RGBA ||
                     cs == CUPS_CSPACE_CMYK || cs == CUPS_CSPACE_SRGB);

        /* Read the whole raster page into memory. */
        size_t raster_bytes = (size_t)bpl * h;
        uint8_t *raster = malloc(raster_bytes);
        if (!raster) {
            fputs("rastertoddst: out of memory for raster\n", stderr);
            return 1;
        }
        if (cupsRasterReadPixels(ras, raster, raster_bytes) != raster_bytes) {
            fputs("rastertoddst: short raster read\n", stderr);
            return 1;
        }

        /* With DestinyFlipDuplex enabled, the Mac driver rotates the second
         * side of each portrait long-edge pair by 180 degrees. */
        unsigned pixel_bytes = bpp / 8u;
        if (duplex && !tumble && (page_index & 1u) &&
            (pixel_bytes == 1u || pixel_bytes == 3u || pixel_bytes == 4u)) {
            uint8_t *rotated = rotate_raster_180(raster, bpl, w, h, pixel_bytes);
            if (!rotated) {
                fputs("rastertoddst: out of memory rotating duplex side\n", stderr);
                free(raster);
                return 1;
            }
            free(raster);
            raster = rotated;
        }

        /* Separate into 8bpp coverage planes. */
        planes_t planes;
        planes_alloc(&planes, w, h, color);

        if (!color && cs == CUPS_CSPACE_CMYK && bpp == 32) {
            cmyk_to_k_plane(raster, bpl, w, h, planes.k);
        } else if (!color && (cs == CUPS_CSPACE_RGB || cs == CUPS_CSPACE_SRGB) && bpp == 24) {
            rgb_to_k_plane(raster, bpl, w, h, 3, planes.k);
        } else if (!color && cs == CUPS_CSPACE_RGBA && bpp == 32) {
            rgb_to_k_plane(raster, bpl, w, h, 4, planes.k);
        } else if (color && cs == CUPS_CSPACE_CMYK && bpp == 32) {
            extract_channel(raster, bpl, w, h, 4, 0, planes.c);
            extract_channel(raster, bpl, w, h, 4, 1, planes.m);
            extract_channel(raster, bpl, w, h, 4, 2, planes.y);
            extract_channel(raster, bpl, w, h, 4, 3, planes.k);
        } else if (color && (cs == CUPS_CSPACE_RGB || cs == CUPS_CSPACE_SRGB) && bpp == 24) {
            if (!rgb_to_cmyk_planes_managed(&color_management,
                                            raster, bpl, w, h, 3,
                                            planes.c, planes.m,
                                            planes.y, planes.k)) {
                rgb_to_cmyk_planes(raster, bpl, w, h,
                                   planes.c, planes.m, planes.y, planes.k);
            }
        } else if (cs == CUPS_CSPACE_K && bpp == 8) {
            extract_channel(raster, bpl, w, h, 1, 0, planes.k);
        } else if ((cs == CUPS_CSPACE_W || cs == CUPS_CSPACE_SW) && bpp == 8) {
            /* W/SW: 0 = black, 255 = white. Invert to K coverage. */
            for (size_t i = 0; i < (size_t)w * h; i++) {
                size_t y = i / w, x = i % w;
                planes.k[i] = (uint8_t)(255u - raster[y * bpl + x]);
            }
        } else if (color && cs == CUPS_CSPACE_RGBA && bpp == 32) {
            if (!rgb_to_cmyk_planes_managed(&color_management,
                                            raster, bpl, w, h, 4,
                                            planes.c, planes.m,
                                            planes.y, planes.k)) {
                /* Drop alpha then use the dependency-free UCR fallback. */
                uint8_t *rgb = malloc((size_t)w * h * 3);
                if (!rgb) { fputs("oom rgb\n", stderr); return 1; }
                for (unsigned yy = 0; yy < h; yy++) {
                    const uint8_t *row = raster + (size_t)yy * bpl;
                    uint8_t *dr = rgb + (size_t)yy * w * 3;
                    for (unsigned xx = 0; xx < w; xx++) {
                        dr[xx * 3 + 0] = row[xx * 4 + 0];
                        dr[xx * 3 + 1] = row[xx * 4 + 1];
                        dr[xx * 3 + 2] = row[xx * 4 + 2];
                    }
                }
                rgb_to_cmyk_planes(rgb, w * 3, w, h,
                                   planes.c, planes.m, planes.y, planes.k);
                free(rgb);
            }
        } else {
            fprintf(stderr,
                    "rastertoddst: unsupported color space %u (bpp=%u)\n",
                    cs, bpp);
            return 1;
        }
        free(raster);

        /* The Mac filter rounds the 1-bit dither width to 128 bits before
         * compression. With our fixed 1 bpp output this is 128 pixels. */
        unsigned pad_w = (w + 127u) & ~127u;

        /* Emit headers on first page. */
        if (!sent_job_headers) {
            write_gdij(stdout, hdr.NumCopies ? hdr.NumCopies : 1,
                       color, duplex, collate, title);
            write_gjet(stdout, title, user_code);
            sent_job_headers = 1;
        }

        /* Ricoh's duplex engine expects the second side of a pair before the
         * first one. Buffer original pages 1,3,...; after encoding pages
         * 2,4,... send the current page followed by its buffered mate. */
        char *page_data = NULL;
        size_t page_size = 0;
        FILE *page_out = stdout;
        if (duplex) {
            page_out = open_memstream(&page_data, &page_size);
            if (!page_out) {
                fprintf(stderr, "rastertoddst: open_memstream failed: %s\n",
                        strerror(errno));
                return 1;
            }
        }

        unsigned band_count = (h + BAND_HEIGHT - 1) / BAND_HEIGHT;
        unsigned page_w_points = (unsigned)hdr.cupsPageSize[0];
        unsigned page_h_points = (unsigned)hdr.cupsPageSize[1];
        unsigned paper_w_points = hdr.PageSize[0] ? hdr.PageSize[0] : page_w_points;
        unsigned paper_h_points = hdr.PageSize[1] ? hdr.PageSize[1] : page_h_points;
        /* Prefer the media code matching this page's actual geometry so a
         * mixed-size job feeds the right size on each page; fall back to the
         * job-level PageSize option when the geometry is unrecognised. */
        uint8_t media_pg = media_code_from_points(page_w_points, page_h_points);
        uint8_t media = media_pg ? media_pg : media_opt;
        uint8_t tray_code = tray_name[0] ? tray_code_for(tray_name) : cups_media_position_to_tray(hdr.MediaPosition);
        uint8_t paper_type = type_name[0] ? paper_type_code_for(type_name) : cups_media_type_to_paper_type(hdr.cupsMediaType);

        write_gdip(page_out, pad_w, h, color, media, tray_code, paper_type,
                   duplex, page_index, band_count,
                   points_to_microns(paper_w_points),
                   points_to_microns(paper_h_points));

        /* Encode each band. Four CMYK planes are independent so we
         * halftone + JBIG-encode them in parallel using one thread
         * per plane (one for mono). Each worker owns its own halftone
         * scratch buffer and JBIG output buf to avoid contention. */
        const size_t band_byte_stride = pad_w / 8u;

        plane_worker_t workers[4];
        const int worker_count = color ? 4 : 1;
        uint8_t plane_id[4] = {'K', 'Y', 'M', 'C'};
        uint8_t *plane_src[4] = {planes.k, planes.y, planes.m, planes.c};
        for (int i = 0; i < worker_count; i++) {
            workers[i].halftone = malloc(band_byte_stride * BAND_HEIGHT);
            if (!workers[i].halftone) {
                fputs("rastertoddst: oom halftone\n", stderr);
                return 1;
            }
            buf_init(&workers[i].out);
            workers[i].id = plane_id[i];
            workers[i].screen = ricoh_screen_for_plane(&screen_set,
                                                        plane_id[i]);
        }

        for (unsigned band = 0; band < band_count; band++) {
            unsigned y0 = band * BAND_HEIGHT;
            unsigned y1 = y0 + BAND_HEIGHT;
            if (y1 > h) y1 = h;
            unsigned bh = y1 - y0;

            /* Set up workers for this band and dispatch. */
            for (int i = 0; i < worker_count; i++) {
                workers[i].plane = plane_src[i] + (size_t)y0 * w;
                workers[i].src_width  = w;
                workers[i].src_stride = w;
                workers[i].height = bh;
                workers[i].pad_width = pad_w;
                workers[i].y_offset = y0;
                buf_reset(&workers[i].out);
            }
            run_plane_workers(workers, worker_count);

            /* Workers are indexed K=0, Y=1, M=2, C=3. */
            int first = (band == 0);
            int last  = (band == band_count - 1);
            write_gdib(page_out,
                       (uint32_t)workers[0].out.size,
                       color ? (uint32_t)workers[1].out.size : 0,
                       color ? (uint32_t)workers[2].out.size : 0,
                       color ? (uint32_t)workers[3].out.size : 0,
                       pad_w, bh, first, last, last);
            fwrite(workers[0].out.data, 1, workers[0].out.size, page_out);
            if (color) {
                fwrite(workers[1].out.data, 1, workers[1].out.size, page_out);
                fwrite(workers[2].out.data, 1, workers[2].out.size, page_out);
                fwrite(workers[3].out.data, 1, workers[3].out.size, page_out);
            }
        }

        for (int i = 0; i < worker_count; i++) {
            free(workers[i].halftone);
            buf_free(&workers[i].out);
        }
        planes_free(&planes);

        if (duplex) {
            if (fclose(page_out) != 0) {
                fputs("rastertoddst: failed to finish buffered duplex page\n", stderr);
                free(page_data);
                free(pending_duplex_page);
                return 1;
            }
            if ((page_index & 1u) == 0) {
                free(pending_duplex_page);
                pending_duplex_page = page_data;
                pending_duplex_size = page_size;
            } else {
                fwrite(page_data, 1, page_size, stdout);
                fwrite(pending_duplex_page, 1, pending_duplex_size, stdout);
                free(page_data);
                free(pending_duplex_page);
                pending_duplex_page = NULL;
                pending_duplex_size = 0;
            }
        }

        fprintf(stderr, "PAGE: %u 1\n", page_index + 1);
        page_index++;
    }

    if (pending_duplex_page) {
        /* A future revision should synthesize the blank partner exactly like
         * GDIFilter::insertBlankPage. Do not silently drop the user's page. */
        fputs("WARNING: odd duplex job has no synthetic blank back side; "
              "sending the final page without reordering\n", stderr);
        fwrite(pending_duplex_page, 1, pending_duplex_size, stdout);
        free(pending_duplex_page);
    }

    if (sent_job_headers)
        fwrite(MAGIC_END, 1, 4, stdout);

    cupsRasterClose(ras);
    if (infd != 0) close(infd);
    ricoh_screen_set_free(&screen_set);
    ricoh_color_management_free(&color_management);
    return 0;
}
