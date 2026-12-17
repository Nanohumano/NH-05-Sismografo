/*
 * Sismografo — NANOHUMANO LABS app for ESP32_P4_Launcher (M5Stack Tab5, 1280x720).
 *
 * Dos pestañas:
 *   SISMO: sismografo local con el acelerometro BMI270 de la Tab5. Sismograma en vivo,
 *          pico (PGA) y ALERTA visual (borde rojo parpadeante) + sonora (sirena) al
 *          superar el umbral de sacudida.
 *   MAPA:  mapa de terremotos (USGS, sin API key) con tres zooms:
 *            Mundo    — ultimas 24h, M2.5+, con los continentes.
 *            Espana   — 7 dias, M1.5+, peninsula + alrededores con la costa.
 *            Baleares — 30 dias, M1+, las islas con su contorno.
 *
 * El BMI270 es de movil: capta sacudidas fuertes/cercanas, no terremotos lejanos o
 * pequeños. Calibracion: 32768 = 0 g, 4096 cuentas por g.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nh.h"
#include "world_map.h"
#include "europe_map.h"
#include "iberia_map.h"

PAPP_MANIFEST(.id = "nanohumano.sismografo", .name = "Sismografo", .version = PAPP_APP_VERSION, .main_stack = 16384);

#define W UI_W
#define H UI_H

static int s_mode;                 /* 0 = sismo, 1 = mapa, 2 = registro */
static int s_zoom;                 /* 0 = mundo, 1 = europa, 2 = espana, 3 = baleares */
static volatile bool s_quit;
static volatile bool s_alarm;

enum { ID_SCALE = 1, ID_RESET = 10, ID_MODE = 20, ID_ZOOM = 30 };

/* ── Registro de sacudidas: se guarda en la SD para que quede al apagar ──── */
#define LOGMAX   40
#define LOGPATH  "/sd/apps/NH Labs/sismografo/eventos.csv"
typedef struct { int64_t t; float peak; } evt_t;   /* hora unix + pico en mg */
static evt_t s_log[LOGMAX];   /* el mas reciente primero */
static int   s_nlog;
static int64_t s_tz_off;      /* segundos: hora local - UTC, para mostrar la hora del reloj */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* ════════════════════════════════════════════════════════════════════════
 *  MODO SISMO — acelerometro BMI270
 * ════════════════════════════════════════════════════════════════════════ */
#define FS       100
#define SECS      12
#define NS   (FS * SECS)

static papp_mutex_t *s_mx;
static float   s_wave[NS];
static int     s_head, s_count;
static float   s_now_mg, s_env_mg, s_peak_mg;
static int64_t s_peak_at;
static volatile bool s_reset, s_noimu;
static int s_scale = 1;
static const int SCALES[3] = { 50, 200, 1000 };
#define TH_MOVE   20.f
#define TH_QUAKE  80.f

static int sample_thread(void *arg)
{
    (void)arg;
    bool first = true;
    float base = 1.f;
    while (!s_quit && !papp_exit_requested()) {
        int rx = papp_input_analog(PAPP_ANALOG_ACCEL_X);
        int ry = papp_input_analog(PAPP_ANALOG_ACCEL_Y);
        int rz = papp_input_analog(PAPP_ANALOG_ACCEL_Z);
        if (rx < 0 || ry < 0 || rz < 0) { s_noimu = true; papp_delay_ms(200); continue; }
        s_noimu = false;
        float gx = (rx - 32768) / 4096.f, gy = (ry - 32768) / 4096.f, gz = (rz - 32768) / 4096.f;
        float m = sqrtf(gx * gx + gy * gy + gz * gz);
        if (first) { base = m; first = false; }
        base += 0.01f * (m - base);
        float mg = (m - base) * 1000.f, amg = fabsf(mg);
        papp_mutex_lock(s_mx);
        if (s_reset) { s_peak_mg = 0; s_peak_at = 0; s_reset = false; }
        s_wave[s_head] = mg;
        s_head = (s_head + 1) % NS;
        if (s_count < NS) s_count++;
        s_now_mg = mg;
        s_env_mg *= 0.95f;
        if (amg > s_env_mg) s_env_mg = amg;
        if (amg > s_peak_mg) { s_peak_mg = amg; s_peak_at = papp_time_us(); }
        s_alarm = s_env_mg > TH_QUAKE;
        papp_mutex_unlock(s_mx);
        papp_delay_ms(1000 / FS);
    }
    return 0;
}

#define STX  48
#define STW  1184
#define STY  150
#define STH  240
#define STMID (STY + STH / 2)
static float s_draw[STW];

static void draw_strip(uint16_t col)
{
    papp_mutex_lock(s_mx);
    int n = s_count < STW ? s_count : STW;
    int start = ((s_head - n) % NS + NS) % NS;
    for (int i = 0; i < n; i++) s_draw[i] = s_wave[(start + i) % NS];
    papp_mutex_unlock(s_mx);

    ui_line(STX, STMID, STX + STW, STMID, 1, C_BORDER);
    ui_line(STX, STMID - STH / 4, STX + STW, STMID - STH / 4, 1, C_GRID);
    ui_line(STX, STMID + STH / 4, STX + STW, STMID + STH / 4, 1, C_GRID);
    char b[16];
    snprintf(b, sizeof(b), "+-%d mg", SCALES[s_scale]);
    ui_text_l(ui_small, STX + 8, STY + 18, b, C_FAINT);

    float k = (STH / 2) / (float)SCALES[s_scale];
    int x0 = STX + STW - n, step = n / 400;
    if (step < 1) step = 1;
    int prevx = 0;
    float py = 0;
    bool have = false;
    for (int i = 0; i < n; i += step) {
        float v = s_draw[i];
        for (int j = 1; j < step && i + j < n; j++)
            if (fabsf(s_draw[i + j]) > fabsf(v)) v = s_draw[i + j];
        float y = STMID - clampf(v * k, -STH / 2, STH / 2);
        int x = x0 + i;
        if (have) ui_line(prevx, py, x, y, 2, col);
        prevx = x; py = y; have = true;
    }
}

