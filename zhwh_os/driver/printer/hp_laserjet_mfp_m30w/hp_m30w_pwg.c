#include "hp_m30w_pwg.h"
#include "font8x8.h"
#include "string.h"

#define PWG_HEADER_BYTES 1796u
#define PWG_PREFIX_BYTES (4u + PWG_HEADER_BYTES)
#define PWG_MAX_COLUMNS 72u
#define PWG_MAX_LINES 80u
/* The M30w advertises PWG raster type sgray_8, not black_1.  A 600 dpi A4
 * row is therefore one byte per pixel (4961 bytes), plus PackBits overhead. */
#define PWG_MAX_ROW_BYTES 5000u
#define PWG_ENCODED_BYTES 5050u
#define PWG_SEND_BATCH 8192u

struct pwg_workspace {
    uint8_t prefix[PWG_PREFIX_BYTES];
    uint8_t layout[PWG_MAX_COLUMNS * PWG_MAX_LINES];
    uint8_t row[PWG_MAX_ROW_BYTES];
    uint8_t previous[PWG_MAX_ROW_BYTES];
    uint8_t encoded[PWG_ENCODED_BYTES];
    uint8_t batch[PWG_SEND_BATCH];
    uint32_t width;
    uint32_t height;
    uint32_t row_bytes;
    uint32_t dpi;
    uint32_t scale;
    uint32_t columns;
    uint32_t lines;
    uint32_t row_data_length;
    uint8_t prepared;
};

static struct pwg_workspace pwg;

static void put_be32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)value;
}

static void header_u32(uint8_t *header, uint32_t offset, uint32_t value)
{
    if (offset + 4u <= PWG_HEADER_BYTES)
        put_be32(header + offset, value);
}

static void header_text(uint8_t *header, uint32_t offset,
                        uint32_t capacity, const char *text)
{
    uint32_t i = 0;
    if (offset >= PWG_HEADER_BYTES)
        return;
    while (text[i] && i + 1u < capacity && offset + i < PWG_HEADER_BYTES) {
        header[offset + i] = (uint8_t)text[i];
        ++i;
    }
}

/* cups_page_header2_t serialized in network byte order, as required by PWG
 * Raster.  Only standardized PWG fields are populated. */
static void build_page_header(void)
{
    uint8_t *header = pwg.prefix + 4;
    uint32_t page_width_points = 595u;
    uint32_t page_height_points = 842u;

    memset(pwg.prefix, 0, sizeof(pwg.prefix));
    pwg.prefix[0] = 'R';
    pwg.prefix[1] = 'a';
    pwg.prefix[2] = 'S';
    pwg.prefix[3] = '2';

    header_text(header, 0, 64, "PwgRaster");       /* MediaClass */
    header_text(header, 128, 64, "stationery");    /* MediaType */
    header_text(header, 192, 64, "monochrome");    /* OutputType */
    header_u32(header, 272, 0);                      /* Duplex */
    header_u32(header, 276, pwg.dpi);                /* HWResolution[0] */
    header_u32(header, 280, pwg.dpi);                /* HWResolution[1] */
    header_u32(header, 284, 0);                      /* ImagingBoundingBox */
    header_u32(header, 288, 0);
    header_u32(header, 292, page_width_points);
    header_u32(header, 296, page_height_points);
    header_u32(header, 340, 1);                      /* NumCopies */
    header_u32(header, 352, page_width_points);      /* PageSize[0] */
    header_u32(header, 356, page_height_points);     /* PageSize[1] */
    header_u32(header, 368, 0);                      /* Tumble */
    header_u32(header, 372, pwg.width);              /* cupsWidth */
    header_u32(header, 376, pwg.height);             /* cupsHeight */
    header_u32(header, 380, 0);                      /* cupsMediaType */
    header_u32(header, 384, 8);                      /* cupsBitsPerColor */
    header_u32(header, 388, 8);                      /* cupsBitsPerPixel */
    header_u32(header, 392, pwg.row_bytes);          /* cupsBytesPerLine */
    header_u32(header, 396, 0);                      /* CUPS_ORDER_CHUNKED */
    /* The M30w accepts sgray_8: one 8-bit gray sample per pixel. */
    header_u32(header, 400, 18);                     /* CUPS_CSPACE_SW/sGray */
    header_u32(header, 404, 0);                      /* cupsCompression */
    header_u32(header, 420, 1);                      /* cupsNumColors */

    /* IEEE-754 values are written as their exact bit patterns, avoiding any
     * dependency on kernel floating-point state. */
    header_u32(header, 424, 0x3f800000u);             /* scaling = 1.0 */
    header_u32(header, 428, 0x4414c000u);             /* 595.0 */
    header_u32(header, 432, 0x44528000u);             /* 842.0 */
    header_u32(header, 436, 0);                       /* ImagingBBox float */
    header_u32(header, 440, 0);
    header_u32(header, 444, 0x4414c000u);
    header_u32(header, 448, 0x44528000u);

    /* PWG-defined cupsInteger slots. */
    header_u32(header, 452 + 0u * 4u, 1);             /* TotalPageCount */
    header_u32(header, 452 + 1u * 4u, 1);             /* CrossFeedTransform */
    header_u32(header, 452 + 2u * 4u, 1);             /* FeedTransform */
    header_u32(header, 452 + 3u * 4u, 0);             /* ImageBoxLeft */
    header_u32(header, 452 + 4u * 4u, 0);             /* ImageBoxTop */
    header_u32(header, 452 + 5u * 4u, pwg.width);     /* ImageBoxRight */
    header_u32(header, 452 + 6u * 4u, pwg.height);    /* ImageBoxBottom */
    header_u32(header, 452 + 7u * 4u, 0x00ffffffu);   /* AlternatePrimary */
    header_u32(header, 452 + 8u * 4u, 4);             /* normal quality */
    header_text(header, 1668, 64, "relative");
    header_text(header, 1732, 64, "iso_a4_210x297mm");
}

