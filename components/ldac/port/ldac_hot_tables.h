/*
 * Copies of the tables the LDAC encoder reads on every frame, in internal
 * RAM for as long as an encoder is open.
 *
 * Included once, by port/ldaclib.c, after the library's table files and
 * before the code that reads the tables. In flash the tables go through the
 * flash cache, which the rest of the firmware evicts between two packets,
 * so every frame starts with cache refills. Static placement in internal
 * RAM would cost that RAM in every image and for every codec; here it is
 * taken from the heap when an encoder opens and given back when it closes,
 * and only the MDCT tables of the stream's frame length are copied.
 *
 * How the library reaches the copies:
 * - The MDCT tables are already read through the pointer arrays
 *   gaa_fwin_ldac and friends, which ldaclib_init_encode() points at the
 *   flash tables. ldac_hot_tables_attach() repoints them after each init.
 * - The Huffman table of 6-bit scale factor codes is reached through the
 *   writable descriptor array ga_hcenc_sf0_ldac; its pointer is swapped.
 * - The other per-frame tables are named directly in the library's code.
 *   The macros below make every use after this point read through a
 *   pointer that holds the flash table or its copy. Their definitions come
 *   before this file and stay in flash as the source of the copies.
 *
 * The flash tables remain the fallback: when the allocation fails the
 * pointers keep them and the encoder reads flash. The values are the same
 * either way, so the output is bit-identical.
 *
 * One encoder holds the copies at a time: the first to attach while no
 * other holds them. Another encoder opened meanwhile reads the flash
 * tables (its MDCT tables of the holder's frame length point at flash
 * after its init, until the holder's next reset points them back); the
 * output is the same. The holder's detach points everything back at flash,
 * so no encoder is left reading memory that was given back. Open and close
 * are not thread-safe against each other, like the library's own init,
 * which writes the same pointer arrays.
 */

#ifndef LDAC_HOT_TABLES_H
#define LDAC_HOT_TABLES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define ldac_hot_alloc(size) heap_caps_malloc((size), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#else
#define ldac_hot_alloc(size) malloc(size)
#endif

/* Pointers the library's code reads through (see the macros at the end). */
static const int *p_hot_4dimenc_spec = ga_4dimenc_spec_ldac;
static const SCALAR *p_hot_isf = ga_isf_ldac;
static const short (*p_hot_ndim_wls)[LDAC_NIDWL] = gaa_ndim_wls_ldac;
static const unsigned char (*p_hot_sfcwgt)[LDAC_MAXNQUS] = gaa_sfcwgt_ldac;

/* Index of the 6-bit table in ga_hcenc_sf0_ldac. */
#define LDAC_HOT_HC_SF0_BLEN6 (6 - LDAC_MINSFCBLEN_0)

/* The rate-independent tables, in one block. */
struct ldac_hot_shared {
    int spec4[LDAC_N4DIMSPECENCTBL];
    SCALAR isf[LDAC_NIDSF];
    short ndim_wls[4][LDAC_NIDWL];
    HC hc_sf0_blen6[64];
    unsigned char sfcwgt[LDAC_NSFCWTBL][LDAC_MAXNQUS];
};

static struct ldac_hot_shared *p_hot_shared;
static void *p_hot_mdct;           /* the MDCT copies of the holder's frame length */
static const void *hot_owner;      /* the encoder holding the copies; NULL: none */
static int hot_owner_nlnn;
static bool hot_ext;               /* the copies lie in the holder's memory (attach_at) */

_Static_assert(sizeof(((struct ldac_hot_shared *)0)->spec4) == sizeof(ga_4dimenc_spec_ldac), "spec4");
_Static_assert(sizeof(((struct ldac_hot_shared *)0)->isf) == sizeof(ga_isf_ldac), "isf");
_Static_assert(sizeof(((struct ldac_hot_shared *)0)->ndim_wls) == sizeof(gaa_ndim_wls_ldac), "ndim_wls");
_Static_assert(sizeof(((struct ldac_hot_shared *)0)->hc_sf0_blen6) == sizeof(sa_hc_sf0_blen6_ldac), "blen6");
_Static_assert(sizeof(((struct ldac_hot_shared *)0)->sfcwgt) == sizeof(gaa_sfcwgt_ldac), "sfcwgt");