static void big_value(int cx, int top, int v, const char *unit, uint16_t c)
{
    char b[16];
    snprintf(b, sizeof(b), "%d", v);
    int bw = nh_big_w(false, b);
    int ux = nh_big(false, cx - (bw + 8 + ui_text_w(ui_med, unit)) / 2, top, b, c);
    ui_text_l(ui_med, ux + 8, top + nh_big_h(false) - 22, unit, C_FAINT);
}

static void draw_card_now(int x, int w, float env, uint16_t col)
{
    nh_card(x, 428, w, 272);
    nh_text_spaced(ui_small, x + 24, 460, "AHORA", C_MINT, 3);
    big_value(x + w / 2, 486, (int)lroundf(env), "mg", col);
    int bx = x + 24, bw = w - 48, by = 636, bh = 18;
    ui_rrect(bx, by, bw, bh, bh / 2, C_RAISED);
    float frac = clampf(env / SCALES[s_scale], 0, 1);
    if (frac > 0.02f) ui_rrect(bx, by, (int)(bw * frac), bh, bh / 2, col);
    ui_text_c(ui_small, x + w / 2, 678, "aceleracion del suelo", C_FAINT);
}

static void draw_card_peak(int x, int w, float peak, int64_t pat, int64_t now)
{
    nh_card(x, 428, w, 272);
    nh_text_spaced(ui_small, x + 24, 460, "PICO", C_MINT, 3);
    big_value(x + w / 2, 486, (int)lroundf(peak), "mg", C_TEXT);
    char b[32];
    if (pat) {
        int secs = (int)((now - pat) / 1000000);
        if (secs < 1) snprintf(b, sizeof(b), "ahora mismo");
        else if (secs < 90) snprintf(b, sizeof(b), "hace %d s", secs);
        else snprintf(b, sizeof(b), "hace %d min", secs / 60);
    } else snprintf(b, sizeof(b), "sin picos todavia");
    ui_text_c(ui_small, x + w / 2, 636, b, C_FAINT);
    int rw = 160, rh = 44, rx = x + w / 2 - rw / 2, ry = 656;
    ui_rrect(rx, ry, rw, rh, rh / 2, ui_pressed_color(ID_RESET, C_RAISED));
    ui_text_c(ui_small, x + w / 2, ry + rh / 2, "Reiniciar", C_DIM);
    ui_hit(rx, ry, rw, rh, ID_RESET, UI_TAP);
}

static void draw_card_state(int x, int w, int st, uint16_t col, int64_t now)
{
    bool blink = st == 2 && ((now / 300000) & 1);
    nh_card(x, 428, w, 272);
    if (st == 2) ui_rrect(x + 2, 430, w - 4, 268, 18, ui_mix(C_RED, C_PANEL, blink ? 120 : 60));
    nh_text_spaced(ui_small, x + 24, 460, "ESTADO", C_MINT, 3);
    const char *word = st == 0 ? "TRANQUILO" : (st == 1 ? "MOVIMIENTO" : "SACUDIDA");
    ui_disc(x + w / 2, 540, 30, col, st == 2 && blink ? 255 : 200);
    ui_disc(x + w / 2, 540, 14, C_INK, 255);
    ui_text_c(ui_large, x + w / 2, 626, word, col);
    ui_text_c(ui_small, x + w / 2, 672, st == 0 ? "todo en calma" : (st == 1 ? "se nota algo" : "temblor fuerte"), C_FAINT);
}

static void draw_sismo(void)
{
    int64_t now = papp_time_us();
    papp_mutex_lock(s_mx);
    float env = s_env_mg, peak = s_peak_mg;
    int64_t pat = s_peak_at;
    bool noimu = s_noimu;
    papp_mutex_unlock(s_mx);

    if (noimu) {
        nh_card(24, 96, W - 48, 604);
        ui_text_c(ui_large, W / 2, 360, "Esta placa no tiene acelerometro", C_DIM);
        ui_text_c(ui_med, W / 2, 410, "o el launcher es demasiado antiguo", C_FAINT);
        return;
    }

    int st = env < TH_MOVE ? 0 : (env < TH_QUAKE ? 1 : 2);
    uint16_t col = st == 0 ? C_MINT : (st == 1 ? C_ORANGE : C_RED);

    nh_card(24, 96, W - 48, 316);
    nh_text_spaced(ui_small, 48, 124, "SISMOGRAMA", C_MINT, 3);
    for (int i = 0; i < 3; i++) {
        int bw = 96, gap = 8, bh = 40, by = 108;
        int bx = (W - 24) - (bw * 3 + gap * 2) + i * (bw + gap);
        bool on = i == s_scale;
        ui_rrect(bx, by, bw, bh, bh / 2, ui_pressed_color(ID_SCALE + i, on ? C_MINT : C_RAISED));
        char b[12];
        snprintf(b, sizeof(b), "%d", SCALES[i]);
        ui_text_c(ui_small, bx + bw / 2, by + bh / 2, b, on ? C_INK : C_DIM);
        ui_hit(bx, by - 6, bw, bh + 12, ID_SCALE + i, UI_TAP);
    }
    draw_strip(col);

    int cw = (W - 48 - 2 * 16) / 3;
    draw_card_now(24, cw, env, col);
    draw_card_peak(24 + cw + 16, cw, peak, pat, now);
    draw_card_state(24 + 2 * (cw + 16), cw, st, col, now);
}

