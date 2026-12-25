/*
 * Minimal XML helpers for RSS and OPML: find elements and attributes in a text range.
 * No validation, no namespaces resolution - names are matched literally (e.g. "itunes:duration").
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* First occurrence of @p needle in [s, end), NULL if none */
const char *xml_find(const char *s, const char *end, const char *needle);

/* Start ('<') of the first element @p name in [s, end), NULL if none */
const char *xml_find_tag(const char *s, const char *end, const char *name);

/* End ('>') of the start tag beginning at @p tag, NULL if cut off */
const char *xml_tag_end(const char *tag, const char *end);

/* Text content of the first element @p name in [s, end): CDATA unwrapped, entities decoded,
 * whitespace collapsed. False if there is no such element. */
bool xml_text(const char *s, const char *end, const char *name, char *out, size_t size);

/* Attribute @p name (case-insensitive) of the start tag [tag, tag_end], entities decoded */
bool xml_attr(const char *tag, const char *tag_end, const char *name, char *out, size_t size);

/* Decode entities and collapse whitespace of [in, in + len) */
void xml_decode(const char *in, size_t len, char *out, size_t size);

/* Escape text for an attribute value */
void xml_escape(const char *in, char *out, size_t size);