static void hot_point_shared(const struct ldac_hot_shared *s)
{
    if (s != NULL) {
        p_hot_4dimenc_spec = s->spec4;
        p_hot_isf = s->isf;
        p_hot_ndim_wls = s->ndim_wls;
        p_hot_sfcwgt = s->sfcwgt;
        ga_hcenc_sf0_ldac[LDAC_HOT_HC_SF0_BLEN6].p_tbl = s->hc_sf0_blen6;
    } else {
        p_hot_4dimenc_spec = ga_4dimenc_spec_ldac;
        p_hot_isf = ga_isf_ldac;
        p_hot_ndim_wls = gaa_ndim_wls_ldac;
        p_hot_sfcwgt = gaa_sfcwgt_ldac;
        ga_hcenc_sf0_ldac[LDAC_HOT_HC_SF0_BLEN6].p_tbl = sa_hc_sf0_blen6_ldac;
    }
}

static void hot_copy_shared(struct ldac_hot_shared *s)
{
    memcpy(s->spec4, ga_4dimenc_spec_ldac, sizeof(s->spec4));
    memcpy(s->isf, ga_isf_ldac, sizeof(s->isf));
    memcpy(s->ndim_wls, gaa_ndim_wls_ldac, sizeof(s->ndim_wls));
    memcpy(s->hc_sf0_blen6, sa_hc_sf0_blen6_ldac, sizeof(s->hc_sf0_blen6));
    memcpy(s->sfcwgt, gaa_sfcwgt_ldac, sizeof(s->sfcwgt));
}

/*
 * The MDCT copies of one frame length lie after each other in their block:
 * window, cosine, sine, permutation.
 */
static void hot_mdct_layout(int nlnn, void *block, SCALAR **fwin, SCALAR **wcos, SCALAR **wsin, int **perm)
{
    const size_t n = (size_t)1 << nlnn;
    char *p = (char *)block;

    *fwin = (SCALAR *)p;
    p += n * sizeof(SCALAR);
    *wcos = (SCALAR *)p;
    p += n * sizeof(SCALAR);
    *wsin = (SCALAR *)p;
    p += n * sizeof(SCALAR);
    *perm = (int *)p;
}

/* The MDCT tables of one frame length into block. */
static void hot_mdct_copy(int nlnn, void *block)
{
    const int index = nlnn - LDAC_1FSLNN;
    const size_t n = (size_t)1 << nlnn;
    SCALAR *fwin, *wcos, *wsin;
    int *perm;

    hot_mdct_layout(nlnn, block, &fwin, &wcos, &wsin, &perm);
    /* The flash tables, as ldaclib_init_encode() set them. */
    set_mdct_table_ldac(nlnn);
    memcpy(fwin, gaa_fwin_ldac[index], n * sizeof(*fwin));
    memcpy(wcos, gaa_wcos_ldac[index], n * sizeof(*wcos));
    memcpy(wsin, gaa_wsin_ldac[index], n * sizeof(*wsin));
    memcpy(perm, gaa_perm_ldac[index], n * sizeof(*perm));
}

/* The library's MDCT pointers of one frame length at the copies in block, or at flash for NULL. */
static void hot_point_mdct(int nlnn, const void *block)
{
    const int index = nlnn - LDAC_1FSLNN;
    SCALAR *fwin, *wcos, *wsin;
    int *perm;

    set_mdct_table_ldac(nlnn);
    if (block == NULL) {
        return;
    }
    hot_mdct_layout(nlnn, (void *)block, &fwin, &wcos, &wsin, &perm);
    gaa_fwin_ldac[index] = fwin;
    gaa_wcos_ldac[index] = wcos;
    gaa_wsin_ldac[index] = wsin;
    gaa_perm_ldac[index] = perm;
}

