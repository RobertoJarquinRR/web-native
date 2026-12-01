/*
 * token_color.c - colour grammar for blob v10 runtime token values.
 *
 * Mirrors the declared-colour grammar the frontend accepts for class rules:
 * #rgb/#rgba/#rrggbb/#rrggbbaa, rgb()/rgba() with comma or space/slash
 * arguments, the 147 CSS3 names, rebeccapurple, transparent and currentColor.
 * hsl()/hwb()/lab() stay out until a caller needs them; the compile-time
 * resolution already normalized those before they reached the blob.
 */
#include <ctype.h>
#include <math.h>
#include <string.h>

#include "token_internal.h"

/* -------------------------------------------------------------- colours */

typedef struct {
    const char *name;
    uint32_t argb;
} WnNamedColor;

static const WnNamedColor kNamedColors[] = {
    {"aliceblue", 0xFFF0F8FFu},
    {"antiquewhite", 0xFFFAEBD7u},
    {"aqua", 0xFF00FFFFu},
    {"aquamarine", 0xFF7FFFD4u},
    {"azure", 0xFFF0FFFFu},
    {"beige", 0xFFF5F5DCu},
    {"bisque", 0xFFFFE4C4u},
    {"black", 0xFF000000u},
    {"blanchedalmond", 0xFFFFEBCDu},
    {"blue", 0xFF0000FFu},
    {"blueviolet", 0xFF8A2BE2u},
    {"brown", 0xFFA52A2Au},
    {"burlywood", 0xFFDEB887u},
    {"cadetblue", 0xFF5F9EA0u},
    {"chartreuse", 0xFF7FFF00u},
    {"chocolate", 0xFFD2691Eu},
    {"coral", 0xFFFF7F50u},
    {"cornflowerblue", 0xFF6495EDu},
    {"cornsilk", 0xFFFFF8DCu},
    {"crimson", 0xFFDC143Cu},
    {"cyan", 0xFF00FFFFu},
    {"darkblue", 0xFF00008Bu},
    {"darkcyan", 0xFF008B8Bu},
    {"darkgoldenrod", 0xFFB8860Bu},
    {"darkgray", 0xFFA9A9A9u},
    {"darkgreen", 0xFF006400u},
    {"darkgrey", 0xFFA9A9A9u},
    {"darkkhaki", 0xFFBDB76Bu},
    {"darkmagenta", 0xFF8B008Bu},
    {"darkolivegreen", 0xFF556B2Fu},
    {"darkorange", 0xFFFF8C00u},
    {"darkorchid", 0xFF9932CCu},
    {"darkred", 0xFF8B0000u},
    {"darksalmon", 0xFFE9967Au},
    {"darkseagreen", 0xFF8FBC8Fu},
    {"darkslateblue", 0xFF483D8Bu},
    {"darkslategray", 0xFF2F4F4Fu},
    {"darkslategrey", 0xFF2F4F4Fu},
    {"darkturquoise", 0xFF00CED1u},
    {"darkviolet", 0xFF9400D3u},
    {"deeppink", 0xFFFF1493u},
    {"deepskyblue", 0xFF00BFFFu},
    {"dimgray", 0xFF696969u},
    {"dimgrey", 0xFF696969u},
    {"dodgerblue", 0xFF1E90FFu},
    {"firebrick", 0xFFB22222u},
    {"floralwhite", 0xFFFFFAF0u},
    {"forestgreen", 0xFF228B22u},
    {"fuchsia", 0xFFFF00FFu},
    {"gainsboro", 0xFFDCDCDCu},
    {"ghostwhite", 0xFFF8F8FFu},
    {"gold", 0xFFFFD700u},
    {"goldenrod", 0xFFDAA520u},
    {"gray", 0xFF808080u},
    {"green", 0xFF008000u},
    {"greenyellow", 0xFFADFF2Fu},
    {"grey", 0xFF808080u},
    {"honeydew", 0xFFF0FFF0u},
    {"hotpink", 0xFFFF69B4u},
    {"indianred", 0xFFCD5C5Cu},
    {"indigo", 0xFF4B0082u},
    {"ivory", 0xFFFFFFF0u},
    {"khaki", 0xFFF0E68Cu},
    {"lavender", 0xFFE6E6FAu},
    {"lavenderblush", 0xFFFFF0F5u},
    {"lawngreen", 0xFF7CFC00u},
    {"lemonchiffon", 0xFFFFFACDu},
    {"lightblue", 0xFFADD8E6u},
    {"lightcoral", 0xFFF08080u},
    {"lightcyan", 0xFFE0FFFFu},
    {"lightgoldenrodyellow", 0xFFFAFAD2u},
    {"lightgray", 0xFFD3D3D3u},
    {"lightgreen", 0xFF90EE90u},
    {"lightgrey", 0xFFD3D3D3u},
    {"lightpink", 0xFFFFB6C1u},
    {"lightsalmon", 0xFFFFA07Au},
    {"lightseagreen", 0xFF20B2AAu},
    {"lightskyblue", 0xFF87CEFAu},
    {"lightslategray", 0xFF778899u},
    {"lightslategrey", 0xFF778899u},
    {"lightsteelblue", 0xFFB0C4DEu},
    {"lightyellow", 0xFFFFFFE0u},
    {"lime", 0xFF00FF00u},
    {"limegreen", 0xFF32CD32u},
    {"linen", 0xFFFAF0E6u},
    {"magenta", 0xFFFF00FFu},
    {"maroon", 0xFF800000u},
    {"mediumaquamarine", 0xFF66CDAAu},
    {"mediumblue", 0xFF0000CDu},
    {"mediumorchid", 0xFFBA55D3u},
    {"mediumpurple", 0xFF9370DBu},
    {"mediumseagreen", 0xFF3CB371u},
    {"mediumslateblue", 0xFF7B68EEu},
    {"mediumspringgreen", 0xFF00FA9Au},
    {"mediumturquoise", 0xFF48D1CCu},
    {"mediumvioletred", 0xFFC71585u},
    {"midnightblue", 0xFF191970u},
    {"mintcream", 0xFFF5FFFAu},
    {"mistyrose", 0xFFFFE4E1u},
    {"moccasin", 0xFFFFE4B5u},
    {"navajowhite", 0xFFFFDEADu},
    {"navy", 0xFF000080u},
    {"oldlace", 0xFFFDF5E6u},
    {"olive", 0xFF808000u},
    {"olivedrab", 0xFF6B8E23u},
    {"orange", 0xFFFFA500u},
    {"orangered", 0xFFFF4500u},
    {"orchid", 0xFFDA70D6u},
    {"palegoldenrod", 0xFFEEE8AAu},
    {"palegreen", 0xFF98FB98u},
    {"paleturquoise", 0xFFAFEEEEu},
    {"palevioletred", 0xFFDB7093u},
    {"papayawhip", 0xFFFFEFD5u},
    {"peachpuff", 0xFFFFDAB9u},
    {"peru", 0xFFCD853Fu},
    {"pink", 0xFFFFC0CBu},
    {"plum", 0xFFDDA0DDu},
    {"powderblue", 0xFFB0E0E6u},
    {"purple", 0xFF800080u},
    {"red", 0xFFFF0000u},
    {"rosybrown", 0xFFBC8F8Fu},
    {"royalblue", 0xFF4169E1u},
    {"saddlebrown", 0xFF8B4513u},
    {"salmon", 0xFFFA8072u},
    {"sandybrown", 0xFFF4A460u},
    {"seagreen", 0xFF2E8B57u},
    {"seashell", 0xFFFFF5EEu},
    {"sienna", 0xFFA0522Du},
    {"silver", 0xFFC0C0C0u},
    {"skyblue", 0xFF87CEEBu},
    {"slateblue", 0xFF6A5ACDu},
    {"slategray", 0xFF708090u},
    {"slategrey", 0xFF708090u},
    {"snow", 0xFFFFFAFAu},
    {"springgreen", 0xFF00FF7Fu},
    {"steelblue", 0xFF4682B4u},
    {"tan", 0xFFD2B48Cu},
    {"teal", 0xFF008080u},
    {"thistle", 0xFFD8BFD8u},
    {"tomato", 0xFFFF6347u},
    {"turquoise", 0xFF40E0D0u},
    {"violet", 0xFFEE82EEu},
    {"wheat", 0xFFF5DEB3u},
    {"white", 0xFFFFFFFFu},
    {"whitesmoke", 0xFFF5F5F5u},
    {"yellow", 0xFFFFFF00u},
    {"yellowgreen", 0xFF9ACD32u}
};

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex_color(const char *text, size_t length, uint32_t *out)
{
    uint32_t digits[8];
    size_t i;
    size_t count = length - 1u;
    unsigned int r;
    unsigned int g;
    unsigned int b;
    unsigned int a = 255u;
    if (count != 3u && count != 4u && count != 6u && count != 8u) {
        return 0;
    }
    for (i = 0; i < count; ++i) {
        int value = hex_value(text[i + 1u]);
        if (value < 0) {
            return 0;
        }
        digits[i] = (uint32_t)value;
    }
    if (count <= 4u) {
        r = digits[0] * 17u;
        g = digits[1] * 17u;
        b = digits[2] * 17u;
        if (count == 4u) {
            a = digits[3] * 17u;
        }
    } else {
        r = digits[0] * 16u + digits[1];
        g = digits[2] * 16u + digits[3];
        b = digits[4] * 16u + digits[5];
        if (count == 8u) {
            a = digits[6] * 16u + digits[7];
        }
    }
    *out = (a << 24) | (r << 16) | (g << 8) | b;
    return 1;
}

