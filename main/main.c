// PS5 remote: Telegram -> (a) wake PS5 as the paired DualSense, (b) act as full Classic-BT HID keyboard.
// ESP32 can't change its BD_ADDR at runtime, so two boot modes (NVS "mode"): KBD (own MAC) and WAKE (spoofed DualSense MAC).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <time.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_l2cap_bt_api.h"
#include "esp_hidd_api.h"
#include "esp_hidd.h"
#include "esp_sdp_api.h"
#include "esp_hid_gap.h"
#include "cJSON.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "lwip/sockets.h"
#include "config.h"   // generated from config.env by gen_config.py

static const char *T = "ps5";
static const uint8_t DS_MAC[6]  = DS_MAC_BYTES;   // your DualSense (spoofed in WAKE mode)
static const uint8_t PS5_MAC[6] = PS5_MAC_BYTES;  // your PS5 Bluetooth address
enum { MODE_KBD = 0, MODE_WAKE = 1 };

static EventGroupHandle_t eg;
#define GOT_IP BIT0
static int mode;
static long long g_offset;

static void set_mode(int m) {
  nvs_handle_t h; if (nvs_open("ps5", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "mode", m); nvs_commit(h); nvs_close(h); }
}
static int get_mode(void) {
  nvs_handle_t h; uint8_t m = MODE_KBD;
  if (nvs_open("ps5", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "mode", &m); nvs_close(h); }
  return m;
}

// ================= Telegram =================
typedef struct { char *buf; int len, cap; } rb_t;
static esp_err_t http_ev(esp_http_client_event_t *e) {
  rb_t *r = e->user_data;
  if (e->event_id == HTTP_EVENT_ON_DATA && r && r->len + e->data_len < r->cap) {
    memcpy(r->buf + r->len, e->data, e->data_len); r->len += e->data_len; r->buf[r->len] = 0;
  }
  return ESP_OK;
}
static int tg_call(const char *path_query, char *out, int cap, int timeout_ms) {
  char url[512]; snprintf(url, sizeof url, "https://api.telegram.org/bot" TG_TOKEN "/%s", path_query);
  rb_t r = {out, 0, cap}; if (out) out[0] = 0;
  esp_http_client_config_t c = {.url = url, .event_handler = http_ev, .user_data = &r,
                                .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = timeout_ms};
  esp_http_client_handle_t h = esp_http_client_init(&c);
  esp_err_t err = esp_http_client_perform(h);
  int code = (err == ESP_OK) ? esp_http_client_get_status_code(h) : -1;
  esp_http_client_cleanup(h);
  return code;
}
static void tg_say(const char *msg) {
  char q[500], *w = q; w += snprintf(q, sizeof q, "sendMessage?chat_id=" TG_CHAT_ID "&text=");
  for (const char *s = msg; *s && w < q + sizeof q - 4; s++) {
    if (isalnum((unsigned char)*s) || *s == '.' || *s == '-') *w++ = *s;
    else w += sprintf(w, "%%%02X", (unsigned char)*s);
  }
  *w = 0; tg_call(q, NULL, 0, 15000);
}
static void tg_ack(void) { char q[96]; snprintf(q, sizeof q, "getUpdates?timeout=0&offset=%lld", g_offset); tg_call(q, NULL, 0, 10000); }

// ================= Wake (WAKE mode) =================
static volatile bool bt_ready, acl_ok;
static void l2cap_cb(esp_bt_l2cap_cb_event_t e, esp_bt_l2cap_cb_param_t *p) {
  if (e == ESP_BT_L2CAP_INIT_EVT) esp_bt_l2cap_vfs_register();
  else if (e == ESP_BT_L2CAP_VFS_REGISTER_EVT) bt_ready = true;
}
static void gap_cb(esp_bt_gap_cb_event_t e, esp_bt_gap_cb_param_t *p) {
  if (e == ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT && p->acl_conn_cmpl_stat.stat == ESP_BT_STATUS_SUCCESS) acl_ok = true;
}
static bool wake(void) {
  for (int i = 0; i < 3; i++) {
    acl_ok = false; ESP_LOGI(T, "wake try %d", i + 1);
    esp_bt_l2cap_connect(ESP_BT_L2CAP_SEC_NONE, 0x11, (uint8_t *)PS5_MAC);
    for (int t = 0; t < 80 && !acl_ok; t++) vTaskDelay(pdMS_TO_TICKS(100));
    if (acl_ok) { vTaskDelay(pdMS_TO_TICKS(1500)); return true; }
  }
  return false;
}