/* Octets of the MDCT copies of one frame length. */
static size_t hot_mdct_size(int nlnn)
{
    const size_t n = (size_t)1 << nlnn;

    return 3u * n * sizeof(SCALAR) + n * sizeof(int);
}

static int hot_nlnn(unsigned frame_samples)
{
    if (frame_samples == LDAC_1FSLSU) {
        return LDAC_1FSLNN;
    }
    if (frame_samples == LDAC_2FSLSU) {
        return LDAC_2FSLNN;
    }
    return 0;
}

/* Whether no encoder holds the copies. */
bool ldac_hot_tables_free(void)
{
    return hot_owner == NULL;
}

/*
 * After ldaclib_init_encode() of the encoder `owner` with frame_samples per
 * frame: while no other encoder holds the copies, make them in the heap and
 * point the library at them; `owner` then holds what could be allocated
 * until ldac_hot_tables_detach(owner). Returns whether all tables are
 * copies; false leaves (some of) them in flash.
 */
bool ldac_hot_tables_attach(const void *owner, unsigned frame_samples)
{
    const int nlnn = hot_nlnn(frame_samples);

    if (nlnn == 0 || owner == NULL || hot_owner != NULL) {
        return false;
    }
    hot_owner = owner;
    hot_owner_nlnn = nlnn;
    hot_ext = false;

    p_hot_shared = (struct ldac_hot_shared *)ldac_hot_alloc(sizeof(*p_hot_shared));
    if (p_hot_shared != NULL) {
        hot_copy_shared(p_hot_shared);
    }
    hot_point_shared(p_hot_shared);

    p_hot_mdct = ldac_hot_alloc(hot_mdct_size(nlnn));
    if (p_hot_mdct != NULL) {
        hot_mdct_copy(nlnn, p_hot_mdct);
    }
    hot_point_mdct(nlnn, p_hot_mdct);

    return p_hot_shared != NULL && p_hot_mdct != NULL;
}

/* Octets of the shared block in a caller's memory, rounded up so that the MDCT block after it is aligned. */
static size_t hot_shared_span(void)
{
    return (sizeof(struct ldac_hot_shared) + 7u) & ~(size_t)7u;
}

/* Octets ldac_hot_tables_attach_at() needs for frame_samples (0 for a frame length without copies). */
size_t ldac_hot_tables_area_bytes(unsigned frame_samples)
{
    const int nlnn = hot_nlnn(frame_samples);

    return nlnn == 0 ? 0 : hot_shared_span() + hot_mdct_size(nlnn);
}

/*
 * As ldac_hot_tables_attach(), with the copies made in `mem` (8-octet
 * aligned, at least ldac_hot_tables_area_bytes(frame_samples) octets) instead
 * of the heap: for an encoder whose memory is one block. Only while no
 * encoder holds the copies; false, with nothing attached, otherwise or for
 * a frame length without copies. A true return needs one
 * ldac_hot_tables_detach(owner), which frees nothing of `mem`.
 */
bool ldac_hot_tables_attach_at(const void *owner, unsigned frame_samples, void *mem, size_t bytes)
{
    const int nlnn = hot_nlnn(frame_samples);

    if (nlnn == 0 || owner == NULL || mem == NULL || ((uintptr_t)mem & 7u) != 0 ||
        bytes < ldac_hot_tables_area_bytes(frame_samples) || hot_owner != NULL) {
        return false;
    }
    hot_owner = owner;
    hot_owner_nlnn = nlnn;
    hot_ext = true;

    p_hot_shared = (struct ldac_hot_shared *)mem;
    hot_copy_shared(p_hot_shared);
    hot_point_shared(p_hot_shared);

    p_hot_mdct = (char *)mem + hot_shared_span();
    hot_mdct_copy(nlnn, p_hot_mdct);
    hot_point_mdct(nlnn, p_hot_mdct);
    return true;
}

