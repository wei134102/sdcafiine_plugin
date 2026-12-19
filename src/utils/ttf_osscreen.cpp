#include "ttf_osscreen.h"

#include <coreinit/memory.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_EDGES        2048
#define MAX_CONTOUR_PTS  512
#define MAX_COMP_DEPTH   4

#define TAG4(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct TtfFont {
    const uint8_t *data;
    uint32_t size;
    uint32_t cmapOff;
    uint32_t headOff;
    uint32_t hheaOff;
    uint32_t hmtxOff;
    uint32_t locaOff;
    uint32_t glyfOff;
    uint32_t maxpOff;
    uint16_t unitsPerEm;
    int16_t  ascent;
    int16_t  descent;
    uint16_t numGlyphs;
    uint16_t numHMetrics;
    int16_t  indexToLocFormat;
    uint32_t cmapSubOff;
    uint16_t cmapFormat;
    bool     valid;
} TtfFont;

typedef struct TtfEdge {
    float x0, y0;
    float x1, y1;
    int8_t dir;
} TtfEdge;

typedef struct TtfPt {
    float x, y;
    uint8_t onCurve;
} TtfPt;

typedef struct TtfXform {
    float a, b, c, d;
    float tx, ty;
} TtfXform;

static TtfFont gFont;
static TtfEdge *gEdges = NULL;
static int gEdgeCount = 0;
static float *gXHits = NULL;
static int8_t *gXDirs = NULL;

static inline uint16_t rdU16(const uint8_t *d, uint32_t sz, uint32_t off) {
    if (off + 2u > sz) return 0;
    return (uint16_t)(((uint16_t)d[off] << 8) | (uint16_t)d[off + 1u]);
}

static inline int16_t rdS16(const uint8_t *d, uint32_t sz, uint32_t off) {
    return (int16_t)rdU16(d, sz, off);
}

static inline uint32_t rdU32(const uint8_t *d, uint32_t sz, uint32_t off) {
    if (off + 4u > sz) return 0;
    return ((uint32_t)d[off] << 24) |
           ((uint32_t)d[off + 1u] << 16) |
           ((uint32_t)d[off + 2u] << 8) |
           (uint32_t)d[off + 3u];
}

static uint32_t findTable(const uint8_t *d, uint32_t sz, uint32_t tag) {
    uint16_t numTables = rdU16(d, sz, 4);
    for (uint16_t i = 0; i < numTables; i++) {
        uint32_t rec = 12u + (uint32_t)i * 16u;
        if (rec + 16u > sz) break;
        if (rdU32(d, sz, rec) == tag) {
            uint32_t off = rdU32(d, sz, rec + 8u);
            if (off < sz) return off;
        }
    }
    return 0;
}

