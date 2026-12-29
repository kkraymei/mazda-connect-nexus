// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Text for the HUD street strip, shared by the CarPlay and Android Auto shims.
// The HUD ECU font renders 1-byte ASCII and 2-byte UTF-8 (Latin-1 Supplement,
// Latin Extended-A/B) only. normalize_vn() folds Vietnamese 3-byte letters to
// their 2-byte/ASCII base, maps invisible marks and typographic punctuation,
// drops everything else the font lacks (CJK, emoji: an iPhone or Android phone
// set to Chinese sends "左转到 Wattle St"), then collapses and trims spaces.
// Moved here from blmjcicarplay/hud/hud_send.cpp in au-0.3.5 (unchanged).
#ifndef LIBPATCH_COMMON_HUD_TEXT_H
#define LIBPATCH_COMMON_HUD_TEXT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace hud_text {

// Map a 3-byte Vietnamese codepoint (U+1E00..U+1EFF) to its best 2-byte
// or 1-byte equivalent. Returns the replacement codepoint:
//   - cp >= 0x80   : write as 2-byte UTF-8 (composed Latin char)
//   - cp <  0x80   : write as 1-byte ASCII
//   - cp == 0      : no mapping (not a Vietnamese 3-byte char)
inline uint32_t vn_normalize_3byte_cp(uint32_t cp)
{
    switch (cp) {
    // ===== Uppercase ===========================================================
    case 0x1EA0: case 0x1EA2:                                       return 'A';        // Ạ Ả
    case 0x1EA4: case 0x1EA6: case 0x1EA8: case 0x1EAA: case 0x1EAC: return 0x00C2;     // Ấ Ầ Ẩ Ẫ Ậ -> Â
    case 0x1EAE: case 0x1EB0: case 0x1EB2: case 0x1EB4: case 0x1EB6: return 0x0102;     // Ắ Ằ Ẳ Ẵ Ặ -> Ă
    case 0x1EB8: case 0x1EBA: case 0x1EBC:                           return 'E';        // Ẹ Ẻ Ẽ
    case 0x1EBE: case 0x1EC0: case 0x1EC2: case 0x1EC4: case 0x1EC6: return 0x00CA;     // Ế Ề Ể Ễ Ệ -> Ê
    case 0x1EC8: case 0x1ECA:                                       return 'I';        // Ỉ Ị
    case 0x1ECC: case 0x1ECE:                                       return 'O';        // Ọ Ỏ
    case 0x1ED0: case 0x1ED2: case 0x1ED4: case 0x1ED6: case 0x1ED8: return 0x00D4;     // Ố Ồ Ổ Ỗ Ộ -> Ô
    case 0x1EDA: case 0x1EDC: case 0x1EDE: case 0x1EE0: case 0x1EE2: return 0x01A0;     // Ớ Ờ Ở Ỡ Ợ -> Ơ
    case 0x1EE4: case 0x1EE6:                                       return 'U';        // Ụ Ủ
    case 0x1EE8: case 0x1EEA: case 0x1EEC: case 0x1EEE: case 0x1EF0: return 0x01AF;     // Ứ Ừ Ử Ữ Ự -> Ư
    case 0x1EF2: case 0x1EF4: case 0x1EF6: case 0x1EF8:              return 'Y';        // Ỳ Ỵ Ỷ Ỹ
    // ===== Lowercase ===========================================================
    case 0x1EA1: case 0x1EA3:                                       return 'a';        // ạ ả
    case 0x1EA5: case 0x1EA7: case 0x1EA9: case 0x1EAB: case 0x1EAD: return 0x00E2;     // ấ ầ ẩ ẫ ậ -> â
    case 0x1EAF: case 0x1EB1: case 0x1EB3: case 0x1EB5: case 0x1EB7: return 0x0103;     // ắ ằ ẳ ẵ ặ -> ă
    case 0x1EB9: case 0x1EBB: case 0x1EBD:                           return 'e';        // ẹ ẻ ẽ
    case 0x1EBF: case 0x1EC1: case 0x1EC3: case 0x1EC5: case 0x1EC7: return 0x00EA;     // ế ề ể ễ ệ -> ê
    case 0x1EC9: case 0x1ECB:                                       return 'i';        // ỉ ị
    case 0x1ECD: case 0x1ECF:                                       return 'o';        // ọ ỏ
    case 0x1ED1: case 0x1ED3: case 0x1ED5: case 0x1ED7: case 0x1ED9: return 0x00F4;     // ố ồ ổ ỗ ộ -> ô
    case 0x1EDB: case 0x1EDD: case 0x1EDF: case 0x1EE1: case 0x1EE3: return 0x01A1;     // ớ ờ ở ỡ ợ -> ơ
    case 0x1EE5: case 0x1EE7:                                       return 'u';        // ụ ủ
    case 0x1EE9: case 0x1EEB: case 0x1EED: case 0x1EEF: case 0x1EF1: return 0x01B0;     // ứ ừ ử ữ ự -> ư
    case 0x1EF3: case 0x1EF5: case 0x1EF7: case 0x1EF9:              return 'y';        // ỳ ỵ ỷ ỹ
    default:                                                         return 0;          // unhandled — caller drops/skips
    }
}