/*
 * After a further ldaclib_init_encode() of the holder (reset): the init
 * pointed the MDCT arrays at flash again; point them back. Nothing for an
 * encoder that does not hold the copies.
 */
void ldac_hot_tables_repoint(const void *owner)
{
    if (owner != NULL && owner == hot_owner) {
        hot_point_mdct(hot_owner_nlnn, p_hot_mdct);
    }
}

/* The holder gives the copies back (frees them unless they lie in its memory); nothing for any other encoder. */
void ldac_hot_tables_detach(const void *owner)
{
    if (owner == NULL || owner != hot_owner) {
        return;
    }
    hot_point_mdct(hot_owner_nlnn, NULL);
    hot_point_shared(NULL);
    if (!hot_ext) {
        free(p_hot_mdct);
        free(p_hot_shared);
    }
    p_hot_mdct = NULL;
    p_hot_shared = NULL;
    hot_owner = NULL;
    hot_owner_nlnn = 0;
    hot_ext = false;
}

/* Internal heap the copies take for an encoder with frame_samples per frame (0 for a frame length without copies). */
size_t ldac_hot_tables_bytes(unsigned frame_samples)
{
    const int nlnn = hot_nlnn(frame_samples);

    return nlnn == 0 ? 0 : sizeof(struct ldac_hot_shared) + hot_mdct_size(nlnn);
}

/* Internal heap the copies take now (none when they lie in the holder's memory). */
size_t ldac_hot_tables_held(void)
{
    if (hot_ext) {
        return 0;
    }
    return (p_hot_shared != NULL ? sizeof(*p_hot_shared) : 0) +
           (p_hot_mdct != NULL ? hot_mdct_size(hot_owner_nlnn) : 0);
}

#ifndef ESP_PLATFORM
/*
 * Host tests: every table the library reads through a switchable pointer,
 * as it points now for frames of frame_samples, with its size in octets.
 */
void ldac_hot_tables_each(unsigned frame_samples, void (*fn)(const void *p, size_t bytes, void *arg), void *arg);
void ldac_hot_tables_each(unsigned frame_samples, void (*fn)(const void *p, size_t bytes, void *arg), void *arg)
{
    const int nlnn = hot_nlnn(frame_samples);

    fn(p_hot_4dimenc_spec, sizeof(ga_4dimenc_spec_ldac), arg);
    fn(p_hot_isf, sizeof(ga_isf_ldac), arg);
    fn(p_hot_ndim_wls, sizeof(gaa_ndim_wls_ldac), arg);
    fn(p_hot_sfcwgt, sizeof(gaa_sfcwgt_ldac), arg);
    fn(ga_hcenc_sf0_ldac[LDAC_HOT_HC_SF0_BLEN6].p_tbl, sizeof(sa_hc_sf0_blen6_ldac), arg);
    if (nlnn != 0) {
        const int index = nlnn - LDAC_1FSLNN;
        const size_t n = (size_t)1 << nlnn;
        fn(gaa_fwin_ldac[index], n * sizeof(SCALAR), arg);
        fn(gaa_wcos_ldac[index], n * sizeof(SCALAR), arg);
        fn(gaa_wsin_ldac[index], n * sizeof(SCALAR), arg);
        fn(gaa_perm_ldac[index], n * sizeof(int), arg);
    }
}
#endif

/* Every use from here on reads through the pointers. */
#define ga_4dimenc_spec_ldac p_hot_4dimenc_spec
#define ga_isf_ldac p_hot_isf
#define gaa_ndim_wls_ldac p_hot_ndim_wls
#define gaa_sfcwgt_ldac p_hot_sfcwgt

#endif /* LDAC_HOT_TABLES_H */