static uint16_t getGlyphId(const TtfFont *f, uint32_t cp) {
    const uint8_t *d = f->data;
    uint32_t sz = f->size;
    uint32_t off = f->cmapSubOff;
    if (!off) return 0;

    if (f->cmapFormat == 4) {
        if (cp > 0xFFFFu) return 0;
        uint16_t segCountX2 = rdU16(d, sz, off + 6u);
        uint16_t segCount = (uint16_t)(segCountX2 >> 1);
        uint32_t endOff = off + 14u;
        uint32_t startOff = endOff + segCountX2 + 2u;
        uint32_t deltaOff = startOff + segCountX2;
        uint32_t rangeOff = deltaOff + segCountX2;

        for (uint16_t i = 0; i < segCount; i++) {
            uint16_t endCode = rdU16(d, sz, endOff + (uint32_t)i * 2u);
            if (cp <= endCode) {
                uint16_t startCode = rdU16(d, sz, startOff + (uint32_t)i * 2u);
                if (cp < startCode) return 0;
                int16_t idDelta = rdS16(d, sz, deltaOff + (uint32_t)i * 2u);
                uint32_t roAddr = rangeOff + (uint32_t)i * 2u;
                uint16_t idRangeOffset = rdU16(d, sz, roAddr);
                if (idRangeOffset == 0) {
                    return (uint16_t)((cp + (uint32_t)idDelta) & 0xFFFFu);
                }
                uint32_t gAddr = roAddr + idRangeOffset + (cp - startCode) * 2u;
                uint16_t gid = rdU16(d, sz, gAddr);
                if (gid == 0) return 0;
                return (uint16_t)((gid + (uint32_t)idDelta) & 0xFFFFu);
            }
        }
        return 0;
    }

    if (f->cmapFormat == 12) {
        uint32_t numGroups = rdU32(d, sz, off + 12u);
        uint32_t base = off + 16u;
        uint32_t lo = 0, hi = numGroups;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            uint32_t gOff = base + mid * 12u;
            uint32_t start = rdU32(d, sz, gOff);
            uint32_t end = rdU32(d, sz, gOff + 4u);
            if (cp < start) {
                hi = mid;
            } else if (cp > end) {
                lo = mid + 1u;
            } else {
                uint32_t gid = rdU32(d, sz, gOff + 8u) + (cp - start);
                return (gid < f->numGlyphs) ? (uint16_t)gid : 0;
            }
        }
        return 0;
    }

    return 0;
}

static bool initFontFromMem(TtfFont *f, const uint8_t *data, uint32_t size) {
    memset(f, 0, sizeof(*f));
    if (!data || size < 12u) return false;
    uint32_t magic = rdU32(data, size, 0);
    if (magic != 0x00010000u && magic != TAG4('t', 'r', 'u', 'e')) return false;

    f->data = data;
    f->size = size;
    f->headOff = findTable(data, size, TAG4('h', 'e', 'a', 'd'));
    f->hheaOff = findTable(data, size, TAG4('h', 'h', 'e', 'a'));
    f->maxpOff = findTable(data, size, TAG4('m', 'a', 'x', 'p'));
    f->cmapOff = findTable(data, size, TAG4('c', 'm', 'a', 'p'));
    f->hmtxOff = findTable(data, size, TAG4('h', 'm', 't', 'x'));
    f->locaOff = findTable(data, size, TAG4('l', 'o', 'c', 'a'));
    f->glyfOff = findTable(data, size, TAG4('g', 'l', 'y', 'f'));
    if (!f->headOff || !f->hheaOff || !f->maxpOff || !f->cmapOff ||
        !f->hmtxOff || !f->locaOff || !f->glyfOff) {
        return false;
    }

    f->unitsPerEm = rdU16(data, size, f->headOff + 18u);
    if (f->unitsPerEm == 0) return false;
    f->indexToLocFormat = rdS16(data, size, f->headOff + 50u);
    f->ascent = rdS16(data, size, f->hheaOff + 4u);
    f->descent = rdS16(data, size, f->hheaOff + 6u);
    f->numHMetrics = rdU16(data, size, f->hheaOff + 34u);
    f->numGlyphs = rdU16(data, size, f->maxpOff + 4u);
    if (f->numGlyphs == 0 || f->numHMetrics == 0) return false;

    uint16_t numEnc = rdU16(data, size, f->cmapOff + 2u);
    uint32_t fmt4 = 0, fmt12 = 0;
    for (uint16_t i = 0; i < numEnc; i++) {
        uint32_t rec = f->cmapOff + 4u + (uint32_t)i * 8u;
        uint16_t pid = rdU16(data, size, rec);
        uint16_t eid = rdU16(data, size, rec + 2u);
        uint32_t subOff = f->cmapOff + rdU32(data, size, rec + 4u);
        if (subOff >= size) continue;
        uint16_t fmt = rdU16(data, size, subOff);
        if ((pid == 3 && eid == 10 && fmt == 12) || (pid == 0 && fmt == 12)) {
            fmt12 = subOff;
        } else if ((pid == 3 && eid == 1 && fmt == 4) || (pid == 0 && fmt == 4)) {
            if (!fmt4) fmt4 = subOff;
        }
    }
    if (fmt12) {
        f->cmapSubOff = fmt12;
        f->cmapFormat = 12;
    } else if (fmt4) {
        f->cmapSubOff = fmt4;
        f->cmapFormat = 4;
    } else {
        return false;
    }

    if (getGlyphId(f, 0x4E2Du) == 0) {
        return false;
    }

    f->valid = true;
    return true;
}