/* ════════════════════════════════════════════════════════════════════════
 *  MAPA — terremotos USGS (GeoJSON, sin API key)
 * ════════════════════════════════════════════════════════════════════════ */
#define QFEED  "https://earthquake.usgs.gov/earthquakes/feed/v1.0/summary/2.5_day.geojson"
#define QBASE  "https://earthquake.usgs.gov/fdsnws/event/1.0/query?format=geojson"
#define MAXQ   220
#define EUMAX  160
#define SMAXQ   80

typedef struct { float mag, lon, lat, depth; int64_t t_ms; char place[44]; } quake_t;

static papp_mutex_t *s_qmx;
static quake_t  s_q[MAXQ];    static int s_nq;   static char s_qstatus[48]   = "Conectando...";
static quake_t  s_eu[EUMAX];  static int s_neu;  static char s_eustatus[48]  = "Conectando...";
static quake_t  s_es[SMAXQ];  static int s_nes;  static char s_esstatus[48]  = "Conectando...";
static quake_t  s_bal[SMAXQ]; static int s_nbal; static char s_balstatus[48] = "Conectando...";
static quake_t  s_tmp[MAXQ];

static int64_t days_from_civil(int y, int m, int d)   /* fecha -> dias desde 1970 (Hinnant) */
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* USGS da la hora como ms epoch (numero); EMSC como ISO "YYYY-MM-DDTHH:MM:SS" */
static int64_t parse_time(const char *o)
{
    const char *v = nh_jval(o, "time");
    if (!v) return 0;
    if (*v == '"') {
        int Y, M, D, h = 0, mi = 0;
        double se = 0;
        if (sscanf(v + 1, "%d-%d-%dT%d:%d:%lf", &Y, &M, &D, &h, &mi, &se) >= 3)
            return (days_from_civil(Y, M, D) * 86400 + h * 3600 + mi * 60 + (int)se) * 1000LL;
        return 0;
    }
    return (int64_t)strtod(v, NULL);
}

static int parse_feed(const char *url, quake_t *tmp, int maxn, int *err)
{
    int st = 0;
    char *js = nh_http_get(url, &st);
    if (st != 200 || !js) { *err = st; free(js); return -1; }
    int n = 0;
    char *p = strstr(js, "\"features\"");
    if (p) p = strchr(p, '[');
    while (p && n < maxn) {
        char *o = strchr(p, '{');
        if (!o) break;
        int depth = 0;
        char *q = o;
        for (; *q; q++) {
            if (*q == '[') { char *e = strchr(q, ']'); if (e) q = e; else break; }
            else if (*q == '{') depth++;
            else if (*q == '}' && --depth == 0) break;
        }
        if (*q != '}') break;
        char keep = q[1];
        q[1] = 0;
        quake_t *k = &tmp[n];
        memset(k, 0, sizeof(*k));
        double v;
        bool ok = nh_jnum(o, "mag", &v);
        k->mag = (float)v;
        /* lugar: USGS "place", EMSC "flynn_region" */
        if (!nh_jstr(o, "place", k->place, sizeof(k->place)) || !k->place[0])
            nh_jstr(o, "flynn_region", k->place, sizeof(k->place));
        k->t_ms = parse_time(o);
        /* coordenadas: EMSC en properties (lon/lat/depth), USGS en el array geometry */
        if (nh_jnum(o, "lon", &v)) {
            k->lon = (float)v;
            if (nh_jnum(o, "lat", &v)) k->lat = (float)v;
            if (nh_jnum(o, "depth", &v)) k->depth = (float)fabs(v);
        } else {
            char *c = strstr(o, "\"coordinates\"");
            if (c && (c = strchr(c, '['))) {
                k->lon = (float)strtod(c + 1, &c);
                if (*c == ',') c++;
                k->lat = (float)strtod(c, &c);
                if (*c == ',') c++;
                k->depth = (float)fabs(strtod(c, &c));
            }
        }
        q[1] = keep;
        if (ok) n++;
        p = q + 1;
    }
    free(js);
    *err = 0;
    return n;
}

static void ymd(int64_t days, int *Y, int *M, int *D)   /* dias desde 1970 -> fecha (Hinnant) */
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp + (mp < 10 ? 3 : -9);
    *Y = (int)(y + (m <= 2)); *M = (int)m; *D = (int)d;
}

static void days_ago_date(int days, char *out, size_t n)
{
    int64_t now_s = 0;
    papp_utc_time(&now_s);
    if (now_s <= 0) { out[0] = 0; return; }
    int Y, M, D;
    ymd((now_s - (int64_t)days * 86400) / 86400, &Y, &M, &D);
    snprintf(out, n, "%04d-%02d-%02d", Y, M, D);
}