static int named_color(const char *text, size_t length, uint32_t *out)
{
    size_t i;
    for (i = 0; i < sizeof(kNamedColors) / sizeof(kNamedColors[0]); ++i) {
        if (wn_token_span_ieq(text, length, kNamedColors[i].name)) {
            *out = kNamedColors[i].argb;
            return 1;
        }
    }
    return 0;
}

/* Splits the body of rgb()/rgba() on commas, slashes and whitespace. */
static int color_arguments(const char *text, size_t length, const char *parts[4],
                           size_t sizes[4])
{
    size_t i = 0u;
    int count = 0;
    while (i < length) {
        size_t start;
        while (i < length && (text[i] == ',' || text[i] == '/' ||
                              isspace((unsigned char)text[i]))) {
            i += 1u;
        }
        if (i >= length) {
            break;
        }
        start = i;
        while (i < length && text[i] != ',' && text[i] != '/' &&
               !isspace((unsigned char)text[i])) {
            i += 1u;
        }
        if (count == 4) {
            return 0;
        }
        parts[count] = text + start;
        sizes[count] = i - start;
        count += 1;
    }
    return count == 3 || count == 4 ? count : 0;
}

static int color_channel(const char *text, size_t length, double *out)
{
    double value;
    if (length > 0u && text[length - 1u] == '%') {
        if (!wn_token_number(text, length - 1u, &value)) {
            return 0;
        }
        *out = value * 255.0 / 100.0;
    } else if (!wn_token_number(text, length, &value)) {
        return 0;
    } else {
        *out = value;
    }
    return 1;
}

