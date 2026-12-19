
#include <windows.h>
#include <string.h>
#include <stddef.h>

/* Readings are written next to DcTester.exe as agent-reading.json.
   Agents can read that file; they do not need the window. */

#define MAX_RAW 256

typedef struct Transfer {
    void *dev_handle;
    unsigned char flags;
    unsigned char endpoint;
    unsigned char type;
    unsigned char pad;
    unsigned int timeout;
    int status;
    int length;
    int actual_length;
    void (WINAPI *callback)(struct Transfer *);
    void *user_data;
    unsigned char *buffer;
    int num_iso_packets;
} Transfer;

typedef char assert_callback[(offsetof(Transfer, callback) == 24) ? 1 : -1];
typedef char assert_buffer[(offsetof(Transfer, buffer) == 32) ? 1 : -1];

typedef int (WINAPI *xfer_fn)(void *, unsigned char, unsigned char *, int, int *, unsigned int);
typedef int (WINAPI *ctrl_fn)(void *, unsigned char, unsigned char, unsigned short, unsigned short, unsigned char *, unsigned short, unsigned int);
typedef int (WINAPI *submit_fn)(Transfer *);
typedef void (WINAPI *cb_fn)(Transfer *);

void ensure_init(void);
#define TRAMP(name) \
    void *real_##name = 0; \
    __attribute__((dllexport)) int name(void) { \
        asm("call ensure_init"); \
        asm("jmp *real_" #name); \
        return 0; \
    }

/* build.py replaces the next line with one TRAMP() per libusb export. */
__TRAMPS__
void *real_libusb_interrupt_transfer = 0;
void *real_libusb_bulk_transfer = 0;
void *real_libusb_control_transfer = 0;
void *real_libusb_submit_transfer = 0;

static CRITICAL_SECTION g_cs;
static int g_cs_ready = 0;
static HINSTANCE g_self = 0;
static WCHAR g_json[MAX_PATH];
static WCHAR g_tmp[MAX_PATH];
static unsigned g_seq = 0;
static DWORD g_last_ms = 0;
static int g_ready = 0;

typedef struct Slot {
    int used;
    cb_fn cb;
    void *user;
} Slot;

#define NSLOTS 32
static Slot g_slots[NSLOTS];

static void wcopy(WCHAR *d, const WCHAR *s) {
    while ((*d++ = *s++) != 0) {}
}
static void wcat(WCHAR *d, const WCHAR *s) {
    while (*d) d++;
    while ((*d++ = *s++) != 0) {}
}

typedef struct Buf {
    char *s;
    int n;
    int cap;
} Buf;

static void bch(Buf *b, char c) {
    if (b->n + 1 < b->cap) b->s[b->n++] = c;
}
static void bstr(Buf *b, const char *t) {
    while (*t) bch(b, *t++);
}
static void bu64(Buf *b, unsigned long long v) {
    char tmp[24];
    int n = 0;
    int j;
    if (v == 0) { bch(b, '0'); return; }
    while (v && n < 24) { tmp[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    for (j = n - 1; j >= 0; j--) bch(b, tmp[j]);
}
static void bint(Buf *b, int v) {
    if (v < 0) { bch(b, '-'); v = -v; }
    bu64(b, (unsigned long long)v);
}
static void bfixed(Buf *b, double v, int digits) {
    double scale = 1.0;
    unsigned long long ip;
    unsigned long long div = 1;
    unsigned long long frac;
    int i;
    int neg = 0;
    char tmp[24];
    int n = 0;
    int j;
    char f[8];
    if (v < 0) { neg = 1; v = -v; }
    for (i = 0; i < digits; i++) { scale *= 10.0; div *= 10ULL; }
    ip = (unsigned long long)(v * scale + 0.5);
    frac = ip % div;
    ip = ip / div;
    if (neg) bch(b, '-');
    if (ip == 0) tmp[n++] = '0';
    while (ip && n < 24) { tmp[n++] = (char)('0' + (int)(ip % 10)); ip /= 10; }
    for (j = n - 1; j >= 0; j--) bch(b, tmp[j]);
    bch(b, '.');
    for (i = digits - 1; i >= 0; i--) { f[i] = (char)('0' + (int)(frac % 10)); frac /= 10; }
    for (i = 0; i < digits; i++) bch(b, f[i]);
}
static void bhex(Buf *b, const unsigned char *p, int n) {
    static const char *H = "0123456789ABCDEF";
    int i;
    for (i = 0; i < n; i++) {
        bch(b, H[p[i] >> 4]);
        bch(b, H[p[i] & 15]);
    }
}

static unsigned long long unix_ms(void) {
    FILETIME ft;
    unsigned long long t;
    GetSystemTimeAsFileTime(&ft);
    t = ((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t - 116444736000000000ULL) / 10000ULL;
}

static unsigned long be24(const unsigned char *p) {
    return ((unsigned long)p[0] << 16) | ((unsigned long)p[1] << 8) | p[2];
}
static unsigned long be32u(const unsigned char *p) {
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3];
}
static unsigned long be16u(const unsigned char *p) {
    return ((unsigned long)p[0] << 8) | p[1];
}
static unsigned long le32u(const unsigned char *p) {
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static int checksum_ok(const unsigned char *f, int n) {
    int i;
    int s = 0;
    for (i = 2; i < n - 1; i++) s = (s + f[i]) & 0xff;
    return ((s ^ 0x44) & 0xff) == f[n - 1];
}

typedef struct Reading {
    int parsed;
    int plausible;
    const char *how;
    double voltage_v, current_a, power_w, energy_wh, capacity_mah, temperature_c;
    int has_energy, has_capacity, has_temp, has_runtime;
    int runtime_s;
} Reading;

static void decode_ff55(const unsigned char *f, Reading *r) {
    unsigned dev = f[3];
    if (dev == 0x03) {
        r->how = "ff55-type03";
        r->voltage_v = be24(f + 4) / 100.0;
        r->current_a = be24(f + 7) / 100.0;
        r->power_w = r->voltage_v * r->current_a;
        r->capacity_mah = (double)be24(f + 10);
        r->has_capacity = 1;
        r->energy_wh = be32u(f + 13) / 100.0;
        r->has_energy = 1;
        r->temperature_c = (double)be16u(f + 0x15);
        r->has_temp = 1;
        r->runtime_s = (int)be16u(f + 0x17) * 3600 + f[0x19] * 60 + f[0x1A];
        r->has_runtime = 1;
        r->parsed = 1;
    } else if (dev == 0x02) {
        r->how = "ff55-type02";
        r->voltage_v = be24(f + 4) / 10.0;
        r->current_a = be24(f + 7) / 1000.0;
        r->power_w = be24(f + 10) / 10.0;
        r->energy_wh = be32u(f + 13) / 100.0;
        r->has_energy = 1;
        r->temperature_c = (double)be16u(f + 0x18);
        r->has_temp = 1;
        r->runtime_s = (int)be16u(f + 0x1A) * 3600 + f[0x1C] * 60 + f[0x1D];
        r->has_runtime = 1;
        r->parsed = 1;
    }
}

static int parse_reading(const unsigned char *d, int n, Reading *r) {
    int i;
    memset(r, 0, sizeof(*r));
    r->how = "raw";
    for (i = 0; i + 36 <= n; i++) {
        if (d[i] == 0xFF && d[i + 1] == 0x55 && d[i + 2] == 0x01 &&
            (d[i + 3] == 0x02 || d[i + 3] == 0x03) && checksum_ok(d + i, 36)) {
            decode_ff55(d + i, r);
            if (r->parsed) break;
        }
    }
    /* B50 USB HID: 64-byte report, AA 40 .. 05, V/I/W are little-endian
       counts of a millionth (12.101531 V is the integer 12101531). */
    if (!r->parsed && n >= 20 && d[0] == 0xAA && d[1] == 0x40 && d[3] == 0x05) {
        r->how = "b50-hid";
        r->voltage_v = le32u(d + 8) / 1000000.0;
        r->current_a = le32u(d + 12) / 1000000.0;
        r->power_w = le32u(d + 16) / 1000000.0;
        r->parsed = 1;
    }
    if (!r->parsed) {
        for (i = 0; i + 44 <= n; i++) {
            if (d[i] == 0xAA && d[i + 1] == 0x05 && d[i + 3] == 0x05) {
                r->how = "aa05-live";
                r->voltage_v = le32u(d + i + 8) / 1000.0;
                r->current_a = le32u(d + i + 12) / 1000.0;
                r->power_w = le32u(d + i + 16) / 1000.0;
                r->energy_wh = le32u(d + i + 24) / 1000.0;
                r->has_energy = 1;
                r->capacity_mah = le32u(d + i + 28) / 1000.0;
                r->has_capacity = 1;
                if (i + 44 <= n) {
                    r->temperature_c = le32u(d + i + 36) / 1000.0;
                    r->has_temp = 1;
                }
                r->parsed = 1;
                break;
            }
        }
    }
    if (r->parsed) {
        r->plausible = (r->voltage_v >= 0.0 && r->voltage_v <= 120.0 &&
                        r->current_a >= -30.0 && r->current_a <= 30.0 &&
                        r->power_w >= -1000.0 && r->power_w <= 2000.0);
    }
    return r->parsed;
}

static void set_paths(HINSTANCE h) {
    WCHAR path[MAX_PATH];
    DWORD n;
    WCHAR *slash;
    n = GetModuleFileNameW(h, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    slash = path + n;
    while (slash > path && *slash != L'\\' && *slash != L'/') slash--;
    *slash = 0;
    wcopy(g_json, path);
    wcat(g_json, L"\\agent-reading.json");
    wcopy(g_tmp, path);
    wcat(g_tmp, L"\\agent-reading.json.tmp");
}

static void write_file(const char *text, int len) {
    HANDLE h;
    DWORD wrote = 0;
    if (!g_json[0]) return;
    h = CreateFileW(g_tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, text, (DWORD)len, &wrote, NULL);
    CloseHandle(h);
    MoveFileExW(g_tmp, g_json, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

static void emit_json(const char *status, const char *via, int endpoint,
                      const unsigned char *raw, int rawlen, Reading *r) {
    char mem[4096];
    Buf b;
    int ok = 0;
    b.s = mem;
    b.n = 0;
    b.cap = (int)sizeof(mem);
    if (r && r->parsed && r->plausible) ok = 1;
    bstr(&b, "{\"schema\":1,\"ok\":");
    bstr(&b, ok ? "true" : "false");
    bstr(&b, ",\"status\":\"");
    bstr(&b, status);
    bstr(&b, "\",\"seq\":");
    bu64(&b, g_seq);
    bstr(&b, ",\"updated_unix_ms\":");
    bu64(&b, unix_ms());
    bstr(&b, ",\"pid\":");
    bu64(&b, GetCurrentProcessId());
    bstr(&b, ",\"via\":\"");
    if (via) bstr(&b, via);
    bstr(&b, "\",\"endpoint\":");
    if (endpoint < 0) bstr(&b, "null"); else bint(&b, endpoint);
    bstr(&b, ",\"parse\":\"");
    bstr(&b, (r && r->how) ? r->how : "");
    bstr(&b, "\",\"voltage_v\":");
    if (r && r->parsed) bfixed(&b, r->voltage_v, 6); else bstr(&b, "null");
    bstr(&b, ",\"current_a\":");
    if (r && r->parsed) bfixed(&b, r->current_a, 6); else bstr(&b, "null");
    bstr(&b, ",\"power_w\":");
    if (r && r->parsed) bfixed(&b, r->power_w, 6); else bstr(&b, "null");
    bstr(&b, ",\"capacity_mah\":");
    if (r && r->has_capacity) bfixed(&b, r->capacity_mah, 3); else bstr(&b, "null");
    bstr(&b, ",\"energy_wh\":");
    if (r && r->has_energy) bfixed(&b, r->energy_wh, 4); else bstr(&b, "null");
    bstr(&b, ",\"temperature_c\":");
    if (r && r->has_temp) bfixed(&b, r->temperature_c, 2); else bstr(&b, "null");
    bstr(&b, ",\"runtime_s\":");
    if (r && r->has_runtime) bint(&b, r->runtime_s); else bstr(&b, "null");
    bstr(&b, ",\"raw_hex\":\"");
    if (raw && rawlen > 0) {
        if (rawlen > 96) rawlen = 96;
        bhex(&b, raw, rawlen);
    }
    bstr(&b, "\"}\n");
    bch(&b, 0);
    write_file(mem, b.n - 1);
}

static void publish(const char *via, int endpoint, const unsigned char *data, int n) {
    Reading r;
    DWORD now;
    char status[32];
    if (!g_ready || !data || n <= 0) return;
    if (n > MAX_RAW) n = MAX_RAW;
    now = GetTickCount();
    if (g_cs_ready) EnterCriticalSection(&g_cs);
    if (g_seq != 0 && (DWORD)(now - g_last_ms) < 100) {
        if (g_cs_ready) LeaveCriticalSection(&g_cs);
        return;
    }
    g_last_ms = now;
    g_seq++;
    parse_reading(data, n, &r);
    if (!r.parsed) {
        lstrcpyA(status, "raw");
    } else if (!r.plausible) {
        lstrcpyA(status, "parsed-implausible");
    } else {
        lstrcpyA(status, "live");
    }
    emit_json(status, via, endpoint, data, n, &r);
    if (g_cs_ready) LeaveCriticalSection(&g_cs);
}

static void WINAPI my_cb(Transfer *t) {
    Slot *s;
    cb_fn cb;
    void *user;
    if (!t) return;
    s = (Slot *)t->user_data;
    cb = s->cb;
    user = s->user;
    t->callback = cb;
    t->user_data = user;
    s->used = 0;
    if (t->status == 0 && t->buffer && t->actual_length > 0 && (t->endpoint & 0x80))
        publish("submit", t->endpoint, t->buffer, t->actual_length);
    if (cb) cb(t);
}

static Slot *alloc_slot(void) {
    int i;
    for (i = 0; i < NSLOTS; i++) {
        if (!g_slots[i].used) {
            g_slots[i].used = 1;
            return &g_slots[i];
        }
    }
    return 0;
}

__attribute__((dllexport)) int WINAPI libusb_interrupt_transfer(
    void *dev, unsigned char ep, unsigned char *data, int length, int *actual, unsigned int timeout) {
    int rc;
    xfer_fn fn;
    ensure_init();
    fn = (xfer_fn)real_libusb_interrupt_transfer;
    if (!fn) return -1;
    rc = fn(dev, ep, data, length, actual, timeout);
    if (rc == 0 && data && actual && *actual > 0 && (ep & 0x80))
        publish("interrupt", ep, data, *actual);
    return rc;
}

__attribute__((dllexport)) int WINAPI libusb_bulk_transfer(
    void *dev, unsigned char ep, unsigned char *data, int length, int *actual, unsigned int timeout) {
    int rc;
    xfer_fn fn;
    ensure_init();
    fn = (xfer_fn)real_libusb_bulk_transfer;
    if (!fn) return -1;
    rc = fn(dev, ep, data, length, actual, timeout);
    if (rc == 0 && data && actual && *actual > 0 && (ep & 0x80))
        publish("bulk", ep, data, *actual);
    return rc;
}

__attribute__((dllexport)) int WINAPI libusb_control_transfer(
    void *dev, unsigned char bm, unsigned char req, unsigned short val, unsigned short idx,
    unsigned char *data, unsigned short len, unsigned int timeout) {
    int rc;
    ctrl_fn fn;
    ensure_init();
    fn = (ctrl_fn)real_libusb_control_transfer;
    if (!fn) return -1;
    rc = fn(dev, bm, req, val, idx, data, len, timeout);
    if (rc > 0 && data && (bm & 0x80))
        publish("control", bm, data, rc);
    return rc;
}

__attribute__((dllexport)) int WINAPI libusb_submit_transfer(Transfer *t) {
    submit_fn fn;
    Slot *s;
    ensure_init();
    fn = (submit_fn)real_libusb_submit_transfer;
    if (!fn) return -1;
    if (g_cs_ready) EnterCriticalSection(&g_cs);
    if (t && t->callback && t->callback != my_cb && (t->endpoint & 0x80)) {
        s = alloc_slot();
        if (s) {
            s->cb = t->callback;
            s->user = t->user_data;
            t->callback = my_cb;
            t->user_data = s;
        }
    }
    if (g_cs_ready) LeaveCriticalSection(&g_cs);
    return fn(t);
}

static void bind_all(HMODULE mod) {
/* build.py replaces __BINDS__ with GetProcAddress calls. */
__BINDS__
}

/* Load the real libusb on the first API call, not inside DllMain.
   LoadLibrary from DllMain deadlocks while Windows is still resolving imports. */
void ensure_init(void) {
    HMODULE mod;
    if (g_ready) return;
    if (g_cs_ready) EnterCriticalSection(&g_cs);
    if (!g_ready) {
        mod = LoadLibraryA("libusb_orig.dll");
        if (!mod) {
            emit_json("error-load-libusb", "", -1, 0, 0, 0);
        } else {
            bind_all(mod);
            g_ready = 1;
        }
    }
    if (g_cs_ready) LeaveCriticalSection(&g_cs);
}

__attribute__((dllexport)) BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(h);
    g_self = h;
    InitializeCriticalSection(&g_cs);
    g_cs_ready = 1;
    set_paths(h);
    emit_json("waiting", "", -1, 0, 0, 0);
    return TRUE;
}
