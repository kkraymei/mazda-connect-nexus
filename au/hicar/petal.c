/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "petal.h"
#include "hc_json.h"
#include <stdlib.h>
#include <string.h>

/* Stable zlib ABI on both the host runtime and CMU. */
extern int uncompress(unsigned char *, unsigned long *, const unsigned char *, unsigned long);
extern unsigned long crc32(unsigned long, const unsigned char *, unsigned int);

static uint32_t be(const uint8_t *p)
{
    return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | p[2]<<8 | p[3];
}

static int paeth(int a, int b, int c)
{
    int x = abs(b-c), y = abs(a-c), z = abs(a+b-c-c);
    return x <= y && x <= z ? a : y <= z ? b : c;
}

static int match(const unsigned cells[256], unsigned pixels, uint16_t rows[16])
{
    static const struct { int glyph; uint16_t rows[16]; } templates[] = {
#include "petal_features.inc"
    };
    memset(rows,0,16*sizeof *rows);
    unsigned i, j, best = 257, second = 257;
    int result = 0;
    for (i=0; i<256; i++)
        if (cells[i] >= 128*pixels) rows[i/16] |= 1u << (i%16);
    for (i=0; i<sizeof templates/sizeof *templates; i++) {
        unsigned score = 0;
        for (j=0; j<16; j++) score += __builtin_popcount(rows[j] ^ templates[i].rows[j]);
        if (score < best) {
            second = best;
            best = score;
            result = templates[i].glyph;
        } else if (score < second) second = score;
    }
    /* Reject forks, roundabouts, placeholders and ambiguous silhouettes. */
    return best <= 4 && second >= best+8 ? result : PETAL_UNKNOWN;
}

/* Petal sends square, non-interlaced 8-bit RGBA PNGs. Decode only that subset.
 * Ignore RGB so day/night palettes and compression changes do not matter. */
static int decode(const uint8_t *png, size_t n, uint16_t rows[16], int *valid)
{
    uint8_t *idat, *raw = NULL;
    unsigned cells[256] = {0}, w, stride, x, y;
    size_t count = 0, pos = 8;
    unsigned long size;
    int end = 0, glyph = 0;
    if (n < 45 || n > 65536 || memcmp(png,"\x89PNG\r\n\x1a\n",8) ||
        be(png+8)!=13 || memcmp(png+12,"IHDR",4) || memcmp(png+24,"\10\6\0\0\0",5)) return 0;
    w = be(png+16);
    if (w < 64 || w > 512 || w%16 || w != be(png+20)) return 0;
    idat = malloc(n);
    if (!idat) return 0;
    while (n-pos >= 12) {
        unsigned len = be(png+pos);
        const uint8_t *type = png+pos+4;
        if (len > n-pos-12 || crc32(0,type,len+4) != be(type+4+len)) goto done;
        if (!memcmp(type,"IDAT",4)) {
            memcpy(idat+count,type+4,len);
            count += len;
        } else if (!memcmp(type,"IEND",4)) {
            end = len==0 && pos+12==n;
            break;
        } else if (pos != 8 && !(type[0]&32)) goto done;
        pos += len+12;
    }
    if (!end || !count) goto done;
    stride = w*4+1;
    size = stride*w;
    raw = malloc(size);
    if (!raw || uncompress(raw,&size,idat,count) || size!=stride*w) goto done;
    /* PNG filters predict each channel independently, so reconstruct alpha alone. */
    for (y=0; y<w; y++) {
        uint8_t *row = raw+y*stride;
        if (*row > 4) goto done;
        for (x=0; x<w; x++) {
            uint8_t *p = row+4*x+4;
            int a = x ? p[-4] : 0, b = y ? *(p-stride) : 0;
            int c = x && y ? *(p-stride-4) : 0;
            if (*row==1) *p += a;
            if (*row==2) *p += b;
            if (*row==3) *p += (a+b)/2;
            if (*row==4) *p += paeth(a,b,c);
            cells[(y*16/w)*16+x*16/w] += *p;
        }
    }
    *valid = 1;
    glyph = match(cells,w*w/256,rows);
done:
    free(raw);
    free(idat);
    return glyph;
}

int petal_icon_png(const uint8_t *png, size_t n)
{
    uint16_t rows[16];
    int valid = 0;
    return decode(png,n,rows,&valid);
}

static int equals(const hj *v, const char *s)
{
    return v && v->t==HJ_STR && v->slen==strlen(s) && !memcmp(v->s,s,v->slen);
}

/* Avoid allocating a JSON node and calling strtod for each of several
 * thousand signed PNG bytes. Keep the rest of the packet in the strict
 * JSON parser and require the shortened array to be at navData.NavTurnImage. */
static const char *space(const char *p, const char *end)
{
    while (p<end && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) p++;
    return p;
}

