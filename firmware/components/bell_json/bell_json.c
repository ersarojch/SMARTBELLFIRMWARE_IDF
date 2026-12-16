#include "bell_json.h"

#include <limits.h>
#include <pthread.h>
#include <string.h>

#include "bell_config.h"

enum { JSON_FRACTIONAL_TOKEN = 1 << 16 };
static pthread_mutex_t parser_mutex = PTHREAD_MUTEX_INITIALIZER;

static bool is_digit(char byte)
{
    return byte >= '0' && byte <= '9';
}

static bool is_hex(char byte)
{
    return is_digit(byte) || (byte >= 'a' && byte <= 'f') || (byte >= 'A' && byte <= 'F');
}

static size_t utf8_length(const char *text, size_t remaining)
{
    unsigned char first = text[0];
    size_t count;
    if (first >= 0xc2 && first <= 0xdf) {
        count = 2;
    } else if (first >= 0xe0 && first <= 0xef) {
        count = 3;
    } else if (first >= 0xf0 && first <= 0xf4) {
        count = 4;
    } else {
        return 0;
    }
    if (remaining < count) {
        return 0;
    }
    unsigned char second = text[1];
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
        (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) {
        return 0;
    }
    for (size_t i = 1; i < count; ++i) {
        if (((unsigned char)text[i] & 0xc0) != 0x80) {
            return 0;
        }
    }
    return count;
}

static const char *after_string(const char *pos, const char *end)
{
    while (++pos < end) {
        unsigned char byte = *pos;
        if (byte == '"') {
            return pos + 1;
        }
        if (byte < 0x20) {
            return NULL;
        }
        if (byte >= 0x80) {
            size_t count = utf8_length(pos, end - pos);
            if (count == 0) {
                return NULL;
            }
            pos += count - 1;
        } else if (byte == '\\') {
            if (++pos == end || *pos == '\0') {
                return NULL;
            }
            if (*pos == 'u') {
                // U+0000 would truncate cJSON's C strings, including command names and keys.
                if (end - pos < 5 || !is_hex(pos[1]) || !is_hex(pos[2]) ||
                    !is_hex(pos[3]) || !is_hex(pos[4]) || memcmp(pos + 1, "0000", 4) == 0) {
                    return NULL;
                }
                pos += 4;
            } else if (strchr("\"\\/bfnrt", *pos) == NULL) {
                return NULL;
            }
        }
    }
    return NULL;
}

static const char *after_digits(const char *pos, const char *end)
{
    while (pos < end && is_digit(*pos)) {
        ++pos;
    }
    return pos;
}

static const char *after_number(const char *pos, const char *end, bool *fractional)
{
    if (*pos == '-') {
        ++pos;
    }
    if (pos == end || !is_digit(*pos)) {
        return NULL;
    }
    if (*pos == '0') {
        ++pos;
        if (pos < end && is_digit(*pos)) {
            return NULL;
        }
    } else {
        pos = after_digits(pos, end);
    }
    if (pos < end && *pos == '.') {
        *fractional = true;
        const char *first = ++pos;
        pos = after_digits(first, end);
        if (first == pos) {
            return NULL;
        }
    }
    if (pos < end && (*pos == 'e' || *pos == 'E')) {
        *fractional = true;
        ++pos;
        if (pos < end && (*pos == '-' || *pos == '+')) {
            ++pos;
        }
        const char *first = pos;
        pos = after_digits(first, end);
        if (first == pos) {
            return NULL;
        }
    }
    return pos;
}

static bool check_tokens(const char *text, size_t length, unsigned char *fractional_tokens)
{
    const char *pos = text;
    const char *end = text + length;
    size_t number = 0;
    unsigned depth = 0;

    // Check lexical rules and depth here. cJSON validates the array and object structure.
    while (pos < end) {
        char byte = *pos;
        if (byte == '"') {
            pos = after_string(pos, end);
            if (pos == NULL) {
                return false;
            }
            continue;
        }
        if (is_digit(byte) || byte == '-') {
            bool fractional = false;
            pos = after_number(pos, end, &fractional);
            if (pos == NULL) {
                return false;
            }
            if (fractional) {
                fractional_tokens[number / 8] |= 1U << (number % 8);
            }
            ++number;
            continue;
        }
        if (byte == '{' || byte == '[') {
            if (++depth > BELL_JSON_MAX_NESTING) {
                return false;
            }
        } else if (byte == '}' || byte == ']') {
            if (depth == 0) {
                return false;
            }
            --depth;
        } else if (((unsigned char)byte < 0x20 && byte != '\t' && byte != '\r' && byte != '\n') ||
                   (unsigned char)byte >= 0x80) {
            return false;
        }
        ++pos;
    }
    return depth == 0;
}

static void tag_fractional_numbers(cJSON *item, const unsigned char *tokens, size_t *number)
{
    for (; item != NULL; item = item->next) {
        if (cJSON_IsNumber(item)) {
            if (tokens[*number / 8] & (1U << (*number % 8))) {
                // cJSON reserves the low type byte and its two ownership flags.
                item->type |= JSON_FRACTIONAL_TOKEN;
            }
            ++*number;
        } else if (item->child != NULL) {
            tag_fractional_numbers(item->child, tokens, number);
        }
    }
}

cJSON *bell_json_parse(const char *text, size_t length)
{
    if (text == NULL || length == 0 || length > BELL_BLE_MAX_JSON_BYTES) {
        return NULL;
    }
    unsigned char fractional_tokens[(BELL_BLE_MAX_JSON_BYTES + 7) / 8] = {0};
    if (!check_tokens(text, length, fractional_tokens) || pthread_mutex_lock(&parser_mutex) != 0) {
        return NULL;
    }
    // The bundled parser updates shared error state even with a caller-supplied end pointer.
    const char *end = NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(text, length, &end, false);
    pthread_mutex_unlock(&parser_mutex);
    if (root != NULL) {
        const char *limit = text + length;
        while (end < limit && (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r')) {
            ++end;
        }
        if (end != limit) {
            cJSON_Delete(root);
            return NULL;
        }
        size_t number = 0;
        tag_fractional_numbers(root, fractional_tokens, &number);
    }
    return root;
}

bool bell_json_is_int(const cJSON *value)
{
    return cJSON_IsNumber(value) && !(value->type & JSON_FRACTIONAL_TOKEN) &&
           value->valuedouble >= INT_MIN && value->valuedouble <= INT_MAX &&
           value->valuedouble == value->valueint;
}

bool bell_json_find_field(const cJSON *object, const char *key, const cJSON **value)
{
    *value = NULL;
    for (const cJSON *item = object->child; item != NULL; item = item->next) {
        if (strcmp(item->string, key) == 0) {
            if (*value != NULL) {
                return false;
            }
            *value = item;
        }
    }
    return true;
}
