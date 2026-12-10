#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <time.h>

#define SERVER_IP   "127.0.0.1"
#define SERVER_PORT 5000
#define MAX_LINE    4096

#define CSV_LEFT_RIGHT "../../data/csv_data/radar_norm_left_right.csv"
#define CSV_RIGHT_LEFT "../../data/csv_data/radar_norm_right_left.csv"

// Формат для CSV: track,angle_rad,sample,level 
typedef struct {
    int    track;
    double angle_rad;
    int    sample;
    int    level;
} CsvRow;

// Сравнение для qsort: по track, затем по sample
static int cmp_rows(const void *a, const void *b)
{
    const CsvRow *ra = (const CsvRow *)a;
    const CsvRow *rb = (const CsvRow *)b;
    if (ra->track != rb->track) return ra->track - rb->track;
    return ra->sample - rb->sample;
}

// Чтение CSV в массив строк.
static size_t read_csv(const char *path, CsvRow **out_rows)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror("fopen"); return 0; }

    char line[MAX_LINE];
    if (!fgets(line, sizeof(line), f)) { 
        fprintf(stderr, "%s: пустой файл\n", path);
        fclose(f);
        return 0;
    }

    CsvRow *rows = NULL;
    size_t count = 0, cap = 0;

    while (fgets(line, sizeof(line), f)) {
        int track, sample, level;
        double angle_rad;
        int n = sscanf(line, "%d,%lf,%d,%d", &track, &angle_rad, &sample, &level);
        if (n != 4) continue;

        if (count == cap) {
            cap = cap ? cap * 2 : 1024;
            CsvRow *tmp = realloc(rows, cap * sizeof(CsvRow));
            if (!tmp) { perror("realloc"); free(rows); fclose(f); return 0; }
            rows = tmp;
        }
        rows[count].track     = track;
        rows[count].angle_rad = angle_rad;
        rows[count].sample    = sample;
        rows[count].level     = level;
        count++;
    }
    fclose(f);

    *out_rows = rows;
    return count;
}

// Отправить все дорожки из файла. Возвращает число отправленных дорожек.
static int send_csv(int sock, const struct sockaddr_in *server, const char *path)
{
    CsvRow *rows = NULL;
    size_t count = read_csv(path, &rows);
    if (count == 0) {
        fprintf(stderr, "%s: нет данных\n", path);
        free(rows);
        return 0;
    }

    qsort(rows, count, sizeof(CsvRow), cmp_rows);

    const struct timespec interval = { 0, 200000000L }; 

    size_t i = 0;
    int sent = 0;

    while (i < count) {
        int track_id = rows[i].track;

        size_t j_end = i;
        while (j_end < count && rows[j_end].track == track_id) j_end++;

        size_t n_samples = j_end - i;
        if (n_samples == 0) { i = j_end; continue; }

        size_t msg_len = 1 + 4 + n_samples;
        uint8_t *msg = malloc(msg_len);
        if (!msg) { perror("malloc"); break; }

        msg[0] = 0x01;

        float angle = (float)rows[i].angle_rad;
        uint32_t angle_bits;
        memcpy(&angle_bits, &angle, sizeof(float));
        angle_bits = htonl(angle_bits);
        memcpy(msg + 1, &angle_bits, 4);

        for (size_t k = 0; k < n_samples; k++) {
            msg[5 + k] = (uint8_t)rows[i + k].level;
        }

        sendto(sock, msg, msg_len, 0,
               (struct sockaddr *)server, sizeof(*server));
        printf("TRACK %d отправлен (angle=%.4f рад, samples=%zu)\n",
               track_id, angle, n_samples);
        free(msg);
        sent++;

        i = j_end;

        if (i < count) {
            nanosleep(&interval, NULL);
        }
    }

    free(rows);
    return sent;
}

int main(void)
{
    // Сокет
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    //привязка сокета к порту из числа эфимерных
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = 0;
    if (bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
        perror("bind"); close(sock); return 1;
    }

    //адрес сервера
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons(SERVER_PORT);
    inet_pton(AF_INET, SERVER_IP, &server.sin_addr);

    // Подается left_right, затем right_left
    printf("Отправка файла слева направо\n");
    send_csv(sock, &server, CSV_LEFT_RIGHT);

    printf("Отправка файла справа налево\n");
    send_csv(sock, &server, CSV_RIGHT_LEFT);

    close(sock);
    return 0;
}