static int unpack(const char *p, const char *end, uint8_t *png, size_t cap,
                  size_t *size, const char **tail)
{
    size_t n = 0;
    p = space(p,end);
    while (p<end && *p!=']') {
        int value = 0, neg;
        if (n==cap) return -1;
        if (n) {
            if (*p++!=',') return -1;
            p = space(p,end);
        }
        neg = p<end && *p=='-';
        if (neg) p++;
        if (p==end || *p<'0' || *p>'9') return -1;
        if (*p=='0') p++;
        else while (p<end && *p>='0' && *p<='9') {
            value = value*10 + *p++-'0';
            if (value > (neg ? 128 : 255)) return -1;
        }
        if (png) png[n] = (uint8_t)(neg ? -value : value);
        n++;
        p = space(p,end);
    }
    if (p==end) return -1;
    *size = n;
    *tail = p;
    return 0;
}

static int icon(const uint8_t *bytes, size_t n, petal_turn *turn)
{
    static uint8_t previous[24576];
    static size_t last;
    static int glyph, valid;
    static uint16_t rows[16];
    if (!n) return 0;
    if (n!=last || memcmp(bytes,previous,n)) {
        valid = 0;
        glyph = decode(bytes,n,rows,&valid);
        memcpy(previous,bytes,n);
        last = n;
    }
    turn->reason = valid ? "unknown-icon" : "png";
    if (valid) memcpy(turn->rows,rows,sizeof rows);
    return glyph;
}

int petal_parse(const uint8_t *data, size_t n, petal_turn *turn)
{
    static uint8_t png[24576];
    static char json[65536];
    static const char key[] = "\"NavTurnImage\"";
    const char *p = (const char *)data, *end = p+n, *tail, *q;
    size_t bytes = 0;
    hj *root, *type, *nav, *road, *arr;
    int result = -1;
    memset(turn,0,sizeof *turn);
    turn->reason = "frame";
    if (!n || n>65536) return -1;
    for (q=p; (size_t)(end-q)>=sizeof key-1; q++) {
        if (*q!='"' || memcmp(q,key,sizeof key-1)) continue;
        turn->reason = "image-array";
        q = space(q+sizeof key-1,end);
        if (q==end || *q++!=':') return -1;
        q = space(q,end);
        if (q==end || *q++!='[' || unpack(q,end,png,sizeof png,&bytes,&tail)) return -1;
        turn->image_bytes = bytes;
        n = (size_t)(q-p)+(size_t)(end-tail);
        if (n>sizeof json) return -1;
        memcpy(json,p,q-p);
        memcpy(json+(q-p),tail,end-tail);
        p = json;
        break;
    }
    /* A junction preview can exceed the metadata budget. Validate its byte
     * array without building thousands of JSON nodes. Never use it as a turn. */
    if (n>8192 && p==json) {
        static const char preview[] = "\"IntersectionView\"";
        end = p+n;
        for (q=p; (size_t)(end-q)>=sizeof preview-1; q++) {
            size_t ignored;
            if (*q!='"' || memcmp(q,preview,sizeof preview-1)) continue;
            turn->reason = "preview-array";
            q = space(q+sizeof preview-1,end);
            if (q==end || *q++!=':') return -1;
            q = space(q,end);
            if (q==end || *q++!='[' || unpack(q,end,NULL,65536,&ignored,&tail)) return -1;
            n = (size_t)(q-p)+(size_t)(end-tail);
            memmove(json+(q-p),tail,end-tail);
            break;
        }
    }
    turn->reason = n>8192 ? "metadata-size" : "json";
    if (n>8192 || !(root=hj_parse(p,n))) return -1;
    type = hj_get_exact(root,"type");
    nav = hj_get_exact(root,"navData");
    if (equals(type,"remove")) { turn->reason="remove"; result=0; goto done; }
    turn->reason = "envelope";
    if ((!equals(type,"create") && !equals(type,"update")) || !nav || nav->t!=HJ_OBJ) goto done;
    if (!equals(hj_get_exact(nav,"AppName"),"com.huawei.maps.app")) { turn->reason="app"; result=0; goto done; }
    turn->reason = "road";
    road = hj_get_exact(nav,"RoadName");
    if (!road || road->t!=HJ_STR || road->slen>=sizeof turn->road || strlen(road->s)!=road->slen) goto done;
    turn->reason = "distance";
    if (hj_int(hj_get_exact(nav,"Distance"),&turn->meters) || turn->meters<0 || turn->meters>2000000) goto done;
    turn->reason = "missing-icon";
    arr = hj_get_exact(nav,"NavTurnImage");
    if (!arr || arr->t!=HJ_ARR || arr->child) goto done;
    turn->glyph = icon(png,bytes,turn);
    if (!turn->glyph) { result=0; goto done; }
    memcpy(turn->road,road->s,road->slen+1);
    result=1;
    turn->reason = "recognized";
done:
    hj_free(root);
    return result;
}
