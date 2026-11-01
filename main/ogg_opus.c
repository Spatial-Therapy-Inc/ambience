#include "ogg_opus.h"

#include <string.h>

#define PAGE_HEADER 27

/** Reads one page header and its lacing values. False at the end of the file or on a page that is not Ogg. */
static bool read_page(ogg_t *o) {
    uint8_t h[PAGE_HEADER];
    if (fread(h, 1, sizeof(h), o->f) != sizeof(h)) return false;
    if (memcmp(h, "OggS", 4) != 0 || h[4] != 0) return false;
    o->nseg = h[26];
    if (o->nseg && fread(o->seg, 1, (size_t)o->nseg, o->f) != (size_t)o->nseg) return false;
    o->iseg = 0;
    return true;
}

/** The next packet, spanning pages where it must. Same return values as ogg_next(). With `head_only`, a packet longer
 *  than `cap` is not an error: its first `cap` bytes are copied and the rest is skipped (the tags are not needed). */
static int read_packet(ogg_t *o, uint8_t *out, size_t cap, bool head_only) {
    size_t len = 0;
    for (;;) {
        if (o->iseg == o->nseg) {
            if (!read_page(o)) return len ? -1 : 0;  // a packet cut off by the end of the file is broken
            continue;
        }
        const size_t seg = o->seg[o->iseg++];
        if (!head_only && len + seg > cap) return -1;
        const size_t take = len < cap ? (cap - len < seg ? cap - len : seg) : 0;
        if (take && fread(out + len, 1, take, o->f) != take) return -1;
        if (seg > take && fseek(o->f, (long)(seg - take), SEEK_CUR) != 0) return -1;
        len += seg;
        if (seg < 255) return (int)len;  // a lacing value below 255 ends the packet
    }
}

bool ogg_begin(ogg_t *o, FILE *f) {
    memset(o, 0, sizeof(*o));
    o->f = f;
    if (fseek(f, 0, SEEK_SET) != 0) return false;
    uint8_t buf[512];
    // OpusHead: "OpusHead", version 1, channels, pre-skip, rate, gain, mapping family.
    if (read_packet(o, buf, sizeof(buf), false) != 19) return false;
    if (memcmp(buf, "OpusHead", 8) != 0 || buf[8] != 1 || buf[9] != 1) return false;  // mono only
    // OpusTags: "OpusTags", the vendor string and the comments (an encoder writes its name here): read and dropped.
    const int tags = read_packet(o, buf, sizeof(buf), true);
    return tags >= 8 && memcmp(buf, "OpusTags", 8) == 0;
}

bool ogg_rewind(ogg_t *o) {
    FILE *f = o->f;
    return ogg_begin(o, f);
}

int ogg_next(ogg_t *o, uint8_t *out, size_t cap) {
    if (cap > OGG_PACKET_MAX) cap = OGG_PACKET_MAX;
    return read_packet(o, out, cap, false);
}