static bool getGlyphRange(const TtfFont *f, uint16_t gid, uint32_t *outStart, uint32_t *outEnd) {
    if (gid >= f->numGlyphs) return false;
    uint32_t s, e;
    if (f->indexToLocFormat == 0) {
        s = (uint32_t)rdU16(f->data, f->size, f->locaOff + (uint32_t)gid * 2u) * 2u;
        e = (uint32_t)rdU16(f->data, f->size, f->locaOff + (uint32_t)(gid + 1u) * 2u) * 2u;
    } else {
        s = rdU32(f->data, f->size, f->locaOff + (uint32_t)gid * 4u);
        e = rdU32(f->data, f->size, f->locaOff + (uint32_t)(gid + 1u) * 4u);
    }
    if (e <= s || f->glyfOff + e > f->size) return false;
    *outStart = f->glyfOff + s;
    *outEnd = f->glyfOff + e;
    return true;
}

static uint16_t getAdvanceWidth(const TtfFont *f, uint16_t gid) {
    uint16_t idx = (gid < f->numHMetrics) ? gid : (uint16_t)(f->numHMetrics - 1u);
    return rdU16(f->data, f->size, f->hmtxOff + (uint32_t)idx * 4u);
}

static void addEdge(float x0, float y0, float x1, float y1) {
    if (gEdgeCount >= MAX_EDGES) return;
    if (y0 == y1) return;
    TtfEdge *e = &gEdges[gEdgeCount++];
    if (y0 < y1) {
        e->x0 = x0; e->y0 = y0;
        e->x1 = x1; e->y1 = y1;
        e->dir = 1;
    } else {
        e->x0 = x1; e->y0 = y1;
        e->x1 = x0; e->y1 = y0;
        e->dir = -1;
    }
}

static void addQuad(float x0, float y0, float cx, float cy, float x1, float y1) {
    float px = x0, py = y0;
    for (int i = 1; i <= 4; i++) {
        float t = (float)i * 0.25f;
        float mt = 1.0f - t;
        float nx = mt * mt * x0 + 2.0f * mt * t * cx + t * t * x1;
        float ny = mt * mt * y0 + 2.0f * mt * t * cy + t * t * y1;
        addEdge(px, py, nx, ny);
        px = nx;
        py = ny;
    }
}

static inline float xfX(const TtfXform *m, float x, float y) { return m->a * x + m->c * y + m->tx; }
static inline float xfY(const TtfXform *m, float x, float y) { return m->b * x + m->d * y + m->ty; }