static void world_fetch(void)
{
    int err, n = parse_feed(QFEED, s_tmp, MAXQ, &err);
    papp_mutex_lock(s_qmx);
    if (n < 0) snprintf(s_qstatus, sizeof(s_qstatus), err <= 0 ? "Sin conexion" : "Error %d", err);
    else { memcpy(s_q, s_tmp, n * sizeof(quake_t)); s_nq = n;
           if (!n) snprintf(s_qstatus, sizeof(s_qstatus), "Sin sismos M2.5+ (24h)"); else s_qstatus[0] = 0; }
    papp_mutex_unlock(s_qmx);
}

/* consulta EMSC (euro-mediterraneo, con sismos pequeños que USGS no tiene) acotada a una caja */
static void region_fetch(quake_t *dst, int maxn, int *cnt, char *status, size_t slen,
                         const char *box, float minmag, int days, int limit, const char *emptymsg)
{
    char date[32];
    days_ago_date(days, date, sizeof(date));
    char url[320];
    snprintf(url, sizeof(url),
             "https://www.seismicportal.eu/fdsnws/event/1/query?format=json&%s&minmag=%.1f&limit=%d%s%s",
             box, minmag, limit, date[0] ? "&start=" : "", date);
    int err, n = parse_feed(url, s_tmp, maxn, &err);
    papp_mutex_lock(s_qmx);
    if (n < 0) snprintf(status, slen, err <= 0 ? "Sin conexion" : "Error %d", err);
    else { memcpy(dst, s_tmp, n * sizeof(quake_t)); *cnt = n;
           if (!n) snprintf(status, slen, "%s", emptymsg); else status[0] = 0; }
    papp_mutex_unlock(s_qmx);
}

static int fetch_thread(void *arg)
{
    (void)arg;
    while (!s_quit && !papp_exit_requested()) {
        world_fetch();
        region_fetch(s_eu, EUMAX, &s_neu, s_eustatus, sizeof(s_eustatus),
                     "minlat=34&maxlat=62&minlon=-13&maxlon=32", 3.0f, 21, 150,
                     "Sin sismos M3+ (21 dias)");
        region_fetch(s_es, SMAXQ, &s_nes, s_esstatus, sizeof(s_esstatus),
                     "minlat=27&maxlat=44.5&minlon=-19&maxlon=5", 2.0f, 30, 120,
                     "Sin sismos M2+ (30 dias)");
        region_fetch(s_bal, SMAXQ, &s_nbal, s_balstatus, sizeof(s_balstatus),
                     "minlat=37.5&maxlat=41&minlon=0&maxlon=5", 1.5f, 90, 80,
                     "Sin sismos M1.5+ (90 dias)");
        int ok = s_nq > 0 || s_neu > 0 || s_nes > 0 || s_nbal > 0;
        for (int i = 0; i < (ok ? 300 : 30) && !s_quit && !papp_exit_requested(); i++) papp_delay_ms(1000);
    }
    return 0;
}

/* ---- proyeccion configurable en el rectangulo del mapa ---- */
#define MX 48
#define MY 150
#define MW 852
#define MH 426
static float V_lon0, V_lat0, V_kx, V_ky;
static int   V_ox, V_oy;
static int mpx(float lon) { return MX + V_ox + (int)lroundf((lon - V_lon0) * V_kx); }
static int mpy(float lat) { return MY + V_oy + (int)lroundf((V_lat0 - lat) * V_ky); }

/* encuadra una caja lon/lat dentro del rectangulo del mapa, con correccion de latitud */
static void set_view_box(float lonmin, float lonmax, float latmin, float latmax)
{
    float cs = cosf((latmin + latmax) / 2.f * 3.14159265f / 180.f);
    float ky = MH / (latmax - latmin), kx = ky * cs;
    if ((lonmax - lonmin) * kx > MW) { kx = MW / (lonmax - lonmin); ky = kx / cs; }
    V_lon0 = lonmin; V_lat0 = latmax; V_kx = kx; V_ky = ky;
    V_ox = (int)((MW - (lonmax - lonmin) * kx) / 2);
    V_oy = (int)((MH - (latmax - latmin) * ky) / 2);
}

static uint16_t depth_col(float d) { return d < 70.f ? C_RED : (d < 300.f ? C_ORANGE : C_MINT); }

static quake_t s_qv[MAXQ];
static int s_idx[MAXQ];
static int cmp_mag(const void *a, const void *b)
{
    float d = s_qv[*(const int *)b].mag - s_qv[*(const int *)a].mag;
    return d < 0 ? -1 : (d > 0 ? 1 : 0);
}

static void ago(char *b, size_t n, int64_t t_ms, int64_t now_s)
{
    if (!now_s || !t_ms) { b[0] = 0; return; }
    long s = (long)(now_s - t_ms / 1000);
    if (s < 0) s = 0;
    if (s < 60) snprintf(b, n, "hace %lds", s);
    else if (s < 3600) snprintf(b, n, "hace %ldm", s / 60);
    else if (s < 86400) snprintf(b, n, "hace %ldh", s / 3600);
    else snprintf(b, n, "hace %ldd", s / 86400);
}

static void clip_line(int x0, int y0, int x1, int y1, uint16_t col)   /* Liang-Barsky al rect del mapa */
{
    float t0 = 0, t1 = 1, dx = x1 - x0, dy = y1 - y0;
    float p[4] = { -dx, dx, -dy, dy };
    float q[4] = { x0 - MX, (MX + MW) - x0, y0 - MY, (MY + MH) - y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) { if (q[i] < 0) return; }
        else {
            float r = q[i] / p[i];
            if (p[i] < 0) { if (r > t1) return; if (r > t0) t0 = r; }
            else { if (r < t0) return; if (r < t1) t1 = r; }
        }
    }
    ui_line((int)(x0 + t0 * dx), (int)(y0 + t0 * dy), (int)(x0 + t1 * dx), (int)(y0 + t1 * dy), 1, col);
}

