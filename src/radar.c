#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <jpeglib.h>

#define PI 3.14159265358979323846
#define POINT_RADIUS 2
#define MAX_IMG_DIM 1000
#define MAX_FIELDS 16
#define JPEG_QUALITY 90

#define OUT_DIR "../../data/csv_images/"

typedef struct {
    double angle;
    double range;
    double value;
    int valid;
} Measurement;

typedef struct {
    unsigned char r, g, b;
} Pixel;

typedef struct {
    int w, h;
    Pixel *data;
} Image;

static Measurement *data = NULL;
static size_t count = 0;
static size_t skipped = 0;

static double min_range, max_range;
static double min_value, max_value;

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == '\0') return s;
    char *end = s + strlen(s) - 1;
    while (end > s && isspace((unsigned char)*end)) *end-- = '\0';
    return s;
}

static int split_csv(char *buf, char *fields[], int max_fields)
{
    int n = 0;
    int in_quotes = 0;
    char *p = buf;
    char *start = buf;

    while (*p) {
        if (*p == '"') {
            in_quotes = !in_quotes;
            p++;
            continue;
        }
        if (*p == ',' && !in_quotes) {
            *p = '\0';
            if (n < max_fields) fields[n++] = start;
            start = p + 1;
        }
        p++;
    }
    if (n < max_fields) fields[n++] = start;
    return n;
}

static int parse_double(const char *s, double *out)
{
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s) return 0;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != '\0') return 0;
    *out = v;
    return 1;
}