static void emitContour(const TtfPt *pts, int count) {
    if (count < 2) return;
    int startIdx = -1;
    float sx = 0.0f, sy = 0.0f;
    if (pts[0].onCurve) {
        sx = pts[0].x; sy = pts[0].y;
        startIdx = 0;
    } else if (pts[count - 1].onCurve) {
        sx = pts[count - 1].x; sy = pts[count - 1].y;
        startIdx = count - 1;
    } else {
        sx = 0.5f * (pts[count - 1].x + pts[0].x);
        sy = 0.5f * (pts[count - 1].y + pts[0].y);
        startIdx = -1;
    }

    float curX = sx, curY = sy;
    bool hasCtrl = false;
    float ctrlX = 0.0f, ctrlY = 0.0f;

    int first = (startIdx == 0) ? 1 : 0;
    int total = (startIdx == 0) ? (count - 1) : count;
    for (int k = 0; k < total; k++) {
        const TtfPt *p = &pts[(first + k) % count];
        if (p->onCurve) {
            if (hasCtrl) {
                addQuad(curX, curY, ctrlX, ctrlY, p->x, p->y);
                hasCtrl = false;
            } else {
                addEdge(curX, curY, p->x, p->y);
            }
            curX = p->x;
            curY = p->y;
        } else {
            if (hasCtrl) {
                float mx = 0.5f * (ctrlX + p->x);
                float my = 0.5f * (ctrlY + p->y);
                addQuad(curX, curY, ctrlX, ctrlY, mx, my);
                curX = mx;
                curY = my;
            }
            ctrlX = p->x;
            ctrlY = p->y;
            hasCtrl = true;
        }
    }

    if (hasCtrl) {
        addQuad(curX, curY, ctrlX, ctrlY, sx, sy);
    } else {
        addEdge(curX, curY, sx, sy);
    }
}

