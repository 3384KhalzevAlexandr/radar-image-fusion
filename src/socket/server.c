#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <math.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PORT        5000
#define BUF_SIZE    65535
#define TIMEOUT_SEC 2
#define EPS_ANGLE   1e-4   // порог смены направления, рад 

// путь к бинарнику radar относительно каталога запуска сервера
#define RADAR_BIN   "../radar"

int main(void)
{
    //создание сокета
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { perror("socket"); return 1; }

    //привязка сокета к порту
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(PORT);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(sock); return 1;
    }
    printf("UDP сервер слушает 0.0.0.0:%d\n", PORT);

    //таймаут на приём: если 2 секунды от клиента ничего не поступало, то сессия формирования одного изображения завершается
    struct timeval tv = { .tv_sec = TIMEOUT_SEC, .tv_usec = 0 };
    if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        perror("setsockopt SO_RCVTIMEO"); close(sock); return 1;
    }

    uint8_t buf[BUF_SIZE];

    // состояние текущей сессии
    FILE  *csv = NULL; // текущий CSV-файл сессии 
    char   session_file[64] = {0};  
    int    session_no = 0;
    size_t track_count = 0;
    int    series_active = 0;
    float  prev_angle = 0.0f;       // угол предыдущей дорожки 
    int    prev_dir = 0;            // знак угла: +1, -1 или 0
    int    in_plateau = 0;          

    // Открыть новый файл сессии 
    #define OPEN_SESSION() do {                                            \
        session_no++;                                                      \
        snprintf(session_file, sizeof(session_file),                       \
                 "received_%d.csv", session_no);                           \
        csv = fopen(session_file, "w");                                    \
        if (!csv) { perror("fopen session"); exit(1); }                    \
        fprintf(csv, "track,angle_rad,sample,level\n");                    \
        track_count = 0;                                                   \
        series_active = 0;                                                 \
        prev_dir = 0;                                                      \
        in_plateau = 0;                                                    \
        printf("Начата сессия %d: %s\n", session_no, session_file);        \
    } while (0)

    // Закрыть текущую сессию и отдать CSV в radar
    #define CLOSE_SESSION() do {                                           \
        if (series_active && csv) {                                        \
            fflush(csv);                                                   \
            printf("Сессия %d завершена\n", session_no);                   \
            fclose(csv);                                                   \
            csv = NULL;                                                    \
            series_active = 0;                                             \
            char cmd[512];                                                 \
            snprintf(cmd, sizeof(cmd), "%s %s", RADAR_BIN, session_file);  \
            printf("Запуск: %s\n", cmd);                                   \
            int rc = system(cmd);                                          \
            if (rc != 0)                                                   \
                fprintf(stderr, "radar завершился с кодом %d\n", rc);      \
        }                                                                  \
    } while (0)

    for (;;) {
        //адрес отправителя 
        struct sockaddr_in client;
        socklen_t client_len = sizeof(client);
        ssize_t n = recvfrom(sock, buf, sizeof(buf), 0,
                             (struct sockaddr *)&client, &client_len);

        // таймаут
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (series_active) {
                    CLOSE_SESSION();
                }
                continue;
            }
            if (errno == EINTR) continue;
            perror("recvfrom");
            break;
        }

        //проверка минимальной длины
        if (n < 5) {
            fprintf(stderr, "Короткая датаграмма (%zd байт), пропуск\n", n);
            continue;
        }

        //первый байт - тип сообщения
        uint8_t type = buf[0];
        if (type != 0x01) {
            fprintf(stderr, "Неизвестный тип 0x%02x\n", type);
            continue;
        }

        // Угол 4 байта big-endian float32
        uint32_t angle_bits;
        memcpy(&angle_bits, buf + 1, 4);
        angle_bits = ntohl(angle_bits);
        float angle;
        memcpy(&angle, &angle_bits, sizeof(float));

        //отсчёты сигнала
        const uint8_t *samples = buf + 5;
        size_t sample_count = (size_t)n - 5;

        // Определение смены направления угла.
        int new_session = 0;
        if (series_active) {
            float d = angle - prev_angle;

            if (fabsf(d) <= EPS_ANGLE) {
                if (!in_plateau && prev_dir != 0) {
                    new_session = 1;
                    prev_dir = 0;   
                }
                in_plateau = 1;
            } else {
                int dir = (d > 0) ? +1 : -1;
                if (prev_dir != 0 && dir != prev_dir) {
                    new_session = 1;  
                }
                prev_dir = dir;
                in_plateau = 0;
            }
        }

        if (!series_active || new_session) {
            if (new_session) {
                CLOSE_SESSION();
            }
            OPEN_SESSION();
        }

        //печать адреса отправителя и параметров дорожки
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client.sin_addr, ip, sizeof(ip));
        printf("TRACK %zu от %s:%d: angle=%.4f рад, samples=%zu\n",
               track_count, ip, ntohs(client.sin_port), angle, sample_count);

        //запись дорожки в CSV текущей сессии: по строке на отсчёт
        for (size_t k = 0; k < sample_count; k++) {
            fprintf(csv, "%zu,%.6f,%zu,%u\n",
                    track_count, angle, k, (unsigned)samples[k]);
        }
        fflush(csv);

        track_count++;
        series_active = 1;
        prev_angle = angle;
    }

    CLOSE_SESSION();
    close(sock);
    return 0;
}