// [AU] Apple's maneuver text (used for the street strip when the maneuver has no
// road name, e.g. "Use the left lane to turn left onto Wattle St") carries
// invisible Unicode format marks (bidi isolates U+2066..U+2069 around names,
// zero-width spaces, LRM/RLM) and typographic punctuation. All of these are
// 3-byte UTF-8 the HUD font lacks, so the strip showed "????". Returns:
//   -1  drop the character (invisible formatting)
//   >0  ASCII replacement
//    0  not handled here
inline int au_text_3byte_cp(uint32_t cp)
{
    if ((cp >= 0x200B && cp <= 0x200F) ||      // zero-width space/joiners, LRM, RLM
        (cp >= 0x202A && cp <= 0x202E) ||      // bidi embeddings / overrides
        (cp >= 0x2060 && cp <= 0x2069) ||      // word joiner .. bidi isolates
        cp == 0xFEFF)                          // BOM / zero-width no-break space
        return -1;
    switch (cp) {
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: return '\'';
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: return '"';
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015:
    case 0x2212:                                         return '-';
    case 0x2026:                                         return '.';   // ellipsis
    case 0x2002: case 0x2003: case 0x2007: case 0x2009: case 0x200A:
    case 0x202F: case 0x205F: case 0x3000:               return ' ';
    case 0x2192:                                         return '>';   // arrow
    case 0x2190:                                         return '<';
    default:                                             return 0;
    }
}