static void extractGlyphEdges(const TtfFont *f, uint16_t gid, const TtfXform *xf, int depth) {
    if (depth > MAX_COMP_DEPTH) return;
    uint32_t gStart = 0, gEnd = 0;
    if (!getGlyphRange(f, gid, &gStart, &gEnd)) return;

    const uint8_t *d = f->data;
    uint32_t sz = f->size;
    int16_t numContours = rdS16(d, sz, gStart);

    if (numContours > 0) {
        uint32_t endPtsOff = gStart + 10u;
        uint32_t p = endPtsOff + (uint32_t)numContours * 2u;
        if (p + 2u > gEnd) return;
        uint16_t numPts = (uint16_t)(rdU16(d, sz, endPtsOff + (uint32_t)(numContours - 1) * 2u) + 1u);
        if (numPts == 0 || numPts > MAX_CONTOUR_PTS) return;

        uint16_t instrLen = rdU16(d, sz, p);
        p += 2u + instrLen;
        if (p > gEnd) return;

        uint8_t flags[MAX_CONTOUR_PTS];
        int fi = 0;
        while (fi < numPts && p < gEnd) {
            uint8_t fl = d[p++];
            flags[fi++] = fl;
            if (fl & 0x08u) {
                if (p >= gEnd) return;
                uint8_t rep = d[p++];
                while (rep-- > 0 && fi < numPts) {
                    flags[fi++] = fl;
                }
            }
        }
        if (fi < numPts) return;

        int32_t xs[MAX_CONTOUR_PTS];
        int32_t cur = 0;
        for (int i = 0; i < numPts; i++) {
            uint8_t fl = flags[i];
            if (fl & 0x02u) {
                if (p >= gEnd) return;
                int32_t v = d[p++];
                cur += (fl & 0x10u) ? v : -v;
            } else if (!(fl & 0x10u)) {
                if (p + 2u > gEnd) return;
                cur += rdS16(d, sz, p);
                p += 2u;
            }
            xs[i] = cur;
        }

        int32_t ys[MAX_CONTOUR_PTS];
        cur = 0;
        for (int i = 0; i < numPts; i++) {
            uint8_t fl = flags[i];
            if (fl & 0x04u) {
                if (p >= gEnd) return;
                int32_t v = d[p++];
                cur += (fl & 0x20u) ? v : -v;
            } else if (!(fl & 0x20u)) {
                if (p + 2u > gEnd) return;
                cur += rdS16(d, sz, p);
                p += 2u;
            }
            ys[i] = cur;
        }

        TtfPt pts[MAX_CONTOUR_PTS];
        int cStart = 0;
        for (int c = 0; c < numContours; c++) {
            int cEnd = rdU16(d, sz, endPtsOff + (uint32_t)c * 2u);
            int cLen = cEnd - cStart + 1;
            if (cEnd >= numPts || cLen <= 0) break;
            for (int i = 0; i < cLen; i++) {
                float fx = (float)xs[cStart + i];
                float fy = (float)ys[cStart + i];
                pts[i].x = xfX(xf, fx, fy);
                pts[i].y = xfY(xf, fx, fy);
                pts[i].onCurve = (uint8_t)(flags[cStart + i] & 0x01u);
            }
            emitContour(pts, cLen);
            cStart = cEnd + 1;
        }
    } else if (numContours < 0) {
        uint32_t p = gStart + 10u;
        uint16_t flags = 0;
        do {
            if (p + 4u > gEnd) return;
            flags = rdU16(d, sz, p);
            uint16_t subGid = rdU16(d, sz, p + 2u);
            p += 4u;

            float arg1 = 0.0f, arg2 = 0.0f;
            if (flags & 0x0001u) { /* ARG_1_AND_2_ARE_WORDS */
                if (p + 4u > gEnd) return;
                arg1 = (float)rdS16(d, sz, p);
                arg2 = (float)rdS16(d, sz, p + 2u);
                p += 4u;
            } else {
                if (p + 2u > gEnd) return;
                arg1 = (float)(int8_t)d[p];
                arg2 = (float)(int8_t)d[p + 1u];
                p += 2u;
            }

            float m00 = 1.0f, m01 = 0.0f, m10 = 0.0f, m11 = 1.0f;
            if (flags & 0x0008u) { /* WE_HAVE_A_SCALE */
                if (p + 2u > gEnd) return;
                m00 = m11 = (float)rdS16(d, sz, p) / 16384.0f;
                p += 2u;
            } else if (flags & 0x0040u) { /* WE_HAVE_AN_X_AND_Y_SCALE */
                if (p + 4u > gEnd) return;
                m00 = (float)rdS16(d, sz, p) / 16384.0f;
                m11 = (float)rdS16(d, sz, p + 2u) / 16384.0f;
                p += 4u;
            } else if (flags & 0x0080u) { /* WE_HAVE_A_TWO_BY_TWO */
                if (p + 8u > gEnd) return;
                m00 = (float)rdS16(d, sz, p) / 16384.0f;
                m10 = (float)rdS16(d, sz, p + 2u) / 16384.0f;
                m01 = (float)rdS16(d, sz, p + 4u) / 16384.0f;
                m11 = (float)rdS16(d, sz, p + 6u) / 16384.0f;
                p += 8u;
            }

            float ltx = (flags & 0x0002u) ? arg1 : 0.0f;
            float lty = (flags & 0x0002u) ? arg2 : 0.0f;
            TtfXform child;
            child.a = xf->a * m00 + xf->c * m10;
            child.b = xf->b * m00 + xf->d * m10;
            child.c = xf->a * m01 + xf->c * m11;
            child.d = xf->b * m01 + xf->d * m11;
            child.tx = xf->a * ltx + xf->c * lty + xf->tx;
            child.ty = xf->b * ltx + xf->d * lty + xf->ty;
            extractGlyphEdges(f, subGid, &child, depth + 1);
        } while (flags & 0x0020u); /* MORE_COMPONENTS */
    }
}

