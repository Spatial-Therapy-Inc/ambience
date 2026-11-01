// Host tests for the Ogg Opus reader: a real libopus file (fixtures/tone.opus, made with ffmpeg), and a packet that
// spans two pages, built here by hand.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ogg_opus.h"

static int count_packets(ogg_t *o, size_t *bytes) {
    uint8_t buf[OGG_PACKET_MAX];
    int n = 0;
    *bytes = 0;
    for (;;) {
        const int len = ogg_next(o, buf, sizeof(buf));
        assert(len >= 0);
        if (len == 0) break;
        *bytes += (size_t)len;
        n++;
    }
    return n;
}

/** One Ogg page: the header, the lacing values for `len` bytes (255s then the rest), and the data. */
static void write_page(FILE *f, uint8_t type, const uint8_t *data, size_t len, int terminate) {
    uint8_t seg[255];
    int nseg = 0;
    size_t left = len;
    while (left >= 255) {
        seg[nseg++] = 255;
        left -= 255;
    }
    if (terminate || left > 0 || len == 0) seg[nseg++] = (uint8_t)left;
    uint8_t h[27] = {'O', 'g', 'g', 'S', 0, type};
    h[26] = (uint8_t)nseg;
    fwrite(h, 1, sizeof(h), f);
    fwrite(seg, 1, (size_t)nseg, f);
    fwrite(data, 1, len, f);
}

static void write_headers(FILE *f) {
    uint8_t head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1, 0, 0, 0x80, 0x3e, 0, 0, 0, 0, 0};
    uint8_t tags[16] = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's', 0, 0, 0, 0, 0, 0, 0, 0};
    write_page(f, 0x02, head, sizeof(head), 1);
    write_page(f, 0x00, tags, sizeof(tags), 1);
}

int main(void) {
    // 1. A real file: every packet comes out, the loop starts again, and the length matches on the second pass.
    FILE *f = fopen("fixtures/tone.opus", "rb");
    assert(f);
    ogg_t o;
    assert(ogg_begin(&o, f));
    size_t bytes1 = 0, bytes2 = 0;
    const int n1 = count_packets(&o, &bytes1);
    assert(n1 > 50);  // 2 s at 20 ms: about 100 packets
    assert(bytes1 > 0);
    assert(ogg_rewind(&o));
    const int n2 = count_packets(&o, &bytes2);
    assert(n1 == n2 && bytes1 == bytes2);
    fclose(f);
    printf("ok: fixture packets=%d bytes=%zu\n", n1, bytes1);

    // 2. A packet too big for the caller's buffer is an error, not a truncation.
    f = fopen("fixtures/tone.opus", "rb");
    assert(ogg_begin(&o, f));
    uint8_t tiny[4];
    assert(ogg_next(&o, tiny, sizeof(tiny)) == -1);
    fclose(f);
    printf("ok: small buffer refused\n");

    // 3. Not Ogg at all.
    f = fopen("fixtures/tone.opus", "rb");
    fseek(f, 0, SEEK_SET);
    FILE *junk = tmpfile();
    assert(junk);
    fputs("RIFF not an opus file at all, just some bytes of text here", junk);
    fseek(junk, 0, SEEK_SET);
    assert(!ogg_begin(&o, junk));
    fclose(junk);
    fclose(f);
    printf("ok: non-Ogg refused\n");

    // 4. Stereo is refused (the speaker is mono).
    FILE *stereo = tmpfile();
    uint8_t head2[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0, 0x80, 0x3e, 0, 0, 0, 0, 0};
    uint8_t tags2[8] = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};
    write_page(stereo, 0x02, head2, sizeof(head2), 1);
    write_page(stereo, 0x00, tags2, sizeof(tags2), 1);
    fseek(stereo, 0, SEEK_SET);
    assert(!ogg_begin(&o, stereo));
    fclose(stereo);
    printf("ok: stereo refused\n");

    // 5. One 600-byte packet split over two pages (255 + 255 + 90 lacing values in the first page, the rest in the
    //    second) comes back whole, then a short packet, then the end.
    FILE *span = tmpfile();
    write_headers(span);
    uint8_t big[600], small[3] = {7, 8, 9};
    for (int i = 0; i < 600; i++) big[i] = (uint8_t)i;
    write_page(span, 0x00, big, 510, 0);  // page 1: two full lacing values, the packet continues
    write_page(span, 0x01, big + 510, 90, 1);  // page 2: the rest, continued packet (type 0x01), terminated
    write_page(span, 0x00, small, sizeof(small), 1);
    fseek(span, 0, SEEK_SET);
    assert(ogg_begin(&o, span));
    uint8_t out[OGG_PACKET_MAX];
    assert(ogg_next(&o, out, sizeof(out)) == 600);
    assert(memcmp(out, big, 600) == 0);
    assert(ogg_next(&o, out, sizeof(out)) == 3);
    assert(memcmp(out, small, 3) == 0);
    assert(ogg_next(&o, out, sizeof(out)) == 0);
    fclose(span);
    printf("ok: packet spanning two pages\n");

    // 6. An OpusTags packet longer than the reader's buffer (an encoder's cover art or comments) is skipped, and
    //    the audio after it still reads.
    FILE *tagged = tmpfile();
    uint8_t head3[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1, 0, 0, 0x80, 0x3e, 0, 0, 0, 0, 0};
    uint8_t tags3[1200];
    memset(tags3, 'x', sizeof(tags3));
    memcpy(tags3, "OpusTags", 8);
    write_page(tagged, 0x02, head3, sizeof(head3), 1);
    write_page(tagged, 0x00, tags3, sizeof(tags3), 1);
    write_page(tagged, 0x00, small, sizeof(small), 1);
    fseek(tagged, 0, SEEK_SET);
    assert(ogg_begin(&o, tagged));
    assert(ogg_next(&o, out, sizeof(out)) == 3);
    assert(memcmp(out, small, 3) == 0);
    fclose(tagged);
    printf("ok: long OpusTags skipped\n");

    printf("all ogg tests passed\n");
    return 0;
}