static void draw_coast(const int16_t *arr, int cnt, float sc)
{
    uint16_t col = ui_mix(C_FAINT, C_BG, 120);
    bool pen = false;
    int px0 = 0, py0 = 0;
    for (int i = 0; i + 1 < cnt; i += 2) {
        if (arr[i] == 32767) { pen = false; continue; }
        int x = mpx(arr[i] / sc), y = mpy(arr[i + 1] / sc);
        if (pen) clip_line(px0, py0, x, y, col);
        px0 = x; py0 = y; pen = true;
    }
}

static void draw_map(void)
{
    int zoom = s_zoom, gstep;
    float basemag, dotk, dotmax;
    quake_t *data;
    int n;
    char status[48];

    papp_mutex_lock(s_qmx);
    if (zoom == 0)      { n = s_nq;  data = s_q;  memcpy(status, s_qstatus,  48); }
    else if (zoom == 1) { n = s_neu; data = s_eu; memcpy(status, s_eustatus, 48); }
    else if (zoom == 2) { n = s_nes; data = s_es; memcpy(status, s_esstatus, 48); }
    else                { n = s_nbal;data = s_bal;memcpy(status, s_balstatus,48); }
    if (n > MAXQ) n = MAXQ;
    memcpy(s_qv, data, n * sizeof(quake_t));
    papp_mutex_unlock(s_qmx);

    if (zoom == 0)      { V_lon0 = -180; V_lat0 = 90; V_kx = MW / 360.f; V_ky = MH / 180.f; V_ox = 0; V_oy = 0; gstep = 30; basemag = 2.5f; dotk = 1.7f; dotmax = 18; }
    else if (zoom == 1) { set_view_box(-13, 32, 34, 62);        gstep = 10; basemag = 3.0f; dotk = 2.0f; dotmax = 16; }
    else if (zoom == 2) { set_view_box(-19, 5, 27, 44);         gstep = 5; basemag = 1.5f; dotk = 2.4f; dotmax = 15; }
    else                { set_view_box(1.0f, 4.5f, 38.4f, 40.3f); gstep = 1; basemag = 1.0f; dotk = 3.2f; dotmax = 15; }

    int64_t now_s = 0;
    papp_utc_time(&now_s);

    /* ---- tarjeta del mapa + selector de zoom ---- */
    nh_card(24, 96, 900, 604);
    nh_text_spaced(ui_small, 48, 124, "TERREMOTOS", C_MINT, 3);
    const char *znames[4] = { "Mundo", "Europa", "Espana", "Baleares" };
    for (int i = 0; i < 4; i++) {
        int bw = 116, gap = 6, bh = 38, by = 104;
        int bx = 900 - (bw * 4 + gap * 3) + i * (bw + gap);
        bool on = i == zoom;
        ui_rrect(bx, by, bw, bh, 10, ui_pressed_color(ID_ZOOM + i, on ? C_MINT : C_RAISED));
        ui_text_c(ui_small, bx + bw / 2, by + bh / 2, znames[i], on ? C_INK : C_DIM);
        ui_hit(bx, by, bw, bh, ID_ZOOM + i, UI_TAP);
    }

    ui_fill(MX, MY, MW, MH, C_BG);
    for (int lo = -180; lo <= 180; lo += gstep) { int x = mpx(lo); if (x >= MX && x <= MX + MW) ui_fill(x, MY, 1, MH, C_GRID); }
    for (int la = -90; la <= 90; la += gstep) { int y = mpy(la); if (y >= MY && y <= MY + MH) ui_fill(MX, y, MW, 1, C_GRID); }
    if (zoom == 0)      draw_coast(WORLD_COAST,  (int)(sizeof(WORLD_COAST)  / sizeof(WORLD_COAST[0])),  10.f);
    else if (zoom == 1) draw_coast(EUROPE_COAST, (int)(sizeof(EUROPE_COAST) / sizeof(EUROPE_COAST[0])), 100.f);
    else                draw_coast(IBERIA_COAST, (int)(sizeof(IBERIA_COAST) / sizeof(IBERIA_COAST[0])), 100.f);
    ui_line(MX, MY, MX + MW, MY, 1, C_BORDER);
    ui_line(MX, MY + MH, MX + MW, MY + MH, 1, C_BORDER);
    ui_line(MX, MY, MX, MY + MH, 1, C_BORDER);
    ui_line(MX + MW, MY, MX + MW, MY + MH, 1, C_BORDER);

    if (n <= 0) {
        ui_text_c(ui_med, MX + MW / 2, MY + MH / 2, status[0] ? status : "Cargando...", C_DIM);
    } else {
        for (int i = 0; i < n; i++) s_idx[i] = i;
        qsort(s_idx, n, sizeof(int), cmp_mag);
        for (int k = n - 1; k >= 0; k--) {
            quake_t *q = &s_qv[s_idx[k]];
            int x = mpx(q->lon), y = mpy(q->lat);
            if (x < MX || x > MX + MW || y < MY || y > MY + MH) continue;
            float r = clampf(3.f + (q->mag - basemag) * dotk, 3.f, dotmax);
            uint16_t c = depth_col(q->depth);
            ui_disc(x, y, r, c, 150);
            ui_disc(x, y, r * 0.42f + 1, c, 255);
        }
        for (int k = 0; k < n && k < 3; k++) {
            quake_t *q = &s_qv[s_idx[k]];
            int x = mpx(q->lon), y = mpy(q->lat);
            if (x < MX || x > MX + MW || y < MY || y > MY + MH) continue;
            char m[8];
            snprintf(m, sizeof(m), "M%.1f", q->mag);
            int tw = ui_text_w(ui_small, m), tx = x + 12;
            if (tx + tw > MX + MW) tx = x - 12 - tw;
            ui_text_l(ui_small, tx, y - 6, m, C_TEXT);
        }
    }

    int ly = MY + MH + 30;
    struct { uint16_t c; const char *t; } leg[3] = { { C_RED, "Superficial" }, { C_ORANGE, "Intermedio" }, { C_MINT, "Profundo" } };
    int lx = MX;
    for (int i = 0; i < 3; i++) {
        ui_disc(lx + 6, ly, 7, leg[i].c, 255);
        ui_text_l(ui_small, lx + 20, ly, leg[i].t, C_FAINT);
        lx += 24 + ui_text_w(ui_small, leg[i].t) + 36;
    }
    char cnt[64];
    const char *src = zoom == 0 ? "24h M2.5+ USGS" : (zoom == 1 ? "21d M3+ EMSC" : (zoom == 2 ? "30d M2+ EMSC" : "90d M1.5+ EMSC"));
    snprintf(cnt, sizeof(cnt), "%d sismos - %s", n > 0 ? n : 0, src);
    ui_text_r(ui_small, 900, ly, cnt, C_DIM);

    /* ---- lista ---- */
    nh_card(940, 96, W - 24 - 940, 604);
    nh_text_spaced(ui_small, 964, 124, zoom == 0 ? "MAS FUERTES" : "RECIENTES", C_MINT, 3);
    if (n <= 0) {
        ui_text_c(ui_small, 940 + (W - 24 - 940) / 2, 360, status[0] ? status : "...", C_FAINT);
        return;
    }
    if (zoom != 0)                                   /* regional: ordena por tiempo */
        for (int i = 0; i < n - 1; i++)
            for (int j = i + 1; j < n; j++)
                if (s_qv[s_idx[j]].t_ms > s_qv[s_idx[i]].t_ms) { int t = s_idx[i]; s_idx[i] = s_idx[j]; s_idx[j] = t; }
    for (int k = 0; k < n && k < 8; k++) {
        quake_t *q = &s_qv[s_idx[k]];
        int ry = 160 + k * 66;
        char m[8];
        snprintf(m, sizeof(m), "%.1f", q->mag);
        ui_rrect(964, ry, 60, 44, 10, depth_col(q->depth));
        ui_text_c(ui_med, 964 + 30, ry + 22, m, C_INK);
        char pl[44];
        nh_ascii(pl, sizeof(pl), q->place);
        while (pl[0] && ui_text_w(ui_small, pl) > 1238 - 1038) pl[strlen(pl) - 1] = 0;
        ui_text_l(ui_small, 1038, ry + 12, pl, C_TEXT);
        char sub[40], agb[24];
        ago(agb, sizeof(agb), q->t_ms, now_s);
        snprintf(sub, sizeof(sub), "%.0f km  %s", q->depth, agb);
        ui_text_l(ui_small, 1038, ry + 34, sub, C_FAINT);
    }
}

