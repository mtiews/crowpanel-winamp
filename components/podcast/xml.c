#include "xml.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *xml_find(const char *s, const char *end, const char *needle)
{
    const size_t n = strlen(needle);
    if (n == 0) {
        return s;
    }
    for (; s && s + n <= end; s++) {
        s = memchr(s, needle[0], (size_t)(end - s));
        if (!s || s + n > end) {
            return NULL;
        }
        if (memcmp(s, needle, n) == 0) {
            return s;
        }
    }
    return NULL;
}

static bool name_ends(char c)
{
    return c == '>' || c == '/' || isspace((unsigned char)c);
}

const char *xml_find_tag(const char *s, const char *end, const char *name)
{
    const size_t n = strlen(name);
    while ((s = xml_find(s, end, "<")) != NULL) {
        if (s + 1 + n < end && strncmp(s + 1, name, n) == 0 && name_ends(s[1 + n])) {
            return s;
        }
        s++;
    }
    return NULL;
}

const char *xml_tag_end(const char *tag, const char *end)
{
    /* Attribute values may contain '>' only when quoted */
    char quote = 0;
    for (const char *p = tag; p < end; p++) {
        if (quote) {
            if (*p == quote) {
                quote = 0;
            }
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '>') {
            return p;
        }
    }
    return NULL;
}

static size_t utf8_put(uint32_t cp, char *out, size_t room)
{
    if (cp < 0x80 && room >= 1) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800 && room >= 2) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000 && room >= 3) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    if (cp < 0x110000 && room >= 4) {
        out[0] = (char)(0xf0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[3] = (char)(0x80 | (cp & 0x3f));
        return 4;
    }
    return 0;
}

void xml_decode(const char *in, size_t len, char *out, size_t size)
{
    static const struct {
        const char *name;
        char c;
    } named[] = { { "amp;", '&' }, { "lt;", '<' }, { "gt;", '>' }, { "quot;", '"' }, { "apos;", '\'' } };

    if (size == 0) {
        return;
    }
    const char *end = in + len;
    size_t o = 0;
    bool space = false;
    while (in < end && o + 1 < size) {
        char c = *in;
        if (isspace((unsigned char)c)) {
            space = o > 0;      /* collapse, drop leading */
            in++;
            continue;
        }
        if (space) {
            out[o++] = ' ';
            space = false;
            if (o + 1 >= size) {
                break;
            }
        }
        if (c == '&') {
            const char *semi = memchr(in, ';', (size_t)(end - in) < 12 ? (size_t)(end - in) : 12);
            if (semi && in[1] == '#') {
                const bool hex = in[2] == 'x' || in[2] == 'X';
                const uint32_t cp = (uint32_t)strtoul(in + (hex ? 3 : 2), NULL, hex ? 16 : 10);
                const size_t n = utf8_put(cp ? cp : '?', out + o, size - 1 - o);
                if (n == 0) {
                    break;
                }
                o += n;
                in = semi + 1;
                continue;
            }
            bool done = false;
            for (size_t i = 0; semi && i < sizeof(named) / sizeof(named[0]); i++) {
                const size_t n = strlen(named[i].name);
                if ((size_t)(end - in - 1) >= n && strncmp(in + 1, named[i].name, n) == 0) {
                    out[o++] = named[i].c;
                    in += 1 + n;
                    done = true;
                    break;
                }
            }
            if (done) {
                continue;
            }
        }
        out[o++] = c;
        in++;
    }
    out[o] = '\0';
}

bool xml_text(const char *s, const char *end, const char *name, char *out, size_t size)
{
    const char *tag = xml_find_tag(s, end, name);
    if (!tag) {
        return false;
    }
    const char *gt = xml_tag_end(tag, end);
    if (!gt) {
        return false;
    }
    if (gt[-1] == '/') {        /* <name/> */
        if (size) {
            out[0] = '\0';
        }
        return true;
    }
    const char *text = gt + 1;
    char close[48] = "</";
    strlcat(close, name, sizeof(close));
    const char *stop = xml_find(text, end, close);
    if (!stop) {
        return false;
    }
    /* Skip leading whitespace, then unwrap CDATA */
    while (text < stop && isspace((unsigned char)*text)) {
        text++;
    }
    if ((size_t)(stop - text) >= 12 && strncmp(text, "<![CDATA[", 9) == 0) {
        const char *cend = xml_find(text + 9, stop, "]]>");
        if (cend) {
            /* CDATA is literal: no entities, but collapse whitespace */
            char *tmp = malloc((size_t)(cend - text - 9) + 1);
            if (tmp) {
                size_t o = 0;
                for (const char *p = text + 9; p < cend; p++) {
                    tmp[o++] = *p == '&' ? '\x01' : *p;     /* keep '&' out of the decoder */
                }
                xml_decode(tmp, o, out, size);
                for (char *p = out; *p; p++) {
                    if (*p == '\x01') {
                        *p = '&';
                    }
                }
                free(tmp);
                return true;
            }
        }
    }
    xml_decode(text, (size_t)(stop - text), out, size);
    return true;
}

bool xml_attr(const char *tag, const char *tag_end, const char *name, char *out, size_t size)
{
    const size_t n = strlen(name);
    const char *p = tag + 1;
    while (p < tag_end && !isspace((unsigned char)*p)) {    /* skip the element name */
        p++;
    }
    while (p < tag_end) {
        while (p < tag_end && isspace((unsigned char)*p)) {
            p++;
        }
        const char *an = p;
        while (p < tag_end && *p != '=' && !isspace((unsigned char)*p) && *p != '>' && *p != '/') {
            p++;
        }
        const size_t an_len = (size_t)(p - an);
        while (p < tag_end && isspace((unsigned char)*p)) {
            p++;
        }
        if (p >= tag_end || *p != '=') {
            if (an_len == 0) {
                p++;
            }
            continue;
        }
        p++;
        while (p < tag_end && isspace((unsigned char)*p)) {
            p++;
        }
        if (p >= tag_end || (*p != '"' && *p != '\'')) {
            continue;
        }
        const char quote = *p++;
        const char *val = p;
        while (p < tag_end && *p != quote) {
            p++;
        }
        if (an_len == n && strncasecmp(an, name, n) == 0) {
            xml_decode(val, (size_t)(p - val), out, size);
            return true;
        }
        p++;
    }
    return false;
}

void xml_escape(const char *in, char *out, size_t size)
{
    size_t o = 0;
    for (; *in && o + 7 < size; in++) {
        const char *rep = *in == '&' ? "&amp;" : *in == '<' ? "&lt;" : *in == '>' ? "&gt;" :
                          *in == '"' ? "&quot;" : NULL;
        if (rep) {
            const size_t n = strlen(rep);
            memcpy(out + o, rep, n);
            o += n;
        } else {
            out[o++] = *in;
        }
    }
    if (size) {
        out[o] = '\0';
    }
}
