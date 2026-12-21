#include "events.h"

#include <inttypes.h>
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "nvs.h"

static const char *TAG = "events";

#define SECTOR 4096
#define PER_SECTOR (SECTOR / sizeof(ev_rec_t) - 1) /* slot 0 = sector header */
#define HDR_MAGIC 0x31564552u                     /* "REV1" */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t seq;
    uint8_t pad[8];
} sec_hdr_t;

static const esp_partition_t *s_part;
static uint32_t s_nsec;
static uint32_t s_oldest;  /* first sector of the ring */
static uint32_t s_used;    /* sectors in use (contiguous from s_oldest) */
static uint32_t s_fill;    /* records in the newest sector */
static uint32_t s_seq;     /* seq of the newest sector */
static uint32_t s_counted;
static uint32_t s_animals;
static uint8_t s_last_group;

static uint32_t sec_addr(uint32_t sec)
{
    return sec * SECTOR;
}

static bool read_hdr(uint32_t sec, sec_hdr_t *h)
{
    return esp_partition_read(s_part, sec_addr(sec), h, sizeof(*h)) == ESP_OK && h->magic == HDR_MAGIC;
}

static int start_sector(uint32_t sec, uint32_t seq)
{
    if (esp_partition_erase_range(s_part, sec_addr(sec), SECTOR) != ESP_OK) {
        return -1;
    }
    sec_hdr_t h = {.magic = HDR_MAGIC, .seq = seq};
    return esp_partition_write(s_part, sec_addr(sec), &h, sizeof(h)) == ESP_OK ? 0 : -1;
}

static void account(const ev_rec_t *r, int sign)
{
    if (r->type != EV_REC_EVENT) {
        return;
    }
    s_counted += (uint32_t)sign;
    if (r->flags & EV_FLAG_FIRST) {
        s_animals += (uint32_t)sign;
    }
    if (sign > 0) {
        s_last_group = r->group;
    }
}

static uint32_t count_in_sector(uint32_t sec, int sign)
{
    ev_rec_t buf[16];
    uint32_t n = 0;
    for (uint32_t base = 0; base < PER_SECTOR; base += 16) {
        uint32_t k = PER_SECTOR - base < 16 ? PER_SECTOR - base : 16;
        if (esp_partition_read(s_part, sec_addr(sec) + (1 + base) * sizeof(ev_rec_t), buf, k * sizeof(ev_rec_t)) !=
            ESP_OK) {
            return n;
        }
        for (uint32_t j = 0; j < k; j++) {
            if (buf[j].type == EV_REC_EMPTY) {
                return n;
            }
            account(&buf[j], sign);
            n++;
        }
    }
    return n;
}

int events_init(void)
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "events");
    if (!s_part) {
        ESP_LOGE(TAG, "partition 'events' missing");
        return -1;
    }
    s_nsec = s_part->size / SECTOR;

    /* newest = valid sector with the highest seq; the ring is contiguous behind it */
    bool any = false;
    uint32_t newest = 0, best = 0;
    for (uint32_t i = 0; i < s_nsec; i++) {
        sec_hdr_t h;
        if (read_hdr(i, &h) && (!any || h.seq > best)) {
            any = true;
            best = h.seq;
            newest = i;
        }
    }
    if (!any) {
        s_oldest = 0;
        s_used = 1;
        s_fill = 0;
        s_seq = 1;
        s_counted = s_animals = 0;
        return start_sector(0, s_seq);
    }
    s_seq = best;
    s_used = 1;
    s_oldest = newest;
    while (s_used < s_nsec) { /* walk backwards while seq decreases by one */
        uint32_t prev = (s_oldest + s_nsec - 1) % s_nsec;
        sec_hdr_t h;
        if (!read_hdr(prev, &h) || h.seq != best - s_used) {
            break;
        }
        s_oldest = prev;
        s_used++;
    }
    s_counted = s_animals = 0;
    for (uint32_t i = 0; i < s_used; i++) {
        uint32_t sec = (s_oldest + i) % s_nsec;
        uint32_t n = count_in_sector(sec, 1);
        if (sec == newest) {
            s_fill = n;
        }
    }
    ESP_LOGI(TAG, "%u records (%" PRIu32 " events, %" PRIu32 " animals), capacity %u", (unsigned)events_count(),
             s_counted, s_animals,
             (unsigned)events_capacity());
    return 0;
}

int events_append(const ev_rec_t *r)
{
    if (!s_part) {
        return -1;
    }
    if (s_fill >= PER_SECTOR) {
        uint32_t next = (s_oldest + s_used) % s_nsec;
        if (s_used == s_nsec) { /* full: drop the oldest sector */
            count_in_sector(s_oldest, -1);
            s_oldest = (s_oldest + 1) % s_nsec;
            s_used--;
        }
        if (start_sector(next, s_seq + 1) != 0) {
            return -1;
        }
        s_seq++;
        s_used++;
        s_fill = 0;
    }
    uint32_t newest = (s_oldest + s_used - 1) % s_nsec;
    uint32_t addr = sec_addr(newest) + (1 + s_fill) * sizeof(ev_rec_t);
    if (esp_partition_write(s_part, addr, r, sizeof(*r)) != ESP_OK) {
        return -1;
    }
    s_fill++;
    account(r, 1);
    return 0;
}

size_t events_count(void)
{
    return s_part ? (size_t)(s_used - 1) * PER_SECTOR + s_fill : 0;
}

size_t events_capacity(void)
{
    return s_part ? (size_t)s_nsec * PER_SECTOR : 0;
}

uint32_t events_counted(void)
{
    return s_counted;
}

uint32_t events_animals(void)
{
    return s_animals;
}

uint8_t events_last_group(void)
{
    return s_last_group;
}

bool events_get(size_t idx, ev_rec_t *r)
{
    if (idx >= events_count()) {
        return false;
    }
    uint32_t sec = (s_oldest + (uint32_t)(idx / PER_SECTOR)) % s_nsec;
    uint32_t slot = 1 + (uint32_t)(idx % PER_SECTOR);
    return esp_partition_read(s_part, sec_addr(sec) + slot * sizeof(ev_rec_t), r, sizeof(*r)) == ESP_OK;
}

uint32_t events_nr(size_t idx)
{
    /* sector seq starts at 1 and every sector but the newest is full */
    return (s_seq - s_used) * (uint32_t)PER_SECTOR + (uint32_t)idx + 1;
}

uint32_t events_mark(void)
{
    nvs_handle_t h;
    uint32_t v = 0;
    if (nvs_open("events", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "mark", &v);
        nvs_close(h);
    }
    return v;
}

int events_set_mark(uint32_t nr)
{
    nvs_handle_t h;
    if (nvs_open("events", NVS_READWRITE, &h) != ESP_OK) {
        return -1;
    }
    esp_err_t err = nvs_set_u32(h, "mark", nr);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK ? 0 : -1;
}

int events_clear(void)
{
    if (!s_part) {
        return -1;
    }
    for (uint32_t i = 0; i < s_used; i++) { /* only the used sectors, the rest has no valid header */
        esp_partition_erase_range(s_part, sec_addr((s_oldest + i) % s_nsec), SECTOR);
    }
    /* the sequence continues, so record numbers stay unique across a clear */
    s_oldest = 0;
    s_used = 1;
    s_fill = 0;
    s_seq++;
    s_counted = s_animals = 0;
    /* erased on purpose: do not report the erased records as "overwritten before export" */
    uint32_t last_before = (s_seq - 1) * (uint32_t)PER_SECTOR;
    if (events_mark() < last_before) {
        events_set_mark(last_before);
    }
    return start_sector(0, s_seq);
}