static uint32_t nextUtf8(const char **s) {
    const uint8_t *p = (const uint8_t *)(*s);
    uint8_t c = *p;
    if (c == 0) return 0;
    if (c < 0x80u) {
        *s += 1;
        return c;
    }
    if ((c & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
        *s += 2;
        return ((uint32_t)(c & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
    }
    if ((c & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
        *s += 3;
        return ((uint32_t)(c & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
    }
    if ((c & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
        *s += 4;
        return ((uint32_t)(c & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) |
               ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
    }
    *s += 1;
    return '?';
}

static void rasterizeGlyph(OSScreenID screen, int scrW, int scrH,
                           int baseX, int baselineY, int pxSize,
                           uint32_t rgba, uint16_t gid) {
    float scale = (float)pxSize / (float)gFont.unitsPerEm;
    TtfXform xf;
    xf.a = scale;
    xf.b = 0.0f;
    xf.c = 0.0f;
    xf.d = -scale;
    xf.tx = (float)baseX;
    xf.ty = (float)baselineY;

    gEdgeCount = 0;
    extractGlyphEdges(&gFont, gid, &xf, 0);
    if (gEdgeCount == 0) return;

    float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
    for (int i = 0; i < gEdgeCount; i++) {
        const TtfEdge *e = &gEdges[i];
        if (e->x0 < minX) minX = e->x0;
        if (e->x0 > maxX) maxX = e->x0;
        if (e->x1 < minX) minX = e->x1;
        if (e->x1 > maxX) maxX = e->x1;
        if (e->y0 < minY) minY = e->y0;
        if (e->y0 > maxY) maxY = e->y0;
    }

    int ix0 = (int)minX - 1;
    int ix1 = (int)maxX + 1;
    int iy0 = (int)minY - 1;
    int iy1 = (int)maxY + 1;
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 >= scrW) ix1 = scrW - 1;
    if (iy1 >= scrH) iy1 = scrH - 1;
    if (ix0 > ix1 || iy0 > iy1) return;

    uint32_t gw = (uint32_t)(ix1 - ix0 + 1);
    uint8_t rowCov[128];
    if (gw > sizeof(rowCov)) return;

    uint32_t rgb = rgba & 0xFFFFFF00u;

    for (int py = iy0; py <= iy1; py++) {
        memset(rowCov, 0, gw);
        for (int sub = 0; sub < 2; sub++) {
            float sy = (float)py + (sub == 0 ? 0.25f : 0.75f);
            int hits = 0;
            for (int i = 0; i < gEdgeCount && hits < MAX_EDGES; i++) {
                const TtfEdge *e = &gEdges[i];
                if (sy < e->y0 || sy >= e->y1) continue;
                float t = (sy - e->y0) / (e->y1 - e->y0);
                gXHits[hits] = e->x0 + t * (e->x1 - e->x0);
                gXDirs[hits] = e->dir;
                hits++;
            }
            if (hits < 2) continue;

            for (int i = 1; i < hits; i++) {
                float kx = gXHits[i];
                int8_t kd = gXDirs[i];
                int j = i - 1;
                while (j >= 0 && gXHits[j] > kx) {
                    gXHits[j + 1] = gXHits[j];
                    gXDirs[j + 1] = gXDirs[j];
                    j--;
                }
                gXHits[j + 1] = kx;
                gXDirs[j + 1] = kd;
            }

            int winding = 0;
            for (int i = 0; i < hits - 1; i++) {
                winding += gXDirs[i];
                if (winding == 0) continue;
                float sx0 = gXHits[i];
                float sx1 = gXHits[i + 1];
                int start = (int)sx0;
                int end = (int)sx1;
                if (start < ix0) start = ix0;
                if (end > ix1) end = ix1;
                for (int px = start; px <= end; px++) {
                    float a = (float)px;
                    float b = a + 1.0f;
                    float lo = (sx0 > a) ? sx0 : a;
                    float hi = (sx1 < b) ? sx1 : b;
                    if (hi > lo) {
                        uint32_t add = (uint32_t)((hi - lo) * 127.0f);
                        uint32_t idx = (uint32_t)(px - ix0);
                        uint32_t val = (uint32_t)rowCov[idx] + add;
                        rowCov[idx] = (val > 255u) ? 255u : (uint8_t)val;
                    }
                }
            }
        }

        for (uint32_t i = 0; i < gw; i++) {
            uint8_t cov = rowCov[i];
            if (cov < 16u) continue;
            uint32_t r = (((rgb >> 24) & 0xFFu) * cov) / 255u;
            uint32_t g = (((rgb >> 16) & 0xFFu) * cov) / 255u;
            uint32_t b = (((rgb >> 8) & 0xFFu) * cov) / 255u;
            OSScreenPutPixelEx(screen, (uint32_t)(ix0 + (int)i), (uint32_t)py,
                              (r << 24) | (g << 16) | (b << 8) | 0xFFu);
        }
    }
}

bool TtfOsScreen_Init(void) {
    if (gFont.valid && gEdges && gXHits && gXDirs) return true;

    if (!gEdges) gEdges = (TtfEdge *)malloc(sizeof(TtfEdge) * MAX_EDGES);
    if (!gXHits) gXHits = (float *)malloc(sizeof(float) * MAX_EDGES);
    if (!gXDirs) gXDirs = (int8_t *)malloc(sizeof(int8_t) * MAX_EDGES);
    if (!gEdges || !gXHits || !gXDirs) {
        TtfOsScreen_Deinit();
        return false;
    }

    void *ptr = NULL;
    uint32_t sz = 0;
    if (OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &ptr, &sz) && ptr && sz) {
        if (initFontFromMem(&gFont, (const uint8_t *)ptr, sz)) {
            return true;
        }
    }
    ptr = NULL;
    sz = 0;
    if (OSGetSharedData(OS_SHAREDDATATYPE_FONT_CHINESE, 0, &ptr, &sz) && ptr && sz) {
        if (initFontFromMem(&gFont, (const uint8_t *)ptr, sz)) {
            return true;
        }
    }

    TtfOsScreen_Deinit();
    return false;
}

void TtfOsScreen_Deinit(void) {
    if (gEdges) { free(gEdges); gEdges = NULL; }
    if (gXHits) { free(gXHits); gXHits = NULL; }
    if (gXDirs) { free(gXDirs); gXDirs = NULL; }
    memset(&gFont, 0, sizeof(gFont));
}

void TtfOsScreen_DrawText(OSScreenID screen, int lineIndex, uint32_t rgba, const char *utf8Text) {
    if (!utf8Text) return;
    if (!gFont.valid) {
        OSScreenPutFontEx(screen, 0, (uint32_t)lineIndex, utf8Text);
        return;
    }

    const int scrW = (screen == SCREEN_TV) ? 1280 : 854;
    const int scrH = (screen == SCREEN_TV) ? 720 : 480;
    const int pxSize = (screen == SCREEN_TV) ? 26 : 18;
    const int lineStep = (screen == SCREEN_TV) ? 36 : 24;
    const int marginX = (screen == SCREEN_TV) ? 48 : 32;
    const int topY = (screen == SCREEN_TV) ? 36 : 24;

    const float scale = (float)pxSize / (float)gFont.unitsPerEm;
    const int baselineY = topY + lineIndex * lineStep + (int)((float)gFont.ascent * scale);
    float penX = (float)marginX;
    const char *s = utf8Text;

    while (*s) {
        uint32_t cp = nextUtf8(&s);
        if (cp == 0) break;
        if (penX + pxSize >= scrW - marginX) break;

        uint16_t gid = getGlyphId(&gFont, cp);
        if (gid == 0 && cp != ' ') {
            gid = getGlyphId(&gFont, '?');
        }
        if (gid != 0) {
            if (cp != ' ') {
                rasterizeGlyph(screen, scrW, scrH, (int)penX, baselineY, pxSize, rgba, gid);
            }
            penX += (float)getAdvanceWidth(&gFont, gid) * scale;
        } else {
            penX += (float)pxSize * 0.5f;
        }
    }
}

void TtfOsScreen_Printf(int lineIndex, uint32_t rgba, const char *fmt, ...) {
    char buf[256];
    va_list va;
    va_start(va, fmt);
    vsnprintf(buf, sizeof(buf), fmt, va);
    va_end(va);

    TtfOsScreen_DrawText(SCREEN_TV, lineIndex, rgba, buf);
    TtfOsScreen_DrawText(SCREEN_DRC, lineIndex, rgba, buf);
}