// ================= Keyboard (KBD mode) =================
// Descriptor identical to the one the PS5 already paired with (boot keyboard, usages 0x00-0x65, no report id).
static const unsigned char kbd_map[] = {
  0x05,0x01, 0x09,0x06, 0xA1,0x01,
  0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
  0x95,0x01, 0x75,0x08, 0x81,0x01,
  0x95,0x05, 0x75,0x01, 0x05,0x08, 0x19,0x01, 0x29,0x05, 0x91,0x02,
  0x95,0x01, 0x75,0x03, 0x91,0x01,
  0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,
  0xC0 };
static esp_hid_raw_report_map_t kbd_maps[] = {{.data = kbd_map, .len = sizeof kbd_map}};
static esp_hid_device_config_t kbd_cfg = {
  .vendor_id = 0x16C0, .product_id = 0x05DF, .version = 0x0100, .device_name = "Wireless Keyboard",
  .manufacturer_name = "Espressif", .serial_number = "1234567890", .report_maps = kbd_maps, .report_maps_len = 1};
static esp_hidd_dev_t *hid_dev;
static volatile bool hid_up;

#define M_CTRL 0x01
#define M_SHIFT 0x02
#define M_ALT 0x04
#define M_GUI 0x08
static void hid_press(uint8_t mod, uint8_t code) {
  uint8_t b[8] = {mod, 0, code, 0, 0, 0, 0, 0};
  esp_err_t e1 = esp_hidd_dev_input_set(hid_dev, 0, 0, b, 8); vTaskDelay(pdMS_TO_TICKS(60));
  memset(b, 0, 8);
  esp_err_t e2 = esp_hidd_dev_input_set(hid_dev, 0, 0, b, 8); vTaskDelay(pdMS_TO_TICKS(120));
  ESP_LOGI(T, "key mod=%02x code=%02x down=%s up=%s", mod, code, esp_err_to_name(e1), esp_err_to_name(e2));
}
// US layout: ASCII -> (modifier, usage)
static bool ascii_hid(char c, uint8_t *mod, uint8_t *code) {
  static const char *shifted = ")!@#$%^&*(";
  *mod = 0;
  if (c >= 'a' && c <= 'z') { *code = 0x04 + c - 'a'; return true; }
  if (c >= 'A' && c <= 'Z') { *mod = M_SHIFT; *code = 0x04 + c - 'A'; return true; }
  if (c >= '1' && c <= '9') { *code = 0x1E + c - '1'; return true; }
  if (c == '0') { *code = 0x27; return true; }
  const char *p = c ? strchr(shifted, c) : NULL;
  if (p) { int d = p - shifted; *mod = M_SHIFT; *code = d ? 0x1E + d - 1 : 0x27; return true; }
  static const struct { char n, s; uint8_t u; } sym[] = {
    {' ',0,0x2C},{'\n',0,0x28},{'\t',0,0x2B},{'-','_',0x2D},{'=','+',0x2E},{'[','{',0x2F},{']','}',0x30},
    {'\\','|',0x31},{';',':',0x33},{'\'','"',0x34},{'`','~',0x35},{',','<',0x36},{'.','>',0x37},{'/','?',0x38}};
  for (unsigned i = 0; i < sizeof sym / sizeof *sym; i++) {
    if (sym[i].n == c) { *code = sym[i].u; return true; }
    if (sym[i].s && sym[i].s == c) { *mod = M_SHIFT; *code = sym[i].u; return true; }
  }
  return false;
}
static const struct { const char *n; uint8_t u; } keynames[] = {
  {"enter",0x28},{"return",0x28},{"esc",0x29},{"escape",0x29},{"backspace",0x2A},{"bksp",0x2A},{"tab",0x2B},{"space",0x2C},
  {"capslock",0x39},{"f1",0x3A},{"f2",0x3B},{"f3",0x3C},{"f4",0x3D},{"f5",0x3E},{"f6",0x3F},{"f7",0x40},{"f8",0x41},
  {"f9",0x42},{"f10",0x43},{"f11",0x44},{"f12",0x45},{"printscreen",0x46},{"scrolllock",0x47},{"pause",0x48},
  {"insert",0x49},{"home",0x4A},{"pageup",0x4B},{"pgup",0x4B},{"delete",0x4C},{"del",0x4C},{"end",0x4D},
  {"pagedown",0x4E},{"pgdn",0x4E},{"right",0x4F},{"left",0x50},{"down",0x51},{"up",0x52},{"numlock",0x53},
  {"kpdiv",0x54},{"kpmul",0x55},{"kpminus",0x56},{"kpplus",0x57},{"kpenter",0x58},{"kp1",0x59},{"kp2",0x5A},
  {"kp3",0x5B},{"kp4",0x5C},{"kp5",0x5D},{"kp6",0x5E},{"kp7",0x5F},{"kp8",0x60},{"kp9",0x61},{"kp0",0x62},
  {"kpdot",0x63},{"menu",0x65}};