// Normalize UTF-8 src -> dst. 1-byte and 2-byte chars pass through unchanged.
// 3-byte Vietnamese chars are normalized to their renderable 2-byte/1-byte
// equivalent (see vn_normalize_3byte_cp). [AU] Other 3-byte and 4-byte chars
// (CJK etc., which the HUD font lacks) are dropped, then spaces are collapsed
// and trimmed. Always NUL-terminates dst.
// Returns bytes written (excluding NUL).
inline size_t normalize_vn(const char *src, char *dst, size_t dst_sz)
{
    if (!dst || dst_sz == 0) return 0;
    if (!src) { dst[0] = '\0'; return 0; }

    size_t di = 0;
    const size_t max = dst_sz - 1;  // reserve room for NUL
    const unsigned char *s = reinterpret_cast<const unsigned char *>(src);

    while (*s && di < max) {
        unsigned char c = *s;
        uint32_t cp = 0;
        size_t nb = 1;

        if ((c & 0x80) == 0) {
            // 1-byte ASCII — pass through
            dst[di++] = static_cast<char>(c);
            s++;
            continue;
        } else if ((c & 0xE0) == 0xC0 && s[1]) {
            // [AU] no-break space (U+00A0) and soft hyphen (U+00AD): plain space / drop
            if (c == 0xC2 && s[1] == 0xA0) { dst[di++] = ' '; s += 2; continue; }
            if (c == 0xC2 && s[1] == 0xAD) { s += 2; continue; }
            // 2-byte UTF-8 — pass through (HUD renders these)
            if (di + 2 > max) break;
            dst[di++] = static_cast<char>(c);
            dst[di++] = static_cast<char>(s[1]);
            s += 2;
            continue;
        } else if ((c & 0xF0) == 0xE0 && s[1] && s[2]) {
            cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
            nb = 3;
        } else if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
            cp = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) |
                 ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
            nb = 4;
        } else {
            // Invalid UTF-8 start byte — skip
            s++;
            continue;
        }

        // [AU] invisible marks / typographic punctuation first
        if (nb == 3) {
            int a = au_text_3byte_cp(cp);
            if (a < 0) { s += nb; continue; }
            if (a > 0) { dst[di++] = static_cast<char>(a); s += nb; continue; }
        }
        if (nb == 4 && cp >= 0xE0000 && cp <= 0xE007F) { s += nb; continue; }   // tag chars: invisible
        // 3-byte or 4-byte — try Vietnamese normalization
        uint32_t mapped = (nb == 3) ? vn_normalize_3byte_cp(cp) : 0;
        if (mapped < 0x80 && mapped != 0) {
            // ASCII fallback
            dst[di++] = static_cast<char>(mapped);
        } else if (mapped >= 0x80 && mapped < 0x800) {
            // 2-byte UTF-8 composed
            if (di + 2 > max) break;
            dst[di++] = static_cast<char>(0xC0 | (mapped >> 6));
            dst[di++] = static_cast<char>(0x80 | (mapped & 0x3F));
        } else {
            // [AU] No Vietnamese mapping (CJK, emoji, other symbols): the HUD font
            // has none of these. Upstream printed '?', so an iPhone set to Chinese
            // showed "???? Wattle Street" for "左转到 Wattle Street". Drop them; the
            // space/trim pass below then leaves just the Latin street name.
        }
        s += nb;
    }

    // [AU] collapse runs of spaces and trim both ends (dropped words leave gaps)
    size_t o = 0;
    for (size_t i = 0; i < di; i++) {
        if (dst[i] == ' ' && (o == 0 || dst[o - 1] == ' ')) continue;
        dst[o++] = dst[i];
    }
    while (o > 0 && dst[o - 1] == ' ') o--;
    di = o;
    dst[di] = '\0';
    return di;
}


// [AU 0.3.5] Street strip label for a road name: normalized as above; a normal
// road name gets "To " (user rule 2026-11-16, same as the CarPlay strip);
// "Unnamed Road", a name already starting with "To ", and an empty result are
// left as they are. Returns bytes written (excluding NUL).
inline size_t au_road_label(const char *src, char *dst, size_t dst_sz)
{
    if (!dst || dst_sz == 0) return 0;
    char tmp[256];
    size_t n = normalize_vn(src, tmp, sizeof(tmp));
    if (n == 0 || strcmp(tmp, "Unnamed Road") == 0 || strncmp(tmp, "To ", 3) == 0) {
        size_t c = n < dst_sz - 1 ? n : dst_sz - 1;
        memcpy(dst, tmp, c);
        dst[c] = '\0';
        return c;
    }
    size_t c = 0;
    const char *pre = "To ";
    while (*pre && c < dst_sz - 1) dst[c++] = *pre++;
    for (size_t i = 0; i < n && c < dst_sz - 1; ++i) {
        // never cut a UTF-8 sequence in half
        unsigned char ch = static_cast<unsigned char>(tmp[i]);
        if ((ch & 0xE0) == 0xC0 && c + 2 > dst_sz - 1) break;
        dst[c++] = tmp[i];
    }
    dst[c] = '\0';
    return c;
}

}  // namespace hud_text

#endif  // LIBPATCH_COMMON_HUD_TEXT_H