static int load_csv(const char *filename)
{
    FILE *file = fopen(filename, "r");
    if (!file) { perror("Cannot open CSV"); return 0; }

    char line[1024];
    char buf[1024];
    char *fields[MAX_FIELDS];
    int line_no = 0;
    int ok = 0;
    int bad_printed = 0;

    while (fgets(line, sizeof(line), file)) {
        line_no++;

        size_t L = strlen(line);
        while (L > 0 && (line[L-1] == '\n' || line[L-1] == '\r')) line[--L] = '\0';

        char *t = trim(line);
        if (*t == '\0') continue;
        if (*t == '#')  continue;

        strncpy(buf, t, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';

        int nf = split_csv(buf, fields, MAX_FIELDS);
        for (int i = 0; i < nf; i++) fields[i] = trim(fields[i]);

        double nums[MAX_FIELDS];
        int    num_idx[MAX_FIELDS];
        int    n_nums = 0;

        for (int i = 0; i < nf; i++) {
            double v;
            if (parse_double(fields[i], &v)) {
                nums[i] = v;
                num_idx[n_nums++] = i;
            }
        }

        if (count == 0 && n_nums == 0) continue;  /* заголовок */

        if (n_nums < 3) {
            if (bad_printed < 5) {
                fprintf(stderr, "  line %d: only %d numeric fields: %s\n",
                        line_no, n_nums, t);
                bad_printed++;
            }
            skipped++;
            continue;
        }

        double angle = nums[num_idx[0]];
        double range = nums[num_idx[n_nums - 2]];
        double value = nums[num_idx[n_nums - 1]];

        if (range < 0) {
            if (nums[num_idx[n_nums - 2]] >= 0) {
                angle = nums[num_idx[0]];
                range = nums[num_idx[n_nums - 2]];
                value = nums[num_idx[n_nums - 1]];
            }
        }

        if (!isfinite(range) || !isfinite(value) || !isfinite(angle)) {
            skipped++;
            continue;
        }

        Measurement *tmp = realloc(data, (count + 1) * sizeof(Measurement));
        if (!tmp) {
            fprintf(stderr, "Out of memory at line %d\n", line_no);
            fclose(file);
            return 0;
        }
        data = tmp;

        data[count].angle = angle;
        data[count].range = range;
        data[count].value = value;
        data[count].valid = 1;

        if (count == 0) {
            min_range = max_range = range;
            min_value = max_value = value;
        } else {
            if (range < min_range) min_range = range;
            if (range > max_range) max_range = range;
            if (value < min_value) min_value = value;
            if (value > max_value) max_value = value;
        }
        count++;
        ok = 1;
    }
    fclose(file);

    if (skipped > 0)
        fprintf(stderr, "Skipped %zu malformed lines\n", skipped);
    return ok;
}

static Pixel value_to_color(double value)
{
    double t = 0.5;
    if (max_value > min_value)
        t = (value - min_value) / (max_value - min_value);
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;

    Pixel c;
    if (t < 0.5) {
        double k = t * 2.0;
        c.r = (unsigned char)(255 * k);
        c.g = (unsigned char)(255 * k);
        c.b = 255;
    } else {
        double k = (t - 0.5) * 2.0;
        c.r = 255;
        c.g = (unsigned char)(255 * (1.0 - k));
        c.b = (unsigned char)(255 * (1.0 - k));
    }
    return c;
}

static void image_init(Image *im, int w, int h)
{
    im->w = w; im->h = h;
    im->data = malloc((size_t)w * h * sizeof(Pixel));
    Pixel bg = {255, 255, 255};
    for (size_t i = 0; i < (size_t)w * h; i++)
        im->data[i] = bg;
}

static void set_pixel(Image *im, int x, int y, Pixel c)
{
    if (x < 0 || x >= im->w || y < 0 || y >= im->h) return;
    im->data[(size_t)y * im->w + x] = c;
}

static void draw_point(Image *im, int x, int y, Pixel c)
{
    for (int dy = -POINT_RADIUS; dy <= POINT_RADIUS; dy++)
        for (int dx = -POINT_RADIUS; dx <= POINT_RADIUS; dx++)
            if (dx*dx + dy*dy <= POINT_RADIUS*POINT_RADIUS)
                set_pixel(im, x + dx, y + dy, c);
}

static void build_unwrapped(Image *im)
{
    double amin =  1e30, amax = -1e30;
    double rmin =  1e30, rmax = -1e30;

    for (size_t i = 0; i < count; i++) {
        if (!data[i].valid) continue;
        if (data[i].angle < amin) amin = data[i].angle;
        if (data[i].angle > amax) amax = data[i].angle;
        if (data[i].range < rmin) rmin = data[i].range;
        if (data[i].range > rmax) rmax = data[i].range;
    }

    double span_a = amax - amin;
    double span_r = rmax - rmin;
    if (span_a <= 0) span_a = 1;
    if (span_r <= 0) span_r = 1;

    printf("Unwrap: angle = %.2f .. %.2f  (span %.2f)\n", amin, amax, span_a);
    printf("        range = %.2f .. %.2f  (span %.2f)\n", rmin, rmax, span_r);

    int W = MAX_IMG_DIM;
    int H = (int)(MAX_IMG_DIM * (span_r / span_a));
    if (H < 1) H = 1;
    if (H > MAX_IMG_DIM) H = MAX_IMG_DIM;

    fprintf(stderr, "Image: %dx%d (unwrapped: angle -> X, range -> Y)\n", W, H);
    image_init(im, W, H);

    double scale_x = (W - 1) / span_a;
    double scale_y = (H - 1) / span_r;

    for (size_t i = 0; i < count; i++) {
        if (!data[i].valid) continue;

        int px = (int)round((data[i].angle - amin) * scale_x);
        int py = (int)round((rmax - data[i].range) * scale_y);

        Pixel c = value_to_color(data[i].value);
        draw_point(im, px, py, c);
    }
}

static int save_ppm(const char *filename, const Image *im)
{
    FILE *f = fopen(filename, "w");
    if (!f) { perror("Cannot save PPM"); return 0; }

    fprintf(f, "P3\n%d %d\n255\n", im->w, im->h);
    for (int y = 0; y < im->h; y++) {
        for (int x = 0; x < im->w; x++) {
            Pixel p = im->data[(size_t)y * im->w + x];
            fprintf(f, "%d %d %d ", p.r, p.g, p.b);
        }
        fprintf(f, "\n");
    }
    fclose(f);
    return 1;
}

static int save_jpeg(const char *filename, const Image *im)
{
    FILE *f = fopen(filename, "wb");
    if (!f) { perror("Cannot save JPEG"); return 0; }

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;

    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, f);

    cinfo.image_width      = im->w;
    cinfo.image_height     = im->h;
    cinfo.input_components = 3;  
    cinfo.in_color_space   = JCS_RGB;

    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, JPEG_QUALITY, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = (JSAMPROW)&im->data[(size_t)cinfo.next_scanline * im->w];
        jpeg_write_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    fclose(f);
    return 1;
}

static void next_output_name(const char *dir, const char *ext,
                             char *out, size_t out_size)
{
    for (int i = 1; i < 100000; i++) {
        snprintf(out, out_size, "%simage_%d.%s", dir, i, ext);
        FILE *f = fopen(out, "r");
        if (!f) return;       
        fclose(f);
    }
    snprintf(out, out_size, "%simage_overflow.%s", dir, ext);
}

int main(int argc, char **argv)
{
    const char *in = (argc > 1) ? argv[1] : "../data/radar.csv";

    int use_jpeg = 1;

    char out[512];
    if (argc > 2) {
        snprintf(out, sizeof(out), "%s", argv[2]);
        const char *dot = strrchr(out, '.');
        if (dot && strcasecmp(dot, ".ppm") == 0) use_jpeg = 0;
    } else {
        next_output_name(OUT_DIR, use_jpeg ? "jpg" : "ppm", out, sizeof(out));
    }

    if (!load_csv(in)) {
        fprintf(stderr, "No valid measurements in %s\n", in);
        free(data);
        return 1;
    }

    Image im;
    build_unwrapped(&im);

    int ok = use_jpeg ? save_jpeg(out, &im) : save_ppm(out, &im);
    if (!ok) {
        free(im.data); free(data);
        return 1;
    }
    printf("Saved %s\n", out);

    free(im.data);
    free(data);
    return 0;
}