static const struct { const char *n; uint8_t m; } modnames[] = {
  {"ctrl",M_CTRL},{"shift",M_SHIFT},{"alt",M_ALT},{"gui",M_GUI},{"win",M_GUI},{"cmd",M_GUI},{"super",M_GUI},
  {"rctrl",0x10},{"rshift",0x20},{"ralt",0x40},{"rgui",0x80}};
// "ctrl+shift+a" / "enter" / "x"
static bool send_combo(char *tok) {
  uint8_t mod = 0, code = 0; bool have = false;
  for (char *part = strtok(tok, "+"); part; part = strtok(NULL, "+")) {
    bool ok = false;
    for (unsigned i = 0; i < sizeof modnames / sizeof *modnames && !ok; i++) if (!strcasecmp(part, modnames[i].n)) { mod |= modnames[i].m; ok = true; }
    for (unsigned i = 0; i < sizeof keynames / sizeof *keynames && !ok; i++) if (!strcasecmp(part, keynames[i].n)) { code = keynames[i].u; have = ok = true; }
    if (!ok && strlen(part) == 1) { uint8_t m2; ok = ascii_hid(part[0], &m2, &code); mod |= m2; have = ok; }
    if (!ok) return false;
  }
  if (!have && !mod) return false;
  hid_press(mod, code); return true;
}
static void kbd_event(void *a, esp_event_base_t b, int32_t id, void *d) {
  esp_hidd_event_data_t *p = d;
  switch ((esp_hidd_event_t)id) {
  case ESP_HIDD_START_EVENT: esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE); break;
  case ESP_HIDD_CONNECT_EVENT:
    if (p->connect.status == ESP_OK) { hid_up = true; esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE); ESP_LOGI(T, "HID connected"); }
    break;
  case ESP_HIDD_DISCONNECT_EVENT:
    hid_up = false; esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE); ESP_LOGI(T, "HID disconnected"); break;
  default: break;
  }
}
static void sdp_cb(esp_sdp_cb_event_t e, esp_sdp_cb_param_t *p) {
  if (e == ESP_SDP_INIT_EVT && p->init.status == ESP_SDP_SUCCESS) {
    esp_bluetooth_sdp_dip_record_t r = {.hdr = {.type = ESP_SDP_TYPE_DIP_SERVER}, .vendor = kbd_cfg.vendor_id,
      .vendor_id_source = ESP_SDP_VENDOR_ID_SRC_BT, .product = kbd_cfg.product_id, .version = kbd_cfg.version, .primary_record = true};
    esp_sdp_create_record((esp_bluetooth_sdp_record_t *)&r);
  }
}

// PS5 Remote Play discovery (UDP 9302): "200 Ok" = awake, "620 Server Standby" = rest mode, silence = off/unreachable.
static const char *ps5_state(void) {
  int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return "unknown";
  int on = 1; setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
  struct timeval tv = {.tv_sec = 2}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(9302), .sin_addr.s_addr = htonl(INADDR_BROADCAST)};
  const char *req = "SRCH * HTTP/1.1\ndevice-discovery-protocol-version:00030010\n";
  sendto(fd, req, strlen(req), 0, (struct sockaddr *)&to, sizeof to);
  char buf[256]; const char *res = "off or unreachable";
  int n = recv(fd, buf, sizeof buf - 1, 0);
  if (n > 0) { buf[n] = 0; res = strstr(buf, " 200") ? "awake" : strstr(buf, " 620") ? "rest mode (standby)" : "responding"; }
  close(fd); return res;
}