/* ════════════════════════════════════════════════════════════════════════
 *  Cabecera + pestañas + alerta + reparto
 * ════════════════════════════════════════════════════════════════════════ */

/* ── Registro de sacudidas (persistente en la SD) ───────────────────────── */
static void fmt_evt_time(int64_t t, char *out, size_t n)
{
    if (t <= 0) { snprintf(out, n, "sin hora"); return; }
    t += s_tz_off;                 /* pasa a hora local */
    int Y, M, D; ymd(t / 86400, &Y, &M, &D);
    int sod = (int)(t % 86400);
    snprintf(out, n, "%02d/%02d  %02d:%02d", D, M, sod / 3600, (sod % 3600) / 60);
}

static void log_push(int64_t t, float peak)   /* lo inserta delante (mas reciente primero) */
{
    if (s_nlog < LOGMAX) s_nlog++;
    for (int i = s_nlog - 1; i > 0; i--) s_log[i] = s_log[i - 1];
    s_log[0].t = t; s_log[0].peak = peak;
}

static void log_load(void)                    /* lee el final del CSV al arrancar */
{
    const papp_if_fs_t *fs = papp_fs();
    if (!fs) return;
    long sz = fs->size(LOGPATH);
    if (sz <= 0) return;
    long off = sz > 4000 ? sz - 4000 : 0;
    papp_file_t *f = fs->open(LOGPATH, "rb");
    if (!f) return;
    if (off) fs->seek(f, off, 0);
    static char buf[4096];
    size_t got = fs->read(f, buf, sizeof(buf) - 1);
    fs->close(f);
    buf[got] = 0;
    char *p = buf;
    if (off) { char *nl = strchr(p, '\n'); if (nl) p = nl + 1; }   /* descarta linea cortada */
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        int64_t t = strtoll(p, NULL, 10);
        char *c = strchr(p, ',');
        float peak = c ? (float)strtod(c + 1, NULL) : 0;
        if (t > 0 || peak > 0) log_push(t, peak);
        if (!nl) break;
        p = nl + 1;
    }
}