static void layout_text(const char *text, uint32_t length)
{
    uint32_t position = 0;
    uint32_t line = 0;
    uint32_t column = 0;
    int truncated = 0;

    memset(pwg.layout, ' ', sizeof(pwg.layout));
    while (position < length && line < pwg.lines) {
        uint8_t value = (uint8_t)text[position++];
        if (value == '\r')
            continue;
        if (value == '\n') {
            ++line;
            column = 0;
            continue;
        }
        if (value == '\t')
            value = ' ';
        if (value < 32u || value > 126u)
            value = '?';
        if (column >= pwg.columns) {
            ++line;
            column = 0;
            if (line >= pwg.lines) {
                truncated = 1;
                break;
            }
        }
        pwg.layout[line * PWG_MAX_COLUMNS + column++] = value;
    }
    if (position < length)
        truncated = 1;
    if (truncated && pwg.lines) {
        static const char notice[] = "... text truncated ...";
        uint32_t at = (pwg.lines - 1u) * PWG_MAX_COLUMNS;
        uint32_t i;
        for (i = 0; notice[i] && i < pwg.columns; ++i)
            pwg.layout[at + i] = (uint8_t)notice[i];
    }
}

static void render_row(uint32_t y, uint8_t *row)
{
    uint32_t margin_x = pwg.dpi / 2u;
    uint32_t margin_y = pwg.dpi / 2u;
    uint32_t line_height = 10u * pwg.scale;
    uint32_t relative_y;
    uint32_t line;
    uint32_t glyph_y;
    uint32_t column;

    /* sgray_8: 0xff is white and 0x00 is black. */
    memset(row, 0xff, pwg.row_bytes);
    if (y < margin_y)
        return;
    relative_y = y - margin_y;
    line = relative_y / line_height;
    if (line >= pwg.lines)
        return;
    relative_y %= line_height;
    if (relative_y >= 8u * pwg.scale)
        return;
    glyph_y = relative_y / pwg.scale;

    for (column = 0; column < pwg.columns; ++column) {
        uint8_t ch = pwg.layout[line * PWG_MAX_COLUMNS + column];
        uint8_t bits;
        uint32_t glyph_x;
        if (ch < 32u || ch > 126u || ch == ' ')
            continue;
        bits = font8x8_data[ch - 32u][glyph_y];
        for (glyph_x = 0; glyph_x < 8u; ++glyph_x) {
            uint32_t repeat;
            uint32_t x;
            if (!(bits & (uint8_t)(0x80u >> glyph_x)))
                continue;
            x = margin_x + (column * 8u + glyph_x) * pwg.scale;
            for (repeat = 0; repeat < pwg.scale && x + repeat < pwg.width;
                 ++repeat)
                row[x + repeat] = 0x00;
        }
    }
}

/* CUPS/PWG PackBits: 0..127 repeats the following byte 1..128 times;
 * 129..255 copies the following 128..2 literal bytes. */
static uint32_t compress_row(const uint8_t *row, uint32_t length,
                             uint8_t *output, uint32_t capacity)
{
    uint32_t at = 0;
    uint32_t position = 0;
    while (position < length) {
        uint32_t run = 1;
        while (position + run < length && run < 128u &&
               row[position + run] == row[position])
            ++run;
        if (run >= 2u) {
            if (at + 2u > capacity)
                return 0;
            output[at++] = (uint8_t)(run - 1u);
            output[at++] = row[position];
            position += run;
        } else {
            uint32_t start = position++;
            while (position < length && position - start < 128u) {
                run = 1;
                while (position + run < length && run < 2u &&
                       row[position + run] == row[position])
                    ++run;
                if (run >= 2u)
                    break;
                ++position;
            }
            run = position - start;
            if (at + 1u + run > capacity)
                return 0;
            output[at++] = (uint8_t)(257u - run);
            memcpy(output + at, row + start, run);
            at += run;
        }
    }
    return at;
}

