#include "manifest.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct parser {
    const char *cursor;
    const char *end;
    unsigned line;
};

static int error(const struct parser *parser, const char *message)
{
    fprintf(stderr, "gem.scm:%u: %s\n", parser->line, message);
    return -1;
}

static bool space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void skip(struct parser *parser)
{
    while (parser->cursor < parser->end) {
        char c = *parser->cursor;
        if (c == ';') {
            while (parser->cursor < parser->end && *parser->cursor != '\n')
                ++parser->cursor;
        } else if (space(c)) {
            if (c == '\n')
                ++parser->line;
            ++parser->cursor;
        } else {
            break;
        }
    }
}

static bool take(struct parser *parser, char c)
{
    skip(parser);
    if (parser->cursor == parser->end || *parser->cursor != c)
        return false;
    ++parser->cursor;
    return true;
}

static bool lower(char c)
{
    return c >= 'a' && c <= 'z';
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool symbol(struct parser *parser, char out[16])
{
    skip(parser);
    size_t size = 0;
    while (parser->cursor < parser->end && (lower(*parser->cursor) || *parser->cursor == '-')) {
        if (size == 15)
            return false;
        out[size++] = *parser->cursor++;
    }
    out[size] = '\0';
    return size != 0 && parser->cursor < parser->end &&
           (space(*parser->cursor) || *parser->cursor == ')' || *parser->cursor == ';');
}

static bool string(struct parser *parser, char out[GEM_TEXT_LIMIT])
{
    if (!take(parser, '"'))
        return false;
    size_t size = 0;
    while (parser->cursor < parser->end) {
        unsigned char c = (unsigned char)*parser->cursor++;
        if (c == '"') {
            out[size] = '\0';
            return size != 0;
        }
        if (c == '\\') {
            if (parser->cursor == parser->end)
                return false;
            c = (unsigned char)*parser->cursor++;
            if (c != '"' && c != '\\')
                return false;
        }
        if (c < 32 || c == 127 || size == GEM_TEXT_LIMIT - 1)
            return false;
        out[size++] = (char)c;
    }
    return false;
}

static bool identifier(const char *text, bool dotted)
{
    size_t size = strlen(text);
    if (!size || size > 127 || !(lower(text[0]) || digit(text[0])))
        return false;
    bool dot = false;
    for (size_t i = 0; i < size; ++i) {
        char c = text[i];
        if (c == '.' && dotted && i > 0 && i + 1 < size && text[i - 1] != '.') {
            dot = true;
        } else if (!(lower(c) || digit(c) || c == '-' || c == '_')) {
            return false;
        }
    }
    return !dotted || dot;
}

static bool version_string(const char *text)
{
    for (const char *p = text; *p; ++p)
        if (!(digit(*p) || lower(*p) || (*p >= 'A' && *p <= 'Z') ||
              *p == '.' || *p == '-' || *p == '+'))
            return false;
    return digit(*text);
}

static bool entry_path(const char *path)
{
    /* Only normalized, relative paths may name executable entry points. */
    while (*path) {
        size_t length = strcspn(path, "/");
        if (!length || (length == 1 && path[0] == '.') ||
            (length == 2 && path[0] == '.' && path[1] == '.'))
            return false;
        for (size_t i = 0; i < length; ++i) {
            char c = path[i];
            if (!(lower(c) || digit(c) || (c >= 'A' && c <= 'Z') ||
                  c == '_' || c == '-' || c == '.'))
                return false;
        }
        path += length;
        if (!*path)
            return true;
        ++path;
    }
    return false;
}

static int entry(struct parser *parser, struct gem_manifest *manifest)
{
    if (manifest->count == GEM_ENTRIES)
        return error(parser, "too many entries");
    struct gem_entry *value = &manifest->entries[manifest->count];
    if (!string(parser, value->name) || !identifier(value->name, false) ||
        !string(parser, value->path) || !entry_path(value->path))
        return error(parser, "expected a valid entry name and relative executable path");
    for (size_t i = 0; i < manifest->count; ++i)
        if (!strcmp(manifest->entries[i].name, value->name))
            return error(parser, "duplicate entry name");
    ++manifest->count;
    return 0;
}

int gem_parse_manifest(const char *data, size_t size, struct gem_manifest *manifest)
{
    struct parser parser = {data, data + size, 1};
    char field[16];
    if (!size || size > GEM_MANIFEST_LIMIT || memchr(data, '\0', size))
        return error(&parser, "invalid manifest size or embedded NUL");
    if (!take(&parser, '(') || !symbol(&parser, field) || strcmp(field, "gem"))
        return error(&parser, "expected a gem form");

    *manifest = (struct gem_manifest){0};
    bool format = false;
    while (!take(&parser, ')')) {
        if (!take(&parser, '(') || !symbol(&parser, field))
            return error(&parser, "expected a manifest field");
        if (!strcmp(field, "format")) {
            if (format || !take(&parser, '1'))
                return error(&parser, "expected one format field with version 1");
            format = true;
        } else if (!strcmp(field, "entry")) {
            if (entry(&parser, manifest) < 0)
                return -1;
        } else {
            char *value;
            if (!strcmp(field, "id"))
                value = manifest->id;
            else if (!strcmp(field, "version"))
                value = manifest->version;
            else if (!strcmp(field, "name"))
                value = manifest->name;
            else
                return error(&parser, "unknown manifest field");
            if (*value || !string(&parser, value))
                return error(&parser, "duplicate field or invalid string value");
        }
        if (!take(&parser, ')'))
            return error(&parser, "expected end of field");
    }
    skip(&parser);
    if (parser.cursor != parser.end)
        return error(&parser, "unexpected data after gem form");
    if (!format)
        return error(&parser, "missing format version");
    if (!identifier(manifest->id, true) || !version_string(manifest->version) ||
        !manifest->name[0] || !manifest->count)
        return error(&parser, "expected a dotted app ID, version, name, and one or more entries");
    return 0;
}