static void log_append(int64_t t, float peak)
{
    log_push(t, peak);
    const papp_if_fs_t *fs = papp_fs();
    if (!fs) return;
    papp_file_t *f = fs->open(LOGPATH, "ab");
    if (!f) return;
    char line[48];
    int nn = snprintf(line, sizeof(line), "%lld,%d\n", (long long)t, (int)lroundf(peak));
    fs->write(f, line, nn);
    fs->close(f);
}

static void draw_registro(void)
{
    nh_card(24, 96, 1232, 604);
    nh_text_spaced(ui_small, 48, 124, "SACUDIDAS REGISTRADAS", C_MINT, 3);
    ui_text_r(ui_small, 1232, 124, "guardado en eventos.csv", C_DIM);

    if (s_nlog == 0) {
        ui_text_c(ui_med, W / 2, 372, "Sin sacudidas registradas", C_FAINT);
        ui_text_c(ui_small, W / 2, 410, "cuando detecte una, aparecera aqui con su hora", C_DIM);
        return;
    }
    int64_t now_s = 0;
    papp_utc_time(&now_s);
    int y = 160, rowh = 58;
    for (int i = 0; i < s_nlog && y + 48 < 690; i++, y += rowh) {
        evt_t *e = &s_log[i];
        uint16_t col = e->peak > 300 ? C_RED : (e->peak > 150 ? C_ORANGE : C_MINT);
        ui_rrect(48, y, 128, 46, 8, ui_mix(col, C_PANEL, 150));
        char mg[16]; snprintf(mg, sizeof(mg), "%d", (int)lroundf(e->peak));
        ui_text_c(ui_med, 112, y + 23, mg, col);
        ui_text_l(ui_small, 196, y + 8, "mg de pico", C_DIM);
        char tt[32]; fmt_evt_time(e->t, tt, sizeof(tt));
        ui_text_l(ui_med, 196, y + 26, tt, C_TEXT);
        if (e->t > 0 && now_s > e->t) {
            int64_t d = now_s - e->t;
            char ago[24];
            if (d < 3600) snprintf(ago, sizeof(ago), "hace %d min", (int)(d / 60));
            else if (d < 86400) snprintf(ago, sizeof(ago), "hace %d h", (int)(d / 3600));
            else snprintf(ago, sizeof(ago), "hace %d d", (int)(d / 86400));
            ui_text_r(ui_small, 1232, y + 23, ago, C_FAINT);
        }
    }
}

static void draw_tabs(void)
{
    const char *labels[3] = { "SISMO", "MAPA", "REGISTRO" };
    int tw = 150, th = 48, ty = 18, gap = 8;
    int tx0 = W / 2 - (tw * 3 + gap * 2) / 2;
    for (int i = 0; i < 3; i++) {
        int tx = tx0 + i * (tw + gap);
        bool on = s_mode == i;
        ui_rrect(tx, ty, tw, th, 12, ui_pressed_color(ID_MODE + i, on ? C_MINT : C_RAISED));
        ui_text_c(ui_small, tx + tw / 2, ty + th / 2, labels[i], on ? C_INK : C_DIM);
        ui_hit(tx, ty, tw, th, ID_MODE + i, UI_TAP);
    }
}

static void draw_alarm_border(void)
{
    int64_t now = papp_time_us();
    bool on = (now / 220000) & 1;
    uint16_t c = on ? C_RED : ui_mix(C_RED, C_BG, 150);
    int t = 10;
    ui_fill(0, 0, W, t, c);
    ui_fill(0, H - t, W, t, c);
    ui_fill(0, 0, t, H, c);
    ui_fill(W - t, 0, t, H, c);
    int bw = 360, bh = 40, bx = W / 2 - bw / 2, by = 90;
    ui_rrect(bx, by, bw, bh, 10, on ? C_RED : ui_mix(C_RED, C_PANEL, 120));
    ui_text_c(ui_small, W / 2, by + bh / 2, "SACUDIDA DETECTADA", C_TEXT);
}

static void draw(papp_surface_t *s)
{
    char sub[64];
    const char *title;
    if (s_mode == 2) {
        title = "Registro";
        snprintf(sub, sizeof(sub), s_nlog == 1 ? "%d sacudida" : "%d sacudidas", s_nlog);
    } else if (s_mode == 0) {
        papp_mutex_lock(s_mx);
        bool noimu = s_noimu;
        float nowmg = s_now_mg;
        papp_mutex_unlock(s_mx);
        title = "Sismografo";
        if (noimu) snprintf(sub, sizeof(sub), "sin acelerometro");
        else snprintf(sub, sizeof(sub), "BMI270  %d mg", (int)lroundf(fabsf(nowmg)));
    } else {
        papp_mutex_lock(s_qmx);
        int n = s_zoom == 0 ? s_nq : (s_zoom == 1 ? s_neu : (s_zoom == 2 ? s_nes : s_nbal));
        char stt[48];
        memcpy(stt, s_zoom == 0 ? s_qstatus : (s_zoom == 1 ? s_eustatus : (s_zoom == 2 ? s_esstatus : s_balstatus)), 48);
        papp_mutex_unlock(s_qmx);
        title = "Terremotos";
        if (stt[0]) snprintf(sub, sizeof(sub), "%s", stt);
        else snprintf(sub, sizeof(sub), "%d sismos", n);
    }

    nh_begin(s);
    nh_header(title, sub, NULL);
    draw_tabs();
    if (s_mode == 0) draw_sismo();
    else if (s_mode == 1) draw_map();
    else draw_registro();
    if (s_alarm) draw_alarm_border();
    ui_end(s);
}