// ================= Commands =================
static void handle_text(const char *txt, long long date) {
  char cmd[24] = {0}; const char *arg = "";
  int n = 0; while (txt[n] && txt[n] != ' ' && txt[n] != '\n' && n < 23) { cmd[n] = txt[n]; n++; }
  char *at = strchr(cmd, '@'); if (at) *at = 0; // /cmd@botname
  if (txt[n]) arg = txt + n + 1;
  if (!strcmp(cmd, "/wake")) {
    if (time(NULL) - date > 600) { tg_say("That /wake is older than 10 minutes, ignored. Send it again."); return; }
    tg_say("Switching to wake mode, back in about 40 seconds...");
    tg_ack(); set_mode(MODE_WAKE); vTaskDelay(pdMS_TO_TICKS(500)); esp_restart();
  } else if (!strcmp(cmd, "/status")) {
    wifi_ap_record_t ap; int rssi = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
    char m[260]; snprintf(m, sizeof m, "PS5: %s. ESP32 online, Wi-Fi %d dBm, uptime %llu min. Keyboard %s.", ps5_state(), rssi,
                          (unsigned long long)(esp_timer_get_time() / 60000000ULL), hid_up ? "connected to PS5" : "NOT connected");
    tg_say(m);
  } else if (!strcmp(cmd, "/key") || !strcmp(cmd, "/type")) {
    if (!hid_up) { tg_say("Keyboard is not connected to the PS5. Is it on?"); return; }
    if (!strcmp(cmd, "/type")) {
      int sent = 0;
      for (const char *c = arg; *c && sent < 200; c++) { uint8_t m, u; if (ascii_hid(*c, &m, &u)) { hid_press(m, u); sent++; } }
      char r[48]; snprintf(r, sizeof r, "Typed %d chars", sent); tg_say(r);
    } else {
      char buf[160]; strlcpy(buf, arg, sizeof buf); int sent = 0, bad = 0; char *sp;
      for (char *tok = strtok_r(buf, " \n", &sp); tok; tok = strtok_r(NULL, " \n", &sp)) { if (send_combo(tok)) sent++; else bad++; }
      char r[64]; snprintf(r, sizeof r, "Sent %d key(s)%s", sent, bad ? ", some names unknown" : ""); tg_say(r);
    }
  } else tg_say("Commands: /wake  /status  /key enter down ctrl+a  /type text");
}
static void tg_task(void *arg) {
  static char buf[6144]; char q[128];
  for (;;) {
    snprintf(q, sizeof q, "getUpdates?timeout=25&offset=%lld", g_offset);
    int code = tg_call(q, buf, sizeof buf, 35000);
    if (code != 200) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
    cJSON *root = cJSON_Parse(buf); if (!root) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
    cJSON *u;
    cJSON_ArrayForEach(u, cJSON_GetObjectItem(root, "result")) {
      g_offset = (long long)cJSON_GetObjectItem(u, "update_id")->valuedouble + 1;
      cJSON *m = cJSON_GetObjectItem(u, "message"); if (!m) continue;
      cJSON *chat = cJSON_GetObjectItem(m, "chat"), *txt = cJSON_GetObjectItem(m, "text");
      if (!chat || !txt || !cJSON_IsString(txt)) continue;
      if ((long long)cJSON_GetObjectItem(chat, "id")->valuedouble != strtoll(TG_CHAT_ID, NULL, 10)) continue; // owner only
      handle_text(txt->valuestring, (long long)cJSON_GetObjectItem(m, "date")->valuedouble);
    }
    cJSON_Delete(root);
  }
}