static int flush_batch(struct net_tcp_client *client, uint32_t *batch_length,
                       uint32_t timeout_ticks)
{
    int result;
    if (!*batch_length)
        return 0;
    result = net_tcp_send(client, pwg.batch, *batch_length, timeout_ticks);
    if (result < 0)
        return result;
    *batch_length = 0;
    return 0;
}

/* When client is NULL this computes the encoded length; otherwise it sends
 * exactly the same byte stream in 4 KiB batches. */
static int process_rows(struct net_tcp_client *client, uint32_t timeout_ticks,
                        uint32_t *output_length)
{
    uint32_t y;
    uint32_t repeats = 0;
    uint32_t encoded_length;
    uint32_t total = 0;
    uint32_t batch_length = 0;

    render_row(0, pwg.previous);
    encoded_length = compress_row(pwg.previous, pwg.row_bytes,
                                  pwg.encoded + 1,
                                  sizeof(pwg.encoded) - 1u);
    if (!encoded_length)
        return -1;

    for (y = 1; y <= pwg.height; ++y) {
        int same = 0;
        if (y < pwg.height) {
            render_row(y, pwg.row);
            same = memcmp(pwg.row, pwg.previous, pwg.row_bytes) == 0;
        }
        if (same && repeats < 255u) {
            ++repeats;
            continue;
        }

        pwg.encoded[0] = (uint8_t)repeats;
        total += encoded_length + 1u;
        if (client) {
            if (batch_length + encoded_length + 1u > sizeof(pwg.batch) &&
                flush_batch(client, &batch_length, timeout_ticks) < 0)
                return -2;
            memcpy(pwg.batch + batch_length, pwg.encoded,
                   encoded_length + 1u);
            batch_length += encoded_length + 1u;
        }

        if (y == pwg.height)
            break;
        memcpy(pwg.previous, pwg.row, pwg.row_bytes);
        encoded_length = compress_row(pwg.previous, pwg.row_bytes,
                                      pwg.encoded + 1,
                                      sizeof(pwg.encoded) - 1u);
        if (!encoded_length)
            return -1;
        repeats = 0;
    }

    if (client && flush_batch(client, &batch_length, timeout_ticks) < 0)
        return -2;
    if (output_length)
        *output_length = total;
    return 0;
}

uint32_t hp_m30w_pwg_prepare(const char *text, uint32_t text_length,
                             uint32_t dpi)
{
    uint32_t horizontal_space;
    uint32_t vertical_space;
    uint32_t length = 0;

    pwg.prepared = 0;
    if (!text || !text_length)
        return 0;
    if (dpi != 300u && dpi != 600u)
        dpi = 300u;
    pwg.dpi = dpi;
    pwg.width = (2100u * dpi + 127u) / 254u;
    pwg.height = (2970u * dpi + 127u) / 254u;
    pwg.row_bytes = pwg.width; /* one byte per pixel for sgray_8 */
    if (pwg.row_bytes > PWG_MAX_ROW_BYTES)
        return 0;

    pwg.scale = dpi / 75u;
    if (pwg.scale < 2u)
        pwg.scale = 2u;
    horizontal_space = pwg.width - dpi;
    vertical_space = pwg.height - dpi;
    pwg.columns = horizontal_space / (8u * pwg.scale);
    pwg.lines = vertical_space / (10u * pwg.scale);
    if (pwg.columns > PWG_MAX_COLUMNS)
        pwg.columns = PWG_MAX_COLUMNS;
    if (pwg.lines > PWG_MAX_LINES)
        pwg.lines = PWG_MAX_LINES;
    if (!pwg.columns || !pwg.lines)
        return 0;

    layout_text(text, text_length);
    build_page_header();
    if (process_rows(0, 0, &length) < 0)
        return 0;
    pwg.row_data_length = length;
    pwg.prepared = 1;
    return PWG_PREFIX_BYTES + length;
}

int hp_m30w_pwg_send(struct net_tcp_client *client,
                     uint32_t timeout_ticks)
{
    uint32_t sent_length = 0;
    int result;
    if (!pwg.prepared || !client)
        return -1;
    result = net_tcp_send(client, pwg.prefix, sizeof(pwg.prefix),
                          timeout_ticks);
    if (result < 0)
        return result;
    result = process_rows(client, timeout_ticks, &sent_length);
    if (result < 0)
        return result;
    return sent_length == pwg.row_data_length ? 0 : -3;
}

uint32_t hp_m30w_pwg_width(void) { return pwg.width; }
uint32_t hp_m30w_pwg_height(void) { return pwg.height; }
uint32_t hp_m30w_pwg_dpi(void) { return pwg.dpi; }