static void act(int id, int x)
{
    (void)x;
    if (id == NH_ID_CLOSE) { s_quit = true; return; }
    if (id >= ID_MODE && id < ID_MODE + 3) { s_mode = id - ID_MODE; return; }
    if (id >= ID_ZOOM && id < ID_ZOOM + 4) { s_zoom = id - ID_ZOOM; return; }
    if (s_mode != 0) return;
    if (id >= ID_SCALE && id < ID_SCALE + 3) s_scale = id - ID_SCALE;
    else if (id == ID_RESET) s_reset = true;
}

/* ── Alarma sonora: sirena de dos tonos por el altavoz ──────────────────── */
#define SR 22050
static int16_t s_abuf[SR / 20];

static void feed_alarm(papp_audio_stream_t *au, bool on, uint32_t *phase)
{
    if (!au) return;
    if (!on) { if (*phase) { papp_audio_clear(au); *phase = 0; } return; }
    int nf = SR / 25;
    for (int i = 0; i < nf; i++) {
        uint32_t t = (*phase)++;
        int slot = (t / (SR / 4)) & 1;
        float f = slot ? 1100.f : 760.f;
        float env = (t % (SR / 4)) < (SR / 5) ? 1.f : 0.f;
        float smp = sinf(2.f * 3.14159265f * f * t / SR) * 0.40f * env;
        s_abuf[i] = (int16_t)(smp * 32767.f);
    }
    papp_audio_write(au, s_abuf, nf, 0);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    papp_surface_t *s = ui_open();
    if (!s) return 1;
    s_mx = papp_mutex_create(false);
    s_qmx = papp_mutex_create(false);
    papp_thread_cfg_t tc = { .name = "sismo", .stack_size = 6144, .prio = PAPP_PRIO_NORMAL, .core = 1 };
    papp_thread_t *th = papp_thread_create(sample_thread, NULL, &tc);
    papp_thread_cfg_t fc = { .name = "quakes", .stack_size = 8192, .prio = PAPP_PRIO_NORMAL, .core = 0 };
    papp_thread_t *fth = papp_thread_create(fetch_thread, NULL, &fc);

    papp_audio_stream_t *au = NULL;
    if (papp_audio_output_rate()) {
        papp_audio_cfg_t ac = { .rate = SR, .channels = 1, .format = PAPP_AUDIO_S16, .latency_ms = 120 };
        au = papp_audio_open(&ac);
    }
    uint32_t aphase = 0, prev = 0;

    log_load();                 /* recupera las sacudidas guardadas en la SD */
    {                           /* desfase hora local - UTC, redondeado a 15 min */
        papp_datetime_t lt; int64_t u = 0;
        if (papp_local_time(&lt) && papp_utc_time(&u) && u > 0) {
            int64_t loc = days_from_civil(lt.year, lt.month, lt.day) * 86400
                          + lt.hour * 3600 + lt.minute * 60 + lt.second;
            s_tz_off = ((loc - u + 450) / 900) * 900;
        }
    }
    bool ev_active = false;     /* seguimiento de la sacudida en curso */
    int64_t ev_start = 0;
    float ev_peak = 0, ev_quiet = 0;

    while (!papp_exit_requested() && !s_quit) {
        ui_touch(s, act);
        papp_gamepad_t g;                            /* pad: Y=sismo, X=mapa, B=registro; en SISMO izq/der escala y A reinicia; en MAPA izq/der cambian el zoom */
        uint32_t b = papp_input_gamepad(0, &g) ? g.buttons : 0, hit = b & ~prev;
        prev = b;
        if (s_mode == 0) {
            if (hit & PAPP_BTN_LEFT && s_scale > 0) s_scale--;
            if (hit & PAPP_BTN_RIGHT && s_scale < 2) s_scale++;
            if (hit & PAPP_BTN_A) s_reset = true;
        } else if (s_mode == 1) {
            if (hit & PAPP_BTN_LEFT && s_zoom > 0) s_zoom--;
            if (hit & PAPP_BTN_RIGHT && s_zoom < 3) s_zoom++;
        }
        if (hit & PAPP_BTN_Y) s_mode = 0;
        if (hit & PAPP_BTN_X) s_mode = 1;
        if (hit & PAPP_BTN_B) s_mode = 2;

        /* detecta la sacudida y, al terminar, guarda hora + pico en la SD */
        papp_mutex_lock(s_mx);
        float env = s_env_mg;
        papp_mutex_unlock(s_mx);
        bool al = s_alarm;
        if (al && !ev_active) {
            int64_t now_s = 0; papp_utc_time(&now_s);
            ev_active = true; ev_start = now_s; ev_peak = env; ev_quiet = 0;
        }
        if (ev_active) {
            if (env > ev_peak) ev_peak = env;
            if (al) ev_quiet = 0;
            else { ev_quiet += 0.04f; if (ev_quiet > 2.5f) { log_append(ev_start, ev_peak); ev_active = false; } }
        }

        draw(s);
        feed_alarm(au, s_alarm, &aphase);
        papp_delay_ms(40);
    }
    s_quit = true;
    if (au) papp_audio_close(au);
    if (th) papp_thread_join(th, 2000, NULL);
    if (fth) papp_thread_join(fth, 2000, NULL);
    return 0;
}
