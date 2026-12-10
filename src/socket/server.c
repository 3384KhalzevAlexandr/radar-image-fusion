#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <fcntl.h>
#include <unistd.h>
#include <SDL2/SDL.h>

#define PORT        5000
#define BUF_SIZE    65535
#define TIMEOUT_SEC 2
#define EPS_ANGLE   1e-4

#define IMG_W 1000
#define IMG_H 1000
#define ANGLE_MIN (-0.785398f)  
#define ANGLE_MAX ( 0.785398f)  
#define RANGE_MIN 0.0f
#define RANGE_MAX 140.0f
#define TRACK_HALF_WIDTH 7

#define DRAW_INTERVAL_MS 50

#define SAVE_DIR "../../data/csv_images"

typedef struct { unsigned char r, g, b; } Pixel;

static Pixel img[IMG_W * IMG_H];

static Pixel level_to_color(unsigned level)
{
    double t = (level & 7) / 7.0;  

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

static void clear_image(void)
{
    Pixel white = {255, 255, 255};
    for (size_t i = 0; i < (size_t)IMG_W * IMG_H; i++) img[i] = white;
}

static void save_image(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror("fopen save"); return; }

    unsigned char header[54] = {0};
    header[0] = 'B';
    header[1] = 'M';
    uint32_t file_size = 54 + IMG_W * IMG_H * 3;
    memcpy(&header[2], &file_size, 4);
    uint32_t offset = 54;
    memcpy(&header[10], &offset, 4);
    uint32_t dib_size = 40;
    memcpy(&header[14], &dib_size, 4);
    int32_t w = IMG_W;
    int32_t h = IMG_H;
    memcpy(&header[18], &w, 4);
    memcpy(&header[22], &h, 4);
    uint16_t planes = 1;
    memcpy(&header[26], &planes, 2);
    uint16_t bpp = 24;
    memcpy(&header[28], &bpp, 2);
    uint32_t img_size = IMG_W * IMG_H * 3;
    memcpy(&header[34], &img_size, 4);

    fwrite(header, 1, 54, f);

    size_t row_size = (IMG_W * 3 + 3) & ~3;
    unsigned char *row = calloc(row_size, 1);
    if (!row) { fclose(f); return; }

    for (int y = IMG_H - 1; y >= 0; y--) {
        for (int x = 0; x < IMG_W; x++) {
            Pixel p = img[(size_t)y * IMG_W + x];
            row[x * 3 + 0] = p.b;
            row[x * 3 + 1] = p.g;
            row[x * 3 + 2] = p.r;
        }
        fwrite(row, 1, row_size, f);
    }

    free(row);
    fclose(f);
}

static void plot_column(float angle, const uint8_t *samples, size_t n)
{
    if (angle < ANGLE_MIN || angle > ANGLE_MAX) return;
    if (n == 0) return;

    int x = (int)((angle - ANGLE_MIN) / (ANGLE_MAX - ANGLE_MIN) * (IMG_W - 1));

    for (int dx = -TRACK_HALF_WIDTH; dx <= TRACK_HALF_WIDTH; dx++) {
        int xx = x + dx;
        if (xx < 0 || xx >= IMG_W) continue;

        for (int y = 0; y < IMG_H; y++) {
            float range = RANGE_MAX - (float)y / (IMG_H - 1) * (RANGE_MAX - RANGE_MIN);
            size_t k = (size_t)((range - RANGE_MIN) / (RANGE_MAX - RANGE_MIN) * (n - 1));
            if (k >= n) k = n - 1;

            Pixel c = level_to_color(samples[k] & 7);
            img[(size_t)y * IMG_W + xx] = c;
        }
    }
}

int main(void)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(PORT);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(sock); return 1;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        close(sock); return 1;
    }
    SDL_Window *win = SDL_CreateWindow("Radar",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        IMG_W, IMG_H, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24,
        SDL_TEXTUREACCESS_STREAMING, IMG_W, IMG_H);
    if (!win || !ren || !tex) {
        fprintf(stderr, "SDL init: %s\n", SDL_GetError());
        SDL_Quit(); close(sock); return 1;
    }

    clear_image();

    uint8_t buf[BUF_SIZE];
    float prev_angle = 0.0f;
    int   prev_dir = 0;
    int   in_plateau = 0;
    int   series_active = 0;
    Uint32 last_recv = SDL_GetTicks();
    Uint32 last_draw = 0;
    int running = 1;
    int   session_id = 0;
    char  save_path[256];

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = 0;
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) running = 0;
        }

        for (;;) {
            ssize_t n = recvfrom(sock, buf, sizeof(buf), 0, NULL, NULL);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break; 
                if (errno == EINTR) continue;
                perror("recvfrom"); running = 0; break;
            }
            if (n < 5 || buf[0] != 0x01) continue; 

            uint32_t bits;
            memcpy(&bits, buf + 1, 4);
            bits = ntohl(bits);
            float angle;
            memcpy(&angle, &bits, sizeof(float));
            const uint8_t *samples = buf + 5;
            size_t sample_count = (size_t)n - 5;

            Uint32 now = SDL_GetTicks();
            if (series_active && now - last_recv > TIMEOUT_SEC * 1000) {
                snprintf(save_path, sizeof(save_path), "%s/radar_session_%d.bmp", SAVE_DIR, session_id);
                save_image(save_path);
                printf("Saved: %s\n", save_path);
                session_id++;

                clear_image();
                series_active = 0;
                prev_dir = 0;
                in_plateau = 0;
            }

            int new_session = 0;
            if (series_active) {
                float d = angle - prev_angle;
                if (fabsf(d) <= EPS_ANGLE) {
                    if (!in_plateau && prev_dir != 0) { new_session = 1; prev_dir = 0; }
                    in_plateau = 1;
                } else {
                    int dir = (d > 0) ? +1 : -1;
                    if (prev_dir != 0 && dir != prev_dir) new_session = 1;
                    prev_dir = dir;
                    in_plateau = 0;
                }
            }
            if (new_session) {
                snprintf(save_path, sizeof(save_path), "%s/radar_session_%d.bmp", SAVE_DIR, session_id);
                save_image(save_path);
                printf("Saved: %s\n", save_path);
                session_id++;

                clear_image();
                prev_dir = 0;
                in_plateau = 0;
            }

            plot_column(angle, samples, sample_count);

            prev_angle = angle;
            series_active = 1;
            last_recv = now;
        }

        Uint32 now = SDL_GetTicks();
        if (now - last_draw >= DRAW_INTERVAL_MS) {
            SDL_UpdateTexture(tex, NULL, img, IMG_W * 3);
            SDL_RenderClear(ren);
            SDL_RenderCopy(ren, tex, NULL, NULL);
            SDL_RenderPresent(ren);
            last_draw = now;
        }

        SDL_Delay(5);
    }

    if (series_active) {
        snprintf(save_path, sizeof(save_path), "%s/radar_session_%d.bmp", SAVE_DIR, session_id);
        save_image(save_path);
        printf("Saved: %s\n", save_path);
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    close(sock);
    return 0;
}