static int color_alpha(const char *text, size_t length, double *out)
{
    double value;
    if (length > 0u && text[length - 1u] == '%') {
        if (!wn_token_number(text, length - 1u, &value)) {
            return 0;
        }
        value /= 100.0;
    } else if (!wn_token_number(text, length, &value)) {
        return 0;
    }
    if (value < 0.0) value = 0.0;
    if (value > 1.0) value = 1.0;
    *out = value;
    return 1;
}

static unsigned int color_byte(double channel)
{
    double value = floor(channel + 0.5);
    if (value < 0.0) return 0u;
    if (value > 255.0) return 255u;
    return (unsigned int)value;
}

static int parse_rgb_function(const char *text, size_t length, uint32_t *out)
{
    const char *parts[4];
    size_t sizes[4];
    double channels[3];
    double alpha = 1.0;
    int count;
    int i;
    size_t body = 0u;
    if (length > 4u && wn_token_span_ieq(text, 4u, "rgba")) {
        body = 4u;
    } else if (length > 3u && wn_token_span_ieq(text, 3u, "rgb")) {
        body = 3u;
    } else {
        return 0;
    }
    if (body == 0u || text[body] != '(' || text[length - 1u] != ')') {
        return 0;
    }
    count = color_arguments(text + body + 1u, length - body - 2u, parts, sizes);
    if (count == 0) {
        return 0;
    }
    for (i = 0; i < 3; ++i) {
        if (!color_channel(parts[i], sizes[i], &channels[i])) {
            return 0;
        }
    }
    if (count == 4 && !color_alpha(parts[3], sizes[3], &alpha)) {
        return 0;
    }
    *out = (color_byte(alpha * 255.0) << 24) |
           (color_byte(channels[0]) << 16) |
           (color_byte(channels[1]) << 8) |
           color_byte(channels[2]);
    return 1;
}

/* 1 when the value is a colour; currentColor reports current = 1 and argb 0. */
int wn_token_parse_color(const char *text, size_t length, uint32_t *argb,
                         int *current)
{
    *current = 0;
    if (length == 0u) {
        return 0;
    }
    if (wn_token_span_ieq(text, length, "currentcolor")) {
        *current = 1;
        *argb = 0u;
        return 1;
    }
    if (wn_token_span_ieq(text, length, "transparent")) {
        *argb = 0u;
        return 1;
    }
    if (text[0] == '#' && parse_hex_color(text, length, argb)) {
        return 1;
    }
    if ((length > 4u || (length > 3u && text[3] == '(')) &&
        parse_rgb_function(text, length, argb)) {
        return 1;
    }
    return named_color(text, length, argb);
}