// ================= Wi-Fi =================
static bool sntp_started;
static void start_sntp(void) {
  if (sntp_started) return;
  sntp_started = true;
  esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
  esp_netif_sntp_init(&sc);
}
static void net_ev(void *a, esp_event_base_t b, int32_t id, void *d) {
  if (b == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
  else if (b == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) { xEventGroupClearBits(eg, GOT_IP); esp_wifi_connect(); }
  else if (b == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { start_sntp(); xEventGroupSetBits(eg, GOT_IP); } // clock starts whenever Wi-Fi comes up, even late
}
static bool wifi_up(int wait_ms) {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();
  wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&wc));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_ev, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, net_ev, NULL));
  wifi_config_t w = {0};
  strlcpy((char *)w.sta.ssid, WIFI_SSID, sizeof w.sta.ssid);
  strlcpy((char *)w.sta.password, WIFI_PASS, sizeof w.sta.password);
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &w));
  ESP_ERROR_CHECK(esp_wifi_start());
  if (!(xEventGroupWaitBits(eg, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(wait_ms)) & GOT_IP)) return false;
  esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000));
  return true;
}

void app_main(void) {
  esp_err_t r = nvs_flash_init();
  if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); nvs_flash_init(); }
  eg = xEventGroupCreate();
  mode = get_mode();

  if (mode == MODE_WAKE) {
    set_mode(MODE_KBD); // next boot is keyboard no matter what happens below
    uint8_t base[6]; memcpy(base, DS_MAC, 6); // the ESP32 Bluetooth MAC is base+2, so set base = DualSense MAC - 2
    for (int i = 5, borrow = 2; i >= 0 && borrow; i--) { int v = base[i] - borrow; base[i] = v & 0xff; borrow = v < 0; }
    ESP_ERROR_CHECK(esp_base_mac_addr_set(base));
    esp_bt_controller_config_t bc = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bc));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());
    esp_bt_gap_set_device_name("Wireless Controller");
    esp_bt_cod_t cod = {.major = 0x05, .minor = 0x02, .service = 1}; // CoD 0x002508 like DualSense
    esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD);
    esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    esp_bt_gap_register_callback(gap_cb);
    esp_bt_l2cap_register_callback(l2cap_cb);
    esp_bt_l2cap_init();
    while (!bt_ready) vTaskDelay(pdMS_TO_TICKS(100));
    bool ok = wake();
    if (wifi_up(30000)) tg_say(ok ? "PS5 answered the wake. Keyboard mode back in a few seconds." : "No answer from PS5 after 3 tries. Is it in range and powered at the wall?");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
  }

  // KBD mode: own MAC (the one the PS5 has paired with)
  ESP_ERROR_CHECK(esp_hid_gap_init(HIDD_BT_MODE));
  esp_bt_gap_set_device_name(kbd_cfg.device_name);
  esp_bt_cod_t cod = {0}; cod.major = ESP_BT_COD_MAJOR_DEV_PERIPHERAL; cod.minor = ESP_BT_COD_MINOR_PERIPHERAL_KEYBOARD;
  esp_bt_gap_set_cod(cod, ESP_BT_SET_COD_MAJOR_MINOR);
  vTaskDelay(pdMS_TO_TICKS(1000));
  ESP_ERROR_CHECK(esp_hidd_dev_init(&kbd_cfg, ESP_HID_TRANSPORT_BT, kbd_event, &hid_dev));
  ESP_ERROR_CHECK(esp_sdp_register_callback(sdp_cb));
  ESP_ERROR_CHECK(esp_sdp_init());

  wifi_up(15000); // router may still be booting after a power cut: Wi-Fi reconnects and SNTP starts on its own,
  xTaskCreate(tg_task, "tg", 12288, NULL, 5, NULL); // and the poll loop just retries until Telegram is reachable

  gpio_set_direction(GPIO_NUM_0, GPIO_MODE_INPUT);
  int64_t last_try = 0;
  for (;;) {
    if (!gpio_get_level(GPIO_NUM_0)) { set_mode(MODE_WAKE); esp_restart(); } // BOOT = wake, no network needed
    if (!hid_up && esp_timer_get_time() - last_try > 25000000LL && esp_timer_get_time() > 20000000LL) {
      last_try = esp_timer_get_time(); esp_bt_hid_device_connect((uint8_t *)PS5_MAC); // reconnect to PS5 if it is up
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}
