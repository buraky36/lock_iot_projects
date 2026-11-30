#include "mqtt_manager.h"
#include "ble_frame_parser.h"
#include "ble_manager.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "gateway_version.h"
#include "config_manager.h"
#include "crypto_manager.h"
#include "mbedtls/base64.h"
#include "mqtt_client.h"
#include "ota_manager.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <strings.h>

static const char *TAG = "MQTT_MGR";

static esp_mqtt_client_handle_t client = NULL;
static bool s_mqtt_connected = false;
static char s_device_id[32] = {0};
static uint16_t s_session_epoch = 0;
static char s_pub_scan_topic[128] = {0};
static char s_pub_status_topic[128] = {0};
static char s_pub_notify_topic[128] = {0};
static char s_pub_ota_status_topic[128] = {0};
static char s_sub_cmd_topic[128] = {0};
static char s_pub_cmd_ack_topic[128] = {0};
static char s_sub_ota_topic[128] = {0};
static char s_sub_sub_ota_topic[128] = {0};
static char s_pub_sub_ota_ack_topic[128] = {0};
static char s_sub_claim_topic[128] = {0};
static char s_pub_claim_ack_topic[128] = {0};
static char s_sub_unclaim_topic[128] = {0};
static char s_pub_unclaim_ack_topic[128] = {0};
static char s_sub_keyrot_topic[128] = {0};
static char s_pub_keyrot_ack_topic[128] = {0};
static char s_pub_subkey_req_topic[128] = {0};
static char s_sub_subkey_resp_topic[128] = {0};
static char s_sub_subkey_sync_topic[128] = {0};
static char s_pub_subkey_sync_ack_topic[128] = {0};

static char s_raw_device_id[32] = {0};
static char s_alt_pub_scan_topic[128] = {0};
static char s_alt_pub_status_topic[128] = {0};
static char s_alt_pub_notify_topic[128] = {0};
static char s_alt_pub_cmd_ack_topic[128] = {0};
static char s_alt_pub_sub_ota_ack_topic[128] = {0};
static char s_alt_pub_claim_ack_topic[128] = {0};
static char s_alt_pub_unclaim_ack_topic[128] = {0};
static char s_alt_pub_keyrot_ack_topic[128] = {0};
static char s_alt_proto_lifecycle_topic[128] = {0};
static char s_alt_sub_cmd_topic[128] = {0};
static char s_alt_sub_ota_topic[128] = {0};
static char s_alt_sub_sub_ota_topic[128] = {0};
static char s_alt_sub_claim_topic[128] = {0};
static char s_alt_sub_unclaim_topic[128] = {0};
static char s_alt_sub_keyrot_topic[128] = {0};
static char s_alt_sub_proto_cmd_topic[128] = {0};
static char s_alt_pub_subkey_req_topic[128] = {0};
static char s_alt_sub_subkey_resp_topic[128] = {0};
static char s_alt_sub_subkey_sync_topic[128] = {0};
static char s_alt_pub_subkey_sync_ack_topic[128] = {0};

// Protocol v2 topics (onloi/v1/d/<deviceId>/...)
static char s_proto_lifecycle_topic[128] = {0};
static char s_proto_event_topic[128] = {0};
static char s_alt_proto_event_topic[128] = {0};
static char s_sub_proto_cmd_topic[128] = {0};
static char s_sub_proto_reply_topic[128] = {0};
static char s_sub_proto_config_topic[128] = {0};

static char s_cloud_device_id[64] = {0};
static char s_cloud_proto_lifecycle_topic[128] = {0};
static char s_cloud_proto_event_topic[128] = {0};
static char s_ota_active_dev_id[64] = {0};
static int64_t s_time_offset_ms = 0;
static uint8_t s_last_handled_cmd = 0;
static uint16_t s_last_handled_seq = 0;
static int64_t s_last_handled_time_ms = 0;

static SemaphoreHandle_t s_subkey_req_sem = NULL;

#define MQTT_KEEPALIVE_SEC 30 // Protocol Step 10

// Helper: exact topic match (event topics are not null-terminated)
static bool topic_equals(const char *topic, int topic_len,
                         const char *expected) {
  return topic_len == (int)strlen(expected) &&
         memcmp(topic, expected, topic_len) == 0;
}

// Helper: Convert byte array to hex string
static void bytes_to_hex(const uint8_t *src, size_t src_len, char *dst) {
  for (size_t i = 0; i < src_len; i++) {
    sprintf(dst + (i * 2), "%02X", src[i]);
  }
  dst[src_len * 2] = '\0';
}

// Helper: Convert hex string to byte array
static size_t hex_to_bytes(const char *src, uint8_t *dst, size_t dst_max_len) {
  size_t len = strlen(src);
  size_t bytes_count = 0;

  for (size_t i = 0; i < len && bytes_count < dst_max_len; i += 2) {
    unsigned int byte;
    if (sscanf(src + i, "%2x", &byte) != 1) break;
    dst[bytes_count++] = (uint8_t)byte;
  }
  return bytes_count;
}

// Helper: Parse colon-separated MAC string to bytes
static void mac_str_to_bytes(const char *mac_str, uint8_t *mac_bytes) {
  unsigned int mac[6];
  if (sscanf(mac_str, "%02x:%02x:%02x:%02x:%02x:%02x", &mac[0], &mac[1], &mac[2],
             &mac[3], &mac[4], &mac[5]) == 6) {
    for (int i = 0; i < 6; i++) {
      mac_bytes[i] = (uint8_t)mac[i];
    }
  }
}

static uint16_t s_proto_tx_seq = 10;

static uint32_t read_be32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t read_be16(const uint8_t *p) {
  return ((uint16_t)p[0] << 8) | p[1];
}

static uint64_t read_be64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
  return v;
}

static void write_be32(uint8_t *p, uint32_t v) {
  p[0] = (v >> 24) & 0xFF;
  p[1] = (v >> 16) & 0xFF;
  p[2] = (v >> 8) & 0xFF;
  p[3] = v & 0xFF;
}

static void write_be16(uint8_t *p, uint16_t v) {
  p[0] = (v >> 8) & 0xFF;
  p[1] = v & 0xFF;
}

static bool verify_frame_auth_tag(const uint8_t *raw_frame, uint16_t payload_len, const uint8_t *auth_tag) {
  gateway_config_t gw_cfg;
  if (config_manager_load(&gw_cfg) != ESP_OK) return false;
  const uint8_t *hmac_key = NULL;
  bool secret_nonzero = false;
  for (int i = 0; i < 32; i++) {
    if (gw_cfg.device_secret[i] != 0) { secret_nonzero = true; break; }
  }
  if (secret_nonzero) {
    hmac_key = gw_cfg.device_secret;
  } else {
    bool key_nonzero = false;
    for (int i = 0; i < 32; i++) {
      if (gw_cfg.local_key[i] != 0) { key_nonzero = true; break; }
    }
    if (!key_nonzero) {
      ESP_LOGW(TAG, "Gateway device_secret/local_key are all zero; skipping AUTH_TAG check");
      return true;
    }
    hmac_key = gw_cfg.local_key;
  }
  uint8_t hmac[32];
  if (!crypto_hmac_sha256(hmac_key, 32, raw_frame, 17U + payload_len, hmac)) {
    return false;
  }
  return memcmp(hmac, auth_tag, 8) == 0;
}

static const char *get_cloud_device_id(void) {
  if (s_cloud_device_id[0] != '\0') return s_cloud_device_id;
  if (s_device_id[0] != '\0') return s_device_id;
  return s_raw_device_id;
}

static uint32_t gw_get_firmware_version(void) {
  return ((uint32_t)GATEWAY_VERSION_MAJOR << 16) |
         ((uint32_t)GATEWAY_VERSION_MINOR << 8) |
         (uint32_t)GATEWAY_VERSION_PATCH;
}

static bool is_id_for_this_gateway(const char *id) {
  if (!id || id[0] == '\0') return false;
  if (strcasecmp(id, s_device_id) == 0) return true;
  if (strcasecmp(id, s_raw_device_id) == 0) return true;
  if (s_cloud_device_id[0] != '\0' && strcasecmp(id, s_cloud_device_id) == 0) return true;
  return false;
}

static bool is_gw_mac_str(const char *mac_str) {
  if (!mac_str || mac_str[0] == '\0') return false;
  uint8_t parsed[6] = {0};
  unsigned int b[6];
  if (sscanf(mac_str, "%02x:%02x:%02x:%02x:%02x:%02x",
             &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; i++) parsed[i] = (uint8_t)b[i];
  uint8_t wifi_mac[6] = {0}, bt_mac[6] = {0};
  esp_read_mac(wifi_mac, ESP_MAC_WIFI_STA);
  esp_read_mac(bt_mac, ESP_MAC_BT);
  return (memcmp(parsed, wifi_mac, 6) == 0) || (memcmp(parsed, bt_mac, 6) == 0);
}

static bool extract_proto_v2_topic_info(const char *topic, int topic_len,
                                        char *out_dev_id, size_t out_dev_sz,
                                        char *out_leaf, size_t out_leaf_sz) {
  if (!topic || topic_len <= 11) return false;
  if (strncasecmp(topic, "onloi/v1/d/", 11) != 0) return false;
  const char *p = topic + 11;
  int rem = topic_len - 11;
  const char *slash = memchr(p, '/', (size_t)rem);
  if (!slash) return false;
  size_t id_len = (size_t)(slash - p);
  if (id_len == 0 || id_len >= out_dev_sz) return false;
  memcpy(out_dev_id, p, id_len);
  out_dev_id[id_len] = '\0';

  const char *leaf = slash + 1;
  int leaf_len = topic_len - (int)(leaf - topic);
  if (leaf_len <= 0 || (size_t)leaf_len >= out_leaf_sz) return false;
  memcpy(out_leaf, leaf, (size_t)leaf_len);
  out_leaf[leaf_len] = '\0';
  return true;
}

static void send_mqtt_ack_exact(uint16_t req_seq, uint32_t request_id,
                                uint8_t ack_phase, uint8_t cmd_echo,
                                uint8_t detail_code, const char *alt_dev_id) {
  if (!s_mqtt_connected || client == NULL) return;

  uint8_t pl[7];
  write_be32(pl + 0, request_id);
  pl[4] = ack_phase;
  pl[5] = cmd_echo;
  pl[6] = detail_code;

  uint8_t header_cmd = (cmd_echo == BLE_CMD_FACTORY_RESET) ? BLE_CMD_ACK : cmd_echo;
  uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000LL) + (uint64_t)s_time_offset_ms;
  uint8_t tx_buf[64];
  uint16_t tx_len = ble_frame_build_with_type(BLE_MSG_TYPE_ACK, header_cmd, req_seq,
                                              detail_code, now_ms, pl, sizeof(pl), tx_buf);

  const char *active = get_cloud_device_id();
  char ack_topic[128];

  snprintf(ack_topic, sizeof(ack_topic), "onloi/v1/d/%s/ack", active);
  esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);
  snprintf(ack_topic, sizeof(ack_topic), "ONLOI/V1/D/%s/ACK", active);
  esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);

  if (s_device_id[0] != '\0' && strcasecmp(s_device_id, active) != 0) {
    snprintf(ack_topic, sizeof(ack_topic), "onloi/v1/d/%s/ack", s_device_id);
    esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);
    snprintf(ack_topic, sizeof(ack_topic), "ONLOI/V1/D/%s/ACK", s_device_id);
    esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);
  }

  if (alt_dev_id && alt_dev_id[0] != '\0' &&
      strcasecmp(alt_dev_id, active) != 0 &&
      strcasecmp(alt_dev_id, s_device_id) != 0) {
    snprintf(ack_topic, sizeof(ack_topic), "onloi/v1/d/%s/ack", alt_dev_id);
    esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);
    snprintf(ack_topic, sizeof(ack_topic), "ONLOI/V1/D/%s/ACK", alt_dev_id);
    esp_mqtt_client_publish(client, ack_topic, (const char *)tx_buf, (int)tx_len, 1, 0);
  }
}

static void mqtt_send_gw_firmware_info_ex(uint32_t req_id, uint8_t count,
                                          const char *req_dev_id,
                                          const char *reply_topic,
                                          uint8_t custom_msg_type) {
  if (!s_mqtt_connected || client == NULL) return;

  size_t payload_len = (count > 0) ? 29 : 5;
  uint8_t info_pl[32];
  memset(info_pl, 0, sizeof(info_pl));
  write_be32(info_pl + 0, req_id);
  info_pl[4] = count;

  if (count > 0) {
    info_pl[5] = FW_TARGET_UNIT1_ESP;
    const char *dev_id_to_report = (req_dev_id && req_dev_id[0] != '\0') ? req_dev_id : get_cloud_device_id();
    strncpy((char *)(info_pl + 6), dev_id_to_report, 16);
    write_be32(info_pl + 22, gw_get_firmware_version());
    write_be16(info_pl + 26, 0x0610); // OG0610 product ID
    info_pl[28] = 0x01;               // HW rev 1
  }

  uint8_t tx_buf[64];
  uint16_t tx_len = ble_frame_build_event(BLE_CMD_FIRMWARE_INFO, ++s_proto_tx_seq,
                                          info_pl, (uint16_t)payload_len, tx_buf);
  mqtt_manager_publish_proto_event(tx_buf, tx_len);

  if (req_dev_id && req_dev_id[0] != '\0') {
    char alt_ev[128];
    snprintf(alt_ev, sizeof(alt_ev), "onloi/v1/d/%s/event", req_dev_id);
    if (strcmp(alt_ev, s_proto_event_topic) != 0 &&
        strcmp(alt_ev, s_alt_proto_event_topic) != 0 &&
        strcmp(alt_ev, s_cloud_proto_event_topic) != 0) {
      esp_mqtt_client_publish(client, alt_ev, (const char *)tx_buf, (int)tx_len, 1, 0);
    }
  }

  if (reply_topic && reply_topic[0] != '\0') {
    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000LL) + (uint64_t)s_time_offset_ms;
    uint16_t r_len = ble_frame_build_with_type(custom_msg_type, BLE_CMD_FIRMWARE_INFO,
                                               ++s_proto_tx_seq, BLE_STATUS_OK, now_ms,
                                               info_pl, (uint16_t)payload_len, tx_buf);
    esp_mqtt_client_publish(client, reply_topic, (const char *)tx_buf, (int)r_len, 1, 0);
  }

  ESP_LOGI(TAG, "Sent GW FIRMWARE_INFO (0x3A): req=0x%08lX count=%u ver=0x%08lX prod=0x0610",
           (unsigned long)req_id, count, (unsigned long)gw_get_firmware_version());
}

static void handle_proto_v2_binary_cmd(const uint8_t *data, uint16_t len, const char *topic_dev_id) {
  ble_frame_t frame;
  const uint8_t *auth_tag = NULL;
  bool has_auth = false;

  if (!ble_frame_parse_with_auth(data, len, &frame, &auth_tag, &has_auth)) {
    ESP_LOGW(TAG, "Invalid protocol v2 binary frame (len=%u)", len);
    return;
  }

  if (frame.type == BLE_MSG_TYPE_ACK || frame.type == BLE_MSG_TYPE_EVENT) {
    return; // Ignore echoed outbound ACKs / EVENTs
  }
  if (frame.type == BLE_MSG_TYPE_REQ && frame.cmd == BLE_CMD_TIME_SYNC) {
    return; // Ignore our own TIME_SYNC request echo
  }

  // Handle TIME_SYNC (0x33) response from server
  if (frame.type == BLE_MSG_TYPE_RESP && frame.cmd == BLE_CMD_TIME_SYNC) {
    if (frame.status == BLE_STATUS_OK && frame.len >= 8) {
      int64_t server_ms = (int64_t)read_be64(frame.payload);
      int64_t up_ms = esp_timer_get_time() / 1000LL;
      s_time_offset_ms = server_ms - up_ms;
      ESP_LOGI(TAG, "TIME_SYNC (0x33) synced: server_ms=%lld offset=%lld",
               (long long)server_ms, (long long)s_time_offset_ms);
    }
    return;
  }

  if (frame.type != BLE_MSG_TYPE_CMD && frame.type != BLE_MSG_TYPE_REQ) {
    return;
  }

  // Command Deduplication: ignore identical (cmd, seq) arriving within 1000ms
  int64_t now_up_ms = esp_timer_get_time() / 1000LL;
  if (frame.cmd == s_last_handled_cmd && frame.seq == s_last_handled_seq &&
      (now_up_ms - s_last_handled_time_ms) < 1000) {
    ESP_LOGW(TAG, "Duplicate command ignored: CMD=0x%02X seq=%u", frame.cmd, frame.seq);
    return;
  }
  s_last_handled_cmd = frame.cmd;
  s_last_handled_seq = frame.seq;
  s_last_handled_time_ms = now_up_ms;

  ESP_LOGI(TAG, "Protocol v2 frame: type=0x%02X cmd=0x%02X seq=%u status=0x%02X len=%u auth=%d dev='%s'",
           frame.type, frame.cmd, frame.seq, frame.status, frame.len, has_auth,
           topic_dev_id ? topic_dev_id : "");

  if (frame.cmd == BLE_CMD_FIRMWARE_UPDATE ||
      frame.cmd == BLE_CMD_FIRMWARE_ABORT ||
      frame.cmd == BLE_CMD_GET_FIRMWARE_INFO) {
    if (has_auth && auth_tag != NULL && !verify_frame_auth_tag(data, frame.len, auth_tag)) {
      ESP_LOGE(TAG, "AUTH_TAG verification FAILED for cmd 0x%02X!", frame.cmd);
      return;
    }
  }

  uint32_t req_id = (frame.len >= 4) ? read_be32(frame.payload) : 0;
  const char *active_topic_dev = (topic_dev_id && topic_dev_id[0] != '\0') ? topic_dev_id : get_cloud_device_id();

  if (frame.cmd == BLE_CMD_SERVER_DISCONNECT ||
      frame.cmd == BLE_CMD_FACTORY_RESET ||
      frame.cmd == BLE_CMD_UNCLAIM ||
      frame.cmd == BLE_CMD_WIFI_RESET) {
    ESP_LOGW(TAG, "Gateway reset/unclaim CMD 0x%02X received! req=%lu -> factory reset & reboot",
             frame.cmd, (unsigned long)req_id);
    send_mqtt_ack_exact(frame.seq, req_id, 0x01, frame.cmd, OTA_ERR_NONE, active_topic_dev);
    send_mqtt_ack_exact(frame.seq, req_id, 0x03, frame.cmd, OTA_ERR_NONE, active_topic_dev);
    vTaskDelay(pdMS_TO_TICKS(300));
    config_manager_reset();
    esp_restart();
    return;
  }

  if (frame.cmd == BLE_CMD_FIRMWARE_UPDATE) {
    strncpy(s_ota_active_dev_id, active_topic_dev, sizeof(s_ota_active_dev_id) - 1);
    s_ota_active_dev_id[sizeof(s_ota_active_dev_id) - 1] = '\0';
    send_mqtt_ack_exact(frame.seq, req_id, 0x01, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_NONE, active_topic_dev);

    if (frame.len < 85) {
      ESP_LOGE(TAG, "FIRMWARE_UPDATE (0x53) payload too short (%u)", frame.len);
      mqtt_manager_publish_firmware_status(req_id, FW_TARGET_UNIT1_ESP, FW_STATE_FAILED, 0, OTA_ERR_DOWNLOAD_FAILED, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_DOWNLOAD_FAILED, active_topic_dev);
      return;
    }

    const uint8_t *pl = frame.payload;
    uint16_t url_len = read_be16(pl + 83);
    if (frame.len < 85U + url_len || url_len == 0 || url_len >= 512) {
      ESP_LOGE(TAG, "FIRMWARE_UPDATE (0x53) invalid urlLen=%u (frame.len=%u)", url_len, frame.len);
      mqtt_manager_publish_firmware_status(req_id, pl[4], FW_STATE_FAILED, 0, OTA_ERR_DOWNLOAD_FAILED, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_DOWNLOAD_FAILED, active_topic_dev);
      return;
    }

    ota_v2_params_t p;
    memset(&p, 0, sizeof(p));
    p.request_id = req_id;
    p.firmware_target = pl[4];
    p.product_id = read_be16(pl + 5);
    p.hw_rev = pl[7];
    memcpy(p.sub_device_id, pl + 8, 16);
    p.sub_device_id[16] = '\0';
    memcpy(p.sub_mac, pl + 24, 6);
    p.sub_addr_type = pl[30];
    p.fw_version = read_be32(pl + 31);
    p.plain_fw_length = read_be32(pl + 35);
    memcpy(p.plain_fw_sha256, pl + 39, 32);
    for (int i = 0; i < 32; i++) {
      if (p.plain_fw_sha256[i] != 0) { p.has_sha256 = true; break; }
    }
    p.plain_fw_crc32 = read_be32(pl + 71);
    p.has_crc32 = (p.plain_fw_crc32 != 0);
    p.url_expires_at = read_be64(pl + 75);
    memcpy(p.url, pl + 85, url_len);
    p.url[url_len] = '\0';

    if (!is_id_for_this_gateway(active_topic_dev)) {
      if (p.sub_device_id[0] == '\0') {
        strncpy(p.sub_device_id, active_topic_dev, sizeof(p.sub_device_id) - 1);
      }
      if (p.firmware_target == FW_TARGET_LOCAL_ALL || p.firmware_target == FW_TARGET_UNIT1_ESP) {
        p.firmware_target = FW_TARGET_UNIT3_BLE_SUB_ESP;
      } else if (p.firmware_target == FW_TARGET_UNIT2_STM) {
        p.firmware_target = FW_TARGET_UNIT4_BLE_SUB_STM;
      }
    }

    if (p.firmware_target == FW_TARGET_UNIT1_ESP) {
      if (p.product_id != 0 && p.product_id != 0x0610) {
        ESP_LOGE(TAG, "GW OTA rejected: product_id mismatch 0x%04X != 0x0610", p.product_id);
        mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, OTA_ERR_PRODUCT_MISMATCH, 0, 0);
        send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_PRODUCT_MISMATCH, active_topic_dev);
        return;
      }
      if (p.hw_rev != 0 && p.hw_rev != 0x01) {
        ESP_LOGE(TAG, "GW OTA rejected: hw_rev mismatch 0x%02X != 0x01", p.hw_rev);
        mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, OTA_ERR_HW_REV_MISMATCH, 0, 0);
        send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_HW_REV_MISMATCH, active_topic_dev);
        return;
      }
    } else if (p.firmware_target != FW_TARGET_UNIT3_BLE_SUB_ESP &&
               p.firmware_target != FW_TARGET_UNIT4_BLE_SUB_STM) {
      ESP_LOGE(TAG, "OTA rejected: invalid target 0x%02X", p.firmware_target);
      mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, BLE_STATUS_TARGET_INVALID, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, BLE_STATUS_TARGET_INVALID, active_topic_dev);
      return;
    }

    if (p.url_expires_at != 0 && s_time_offset_ms != 0) {
      uint64_t now_utc_ms = (uint64_t)((esp_timer_get_time() / 1000LL) + s_time_offset_ms);
      if (now_utc_ms > p.url_expires_at) {
        ESP_LOGE(TAG, "OTA rejected: URL expired (%llu > %llu)",
                 (unsigned long long)now_utc_ms, (unsigned long long)p.url_expires_at);
        mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, OTA_ERR_URL_EXPIRED, 0, 0);
        send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_URL_EXPIRED, active_topic_dev);
        return;
      }
    }

    ESP_LOGI(TAG, "FIRMWARE_UPDATE (0x53): reqId=%lu target=0x%02X sub='%s' fwVer=0x%08lX len=%lu",
             (unsigned long)p.request_id, p.firmware_target, p.sub_device_id,
             (unsigned long)p.fw_version, (unsigned long)p.plain_fw_length);

    esp_err_t start_err = ota_manager_start_v2_update(&p);
    if (start_err == ESP_ERR_INVALID_STATE) {
      mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, OTA_ERR_BUSY, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_BUSY, active_topic_dev);
    } else if (start_err != ESP_OK) {
      mqtt_manager_publish_firmware_status(p.request_id, p.firmware_target, FW_STATE_FAILED, 0, OTA_ERR_DOWNLOAD_FAILED, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_DOWNLOAD_FAILED, active_topic_dev);
    } else {
      config_save_active_ota_job(p.request_id, p.firmware_target, p.fw_version);
    }
  } else if (frame.cmd == BLE_CMD_FIRMWARE_ABORT) {
    send_mqtt_ack_exact(frame.seq, req_id, 0x01, BLE_CMD_FIRMWARE_ABORT, OTA_ERR_NONE, active_topic_dev);
    uint8_t reason = (frame.len >= 5) ? frame.payload[4] : 0;
    ota_manager_abort(req_id, reason);
    send_mqtt_ack_exact(frame.seq, req_id, 0x03, BLE_CMD_FIRMWARE_ABORT, OTA_ERR_NONE, active_topic_dev);
  } else if (frame.cmd == BLE_CMD_GET_FIRMWARE_INFO) {
    uint8_t target = (frame.len >= 5) ? frame.payload[4] : FW_TARGET_LOCAL_ALL;
    char q_dev_id[17] = {0};
    if (frame.len > 5) {
      size_t cp = (frame.len - 5 > 16) ? 16 : (frame.len - 5);
      memcpy(q_dev_id, frame.payload + 5, cp);
      q_dev_id[cp] = '\0';
      for (int i = (int)cp - 1; i >= 0; i--) {
        if (q_dev_id[i] == ' ' || q_dev_id[i] == '\0') q_dev_id[i] = '\0';
        else break;
      }
    }

    char reply_topic[128];
    snprintf(reply_topic, sizeof(reply_topic), "onloi/v1/d/%s/reply", active_topic_dev);

    if (!is_id_for_this_gateway(active_topic_dev)) {
      if (q_dev_id[0] == '\0') {
        strncpy(q_dev_id, active_topic_dev, sizeof(q_dev_id) - 1);
      }
      if (target == FW_TARGET_LOCAL_ALL || target == FW_TARGET_UNIT1_ESP) {
        target = FW_TARGET_UNIT3_BLE_SUB_ESP;
      } else if (target == FW_TARGET_UNIT2_STM) {
        target = FW_TARGET_UNIT4_BLE_SUB_STM;
      }
    }

    send_mqtt_ack_exact(frame.seq, req_id, 0x01, BLE_CMD_GET_FIRMWARE_INFO, OTA_ERR_NONE, active_topic_dev);

    if (target == FW_TARGET_LOCAL_ALL || target == FW_TARGET_UNIT1_ESP) {
      const char *report_id = (q_dev_id[0] != '\0') ? q_dev_id : active_topic_dev;
      mqtt_send_gw_firmware_info_ex(req_id, 1, report_id, reply_topic, BLE_MSG_TYPE_RESP);
      send_mqtt_ack_exact(frame.seq, req_id, 0x03, BLE_CMD_GET_FIRMWARE_INFO, OTA_ERR_NONE, active_topic_dev);
    } else if (target == FW_TARGET_UNIT3_BLE_SUB_ESP || target == FW_TARGET_UNIT4_BLE_SUB_STM) {
      if (q_dev_id[0] == '\0') {
        mqtt_manager_publish_firmware_status(req_id, target, FW_STATE_FAILED, 0, OTA_ERR_SUB_ADDR_REQUIRED, 0, 0);
        send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_GET_FIRMWARE_INFO, OTA_ERR_SUB_ADDR_REQUIRED, active_topic_dev);
        return;
      }
      ble_lock_cmd_t ble_cmd;
      memset(&ble_cmd, 0, sizeof(ble_cmd));
      ble_cmd.op_type = BLE_OP_GET_FW_INFO;
      subkey_entry_t sk;
      if (subkey_get_by_device_id(q_dev_id, &sk) == ESP_OK) {
        memcpy(ble_cmd.mac, sk.mac, 6);
        ble_cmd.addr_type = sk.addr_type;
      }
      strncpy(ble_cmd.target_device_id, q_dev_id, sizeof(ble_cmd.target_device_id) - 1);
      snprintf(ble_cmd.service_uuid, sizeof(ble_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
      snprintf(ble_cmd.char_uuid, sizeof(ble_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
      snprintf(ble_cmd.tx_char_uuid, sizeof(ble_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);
      snprintf(ble_cmd.request_id, sizeof(ble_cmd.request_id), "%lu", (unsigned long)req_id);
      ble_cmd.sub_ota.ota_request_id = req_id;
      ble_cmd.sub_ota.firmware_target = target;
      ble_cmd.timeout_ms = 8000;
      if (ble_cmd_queue == NULL || xQueueSend(ble_cmd_queue, &ble_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
        send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_GET_FIRMWARE_INFO, OTA_ERR_BUSY, active_topic_dev);
      } else {
        send_mqtt_ack_exact(frame.seq, req_id, 0x03, BLE_CMD_GET_FIRMWARE_INFO, OTA_ERR_NONE, active_topic_dev);
      }
    } else {
      mqtt_send_gw_firmware_info_ex(req_id, 0, active_topic_dev, reply_topic, BLE_MSG_TYPE_RESP);
      mqtt_manager_publish_firmware_status(req_id, target, FW_STATE_FAILED, 0, BLE_STATUS_TARGET_INVALID, 0, 0);
      send_mqtt_ack_exact(frame.seq, req_id, 0x04, BLE_CMD_GET_FIRMWARE_INFO, BLE_STATUS_TARGET_INVALID, active_topic_dev);
    }
  } else {
    send_mqtt_ack_exact(frame.seq, req_id, 0x01, frame.cmd, OTA_ERR_NONE, active_topic_dev);
    send_mqtt_ack_exact(frame.seq, req_id, 0x03, frame.cmd, OTA_ERR_NONE, active_topic_dev);
  }
}

void mqtt_manager_publish_proto_event(const uint8_t *frame_data, size_t frame_len) {
  if (!s_mqtt_connected || client == NULL || !frame_data || frame_len == 0) return;
  esp_mqtt_client_publish(client, s_proto_event_topic, (const char *)frame_data, (int)frame_len, 1, 0);
  if (strlen(s_alt_proto_event_topic) > 0 && strcmp(s_proto_event_topic, s_alt_proto_event_topic) != 0) {
    esp_mqtt_client_publish(client, s_alt_proto_event_topic, (const char *)frame_data, (int)frame_len, 1, 0);
  }
  if (strlen(s_cloud_proto_event_topic) > 0 &&
      strcmp(s_cloud_proto_event_topic, s_proto_event_topic) != 0 &&
      strcmp(s_cloud_proto_event_topic, s_alt_proto_event_topic) != 0) {
    esp_mqtt_client_publish(client, s_cloud_proto_event_topic, (const char *)frame_data, (int)frame_len, 1, 0);
  }
}

void mqtt_manager_publish_sub_proto_event(const char *sub_device_id, const uint8_t *frame_data, size_t frame_len) {
  if (!s_mqtt_connected || client == NULL || !sub_device_id || sub_device_id[0] == '\0' || !frame_data || frame_len == 0) {
    return;
  }
  char ev_topic[128];
  snprintf(ev_topic, sizeof(ev_topic), "onloi/v1/d/%s/event", sub_device_id);
  esp_mqtt_client_publish(client, ev_topic, (const char *)frame_data, (int)frame_len, 1, 0);
}

void mqtt_manager_subscribe_subdevice(const char *sub_device_id) {
  if (!s_mqtt_connected || client == NULL || !sub_device_id || sub_device_id[0] == '\0') return;
  if (is_id_for_this_gateway(sub_device_id)) return;
  char sub_t[128];
  snprintf(sub_t, sizeof(sub_t), "onloi/v1/d/%s/cmd", sub_device_id);
  esp_mqtt_client_subscribe(client, sub_t, 1);
  snprintf(sub_t, sizeof(sub_t), "ONLOI/V1/D/%s/CMD", sub_device_id);
  esp_mqtt_client_subscribe(client, sub_t, 1);
  ESP_LOGI(TAG, "Subscribed to sub-device direct MQTT cmd topic for '%s'", sub_device_id);
}

void mqtt_manager_publish_firmware_status(uint32_t request_id, uint8_t firmware_target,
                                          uint8_t state, uint8_t progress_pct,
                                          uint8_t error_code, uint32_t bytes_transferred,
                                          uint32_t reported_version) {
  uint8_t pl[16];
  write_be32(pl + 0, request_id);
  pl[4] = firmware_target;
  pl[5] = state;
  pl[6] = progress_pct;
  pl[7] = error_code;
  write_be32(pl + 8, bytes_transferred);
  write_be32(pl + 12, reported_version);

  uint8_t tx_buf[48];
  uint16_t tx_len = ble_frame_build_event(BLE_CMD_FIRMWARE_STATUS, ++s_proto_tx_seq, pl, sizeof(pl), tx_buf);
  ESP_LOGI(TAG, "Publishing FIRMWARE_STATUS (0x39): req=%lu target=0x%02X state=0x%02X pct=%u err=0x%02X",
           (unsigned long)request_id, firmware_target, state, progress_pct, error_code);
  mqtt_manager_publish_proto_event(tx_buf, tx_len);
}

static void mqtt_on_fw_status(uint32_t request_id, uint8_t firmware_target,
                              uint8_t state, uint8_t progress_pct,
                              uint8_t error_code, uint32_t bytes_transferred,
                              uint32_t reported_version) {
  mqtt_manager_publish_firmware_status(request_id, firmware_target, state, progress_pct,
                                       error_code, bytes_transferred, reported_version);
  if (state == FW_STATE_FAILED || state == FW_STATE_ABORTED) {
    send_mqtt_ack_exact(0, request_id, 0x04, BLE_CMD_FIRMWARE_UPDATE, error_code, s_ota_active_dev_id);
    config_clear_active_ota_job();
  } else if (state == FW_STATE_COMPLETED) {
    send_mqtt_ack_exact(0, request_id, 0x03, BLE_CMD_FIRMWARE_UPDATE, OTA_ERR_NONE, s_ota_active_dev_id);
  }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data) {
  esp_mqtt_event_handle_t event = event_data;

  switch ((esp_mqtt_event_id_t)event_id) {
  case MQTT_EVENT_CONNECTED:
    ESP_LOGI(TAG, "MQTT connected to broker!");
    s_mqtt_connected = true;

    // Subscribe to onloi/v1/d/<id>/{cmd,reply,config} (lowercase & uppercase)
    {
      const char *ids[3] = { s_device_id, s_raw_device_id, s_cloud_device_id };
      char sub_t[128];
      for (int i = 0; i < 3; i++) {
        if (ids[i] == NULL || ids[i][0] == '\0') continue;
        bool dup = false;
        for (int j = 0; j < i; j++) {
          if (ids[j] && strcmp(ids[i], ids[j]) == 0) { dup = true; break; }
        }
        if (dup) continue;

        snprintf(sub_t, sizeof(sub_t), "onloi/v1/d/%s/cmd", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);
        snprintf(sub_t, sizeof(sub_t), "ONLOI/V1/D/%s/CMD", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);

        snprintf(sub_t, sizeof(sub_t), "onloi/v1/d/%s/reply", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);
        snprintf(sub_t, sizeof(sub_t), "ONLOI/V1/D/%s/REPLY", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);

        snprintf(sub_t, sizeof(sub_t), "onloi/v1/d/%s/config", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);
        snprintf(sub_t, sizeof(sub_t), "ONLOI/V1/D/%s/CONFIG", ids[i]);
        esp_mqtt_client_subscribe(client, sub_t, 1);
      }
    }

    // 5-Step Protocol Connect Sequence (matching Access Control reference):
    // 1. REGISTRATION (0x34) -> lifecycle (retain=true)
    {
      uint8_t payload[3] = { (s_session_epoch >> 8) & 0xFF, s_session_epoch & 0xFF, 0x00 };
      uint8_t frame_buf[64];
      uint16_t frame_len = ble_frame_build_event(BLE_CMD_REGISTRATION, 1, payload, 3, frame_buf);

      esp_mqtt_client_publish(client, s_proto_lifecycle_topic,
                              (const char *)frame_buf, frame_len, 1, 1);
      if (strlen(s_alt_proto_lifecycle_topic) > 0 &&
          strcmp(s_proto_lifecycle_topic, s_alt_proto_lifecycle_topic) != 0) {
        esp_mqtt_client_publish(client, s_alt_proto_lifecycle_topic,
                                (const char *)frame_buf, frame_len, 1, 1);
      }
      if (strlen(s_cloud_proto_lifecycle_topic) > 0 &&
          strcmp(s_cloud_proto_lifecycle_topic, s_proto_lifecycle_topic) != 0 &&
          strcmp(s_cloud_proto_lifecycle_topic, s_alt_proto_lifecycle_topic) != 0) {
        esp_mqtt_client_publish(client, s_cloud_proto_lifecycle_topic,
                                (const char *)frame_buf, frame_len, 1, 1);
      }
    }

    // 2. SESSION_START (0x30) -> lifecycle (retain=false)
    {
      uint8_t sess_pl[3] = { 0x01, 100, 0x00 };
      uint8_t sess_buf[64];
      uint16_t sess_len = ble_frame_build_event(BLE_CMD_SESSION_START, ++s_proto_tx_seq,
                                                sess_pl, sizeof(sess_pl), sess_buf);
      esp_mqtt_client_publish(client, s_proto_lifecycle_topic, (const char *)sess_buf, sess_len, 1, 0);
      if (strlen(s_cloud_proto_lifecycle_topic) > 0 &&
          strcmp(s_cloud_proto_lifecycle_topic, s_proto_lifecycle_topic) != 0) {
        esp_mqtt_client_publish(client, s_cloud_proto_lifecycle_topic, (const char *)sess_buf, sess_len, 1, 0);
      }
    }

    // 3. TIME_SYNC (0x33) REQUEST -> cmd
    {
      uint8_t ts_buf[32];
      uint16_t ts_len = ble_frame_build_req(BLE_CMD_TIME_SYNC, ++s_proto_tx_seq, NULL, 0, ts_buf);
      char cmd_t[128];
      snprintf(cmd_t, sizeof(cmd_t), "onloi/v1/d/%s/cmd", get_cloud_device_id());
      esp_mqtt_client_publish(client, cmd_t, (const char *)ts_buf, ts_len, 1, 0);
    }

    // 4. FIRMWARE_INFO (0x3A) EVENT -> event (requestId=0, count=1)
    mqtt_send_gw_firmware_info_ex(0, 1, get_cloud_device_id(), NULL, BLE_MSG_TYPE_EVENT);

    // 5. TELEMETRY / BATTERY_REPORT (0x32) EVENT -> telemetry
    {
      uint8_t bat_pl[1] = { 100 };
      uint8_t bat_buf[32];
      uint16_t bat_len = ble_frame_build_event(BLE_CMD_BATTERY_REPORT, ++s_proto_tx_seq, bat_pl, 1, bat_buf);
      char tel_t[128];
      snprintf(tel_t, sizeof(tel_t), "onloi/v1/d/%s/telemetry", get_cloud_device_id());
      esp_mqtt_client_publish(client, tel_t, (const char *)bat_buf, bat_len, 1, 0);
    }

    // Check post-boot active OTA job (GW self-OTA confirmation after reboot)
    {
      ota_job_record_t ota_job;
      if (config_get_active_ota_job(&ota_job) == ESP_OK && ota_job.active == 1 &&
          ota_job.target == FW_TARGET_UNIT1_ESP) {
        uint32_t cur_ver = gw_get_firmware_version();
        ESP_LOGI(TAG, "Post-boot OTA check: req=%lu expectedVer=0x%08lX curVer=0x%08lX",
                 (unsigned long)ota_job.request_id, (unsigned long)ota_job.target_version,
                 (unsigned long)cur_ver);
        if (cur_ver == ota_job.target_version || ota_job.target_version == 0) {
          mqtt_manager_publish_firmware_status(ota_job.request_id, ota_job.target,
                                               FW_STATE_COMPLETED, 100, OTA_ERR_NONE, 0, cur_ver);
          send_mqtt_ack_exact(0, ota_job.request_id, 0x03, BLE_CMD_FIRMWARE_UPDATE,
                              OTA_ERR_NONE, get_cloud_device_id());
        } else {
          mqtt_manager_publish_firmware_status(ota_job.request_id, ota_job.target,
                                               FW_STATE_FAILED, 0, OTA_ERR_DOWNLOAD_FAILED, 0, cur_ver);
          send_mqtt_ack_exact(0, ota_job.request_id, 0x04, BLE_CMD_FIRMWARE_UPDATE,
                              OTA_ERR_DOWNLOAD_FAILED, get_cloud_device_id());
        }
        config_clear_active_ota_job();
      }
    }

    // Subscribe to Gateway command topics
    esp_mqtt_client_subscribe(client, s_sub_cmd_topic, 1);
    if (strlen(s_alt_sub_cmd_topic) > 0 &&
        strcmp(s_sub_cmd_topic, s_alt_sub_cmd_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_cmd_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_ota_topic, 1);
    if (strlen(s_alt_sub_ota_topic) > 0 &&
        strcmp(s_sub_ota_topic, s_alt_sub_ota_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_ota_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_sub_ota_topic, 1);
    if (strlen(s_alt_sub_sub_ota_topic) > 0 &&
        strcmp(s_sub_sub_ota_topic, s_alt_sub_sub_ota_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_sub_ota_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_claim_topic, 1);
    if (strlen(s_alt_sub_claim_topic) > 0 &&
        strcmp(s_sub_claim_topic, s_alt_sub_claim_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_claim_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_unclaim_topic, 1);
    if (strlen(s_alt_sub_unclaim_topic) > 0 &&
        strcmp(s_sub_unclaim_topic, s_alt_sub_unclaim_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_unclaim_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_keyrot_topic, 1);
    if (strlen(s_alt_sub_keyrot_topic) > 0 &&
        strcmp(s_sub_keyrot_topic, s_alt_sub_keyrot_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_keyrot_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_subkey_resp_topic, 1);
    if (strlen(s_alt_sub_subkey_resp_topic) > 0 &&
        strcmp(s_sub_subkey_resp_topic, s_alt_sub_subkey_resp_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_subkey_resp_topic, 1);
    }
    esp_mqtt_client_subscribe(client, s_sub_subkey_sync_topic, 1);
    if (strlen(s_alt_sub_subkey_sync_topic) > 0 &&
        strcmp(s_sub_subkey_sync_topic, s_alt_sub_subkey_sync_topic) != 0) {
      esp_mqtt_client_subscribe(client, s_alt_sub_subkey_sync_topic, 1);
    }

    // Subscribe to direct Protocol v2 command topics for all known sub-devices
    {
      subkey_entry_t *all_sk = malloc(sizeof(subkey_entry_t) * SUBKEY_MAX_DEVICES);
      if (all_sk != NULL) {
        size_t sk_cnt = 0;
        if (subkey_get_all(all_sk, SUBKEY_MAX_DEVICES, &sk_cnt) == ESP_OK) {
          for (size_t i = 0; i < sk_cnt; i++) {
            mqtt_manager_subscribe_subdevice(all_sk[i].device_id);
          }
        }
        free(all_sk);
      }
    }
    ESP_LOGI(TAG, "Subscribed to all Gateway topics");

    // Publish online status (dual topic: colon and raw format)
    char status_payload[192];
    const esp_app_desc_t *app_desc = esp_app_get_description();
    snprintf(status_payload, sizeof(status_payload),
             "{\"status\":\"online\", \"version\":\"%s\", "
             "\"deviceCode\":\"%s\", \"localKeyVersion\":1}",
             app_desc->version, GATEWAY_DEVICE_CODE);
    esp_mqtt_client_publish(client, s_pub_status_topic, status_payload, 0, 1,
                            1); // retained
    if (strlen(s_alt_pub_status_topic) > 0 &&
        strcmp(s_pub_status_topic, s_alt_pub_status_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_status_topic, status_payload, 0,
                              1, 1);
    }

    // Publish GW localKey via MQTT (/gateway/{id}/local_key) per v1.4 Section 2 Step 6
    {
      gateway_config_t gw_cfg;
      if (config_manager_load(&gw_cfg) == ESP_OK) {
        bool has_key = false;
        for (int i = 0; i < 32; i++) {
          if (gw_cfg.local_key[i] != 0) { has_key = true; break; }
        }
        if (!has_key) {
          crypto_generate_random(gw_cfg.local_key, 32);
          config_manager_save(&gw_cfg);
        }
        char lk_b64[64] = {0};
        size_t lk_len = 0;
        if (mbedtls_base64_encode((unsigned char *)lk_b64, sizeof(lk_b64), &lk_len, gw_cfg.local_key, 32) == 0) {
          lk_b64[lk_len] = '\0';
          char lk_topic[128], alt_lk_topic[128], lk_json[160];
          snprintf(lk_topic, sizeof(lk_topic), "/gateway/%s/local_key", s_device_id);
          snprintf(alt_lk_topic, sizeof(alt_lk_topic), "/gateway/%s/local_key", s_raw_device_id);
          snprintf(lk_json, sizeof(lk_json), "{\"localKey\":\"%s\",\"keyVersion\":1}", lk_b64);
          esp_mqtt_client_publish(client, lk_topic, lk_json, 0, 1, 0);
          if (strcmp(lk_topic, alt_lk_topic) != 0) {
            esp_mqtt_client_publish(client, alt_lk_topic, lk_json, 0, 1, 0);
          }
        }
      }
    }
    break;

  case MQTT_EVENT_DISCONNECTED:
    ESP_LOGW(TAG, "MQTT disconnected from broker.");
    s_mqtt_connected = false;
    break;

  case MQTT_EVENT_DATA: {
    ESP_LOGI(TAG, "MQTT incoming message received. Topic: %.*s",
             event->topic_len, event->topic);

    // Protocol v2 binary frame topics (case-insensitive onloi/v1/d/<id>/{cmd,reply,config} + sub-device routing)
    {
      char t_dev[64] = {0};
      char t_leaf[32] = {0};
      if (extract_proto_v2_topic_info(event->topic, event->topic_len,
                                      t_dev, sizeof(t_dev), t_leaf, sizeof(t_leaf))) {
        if (is_id_for_this_gateway(t_dev) &&
            (strcasecmp(t_leaf, "cmd") == 0 ||
             strcasecmp(t_leaf, "reply") == 0 ||
             strcasecmp(t_leaf, "config") == 0)) {
          ESP_LOG_BUFFER_HEX_LEVEL(TAG, event->data, event->data_len, ESP_LOG_DEBUG);
          handle_proto_v2_binary_cmd((const uint8_t *)event->data, (uint16_t)event->data_len, t_dev);
          break;
        } else if (!is_id_for_this_gateway(t_dev) && strcasecmp(t_leaf, "cmd") == 0) {
          ble_frame_t sub_f;
          if (ble_frame_parse_with_auth((const uint8_t *)event->data, (uint16_t)event->data_len, &sub_f, NULL, NULL) &&
              (sub_f.type == BLE_MSG_TYPE_CMD || sub_f.type == BLE_MSG_TYPE_REQ) &&
              !(sub_f.type == BLE_MSG_TYPE_REQ && sub_f.cmd == BLE_CMD_TIME_SYNC)) {
            if (sub_f.cmd == BLE_CMD_FIRMWARE_UPDATE ||
                sub_f.cmd == BLE_CMD_FIRMWARE_ABORT ||
                sub_f.cmd == BLE_CMD_GET_FIRMWARE_INFO) {
              handle_proto_v2_binary_cmd((const uint8_t *)event->data, (uint16_t)event->data_len, t_dev);
            } else {
              uint32_t sub_req_id = (sub_f.len >= 4) ? read_be32(sub_f.payload) : 0;
              send_mqtt_ack_exact(sub_f.seq, sub_req_id, 0x01, sub_f.cmd, OTA_ERR_NONE, t_dev);

              ble_lock_cmd_t ble_cmd;
              memset(&ble_cmd, 0, sizeof(ble_cmd));
              ble_cmd.op_type = BLE_OP_PASSTHROUGH_CMD;
              strncpy(ble_cmd.target_device_id, t_dev, sizeof(ble_cmd.target_device_id) - 1);
              subkey_entry_t sk;
              if (subkey_get_by_device_id(t_dev, &sk) == ESP_OK) {
                memcpy(ble_cmd.mac, sk.mac, 6);
                ble_cmd.addr_type = sk.addr_type;
              }
              snprintf(ble_cmd.service_uuid, sizeof(ble_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
              snprintf(ble_cmd.char_uuid, sizeof(ble_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
              snprintf(ble_cmd.tx_char_uuid, sizeof(ble_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);
              snprintf(ble_cmd.request_id, sizeof(ble_cmd.request_id), "%lu", (unsigned long)sub_req_id);
              ble_cmd.timeout_ms = 8000;
              ble_cmd.is_encrypted = false;
              size_t copy_len = ((size_t)event->data_len > sizeof(ble_cmd.cmd_data))
                                    ? sizeof(ble_cmd.cmd_data)
                                    : (size_t)event->data_len;
              memcpy(ble_cmd.cmd_data, event->data, copy_len);
              ble_cmd.cmd_len = (uint16_t)copy_len;

              if (ble_cmd_queue != NULL && xQueueSend(ble_cmd_queue, &ble_cmd, pdMS_TO_TICKS(1000)) == pdTRUE) {
                send_mqtt_ack_exact(sub_f.seq, sub_req_id, 0x03, sub_f.cmd, OTA_ERR_NONE, t_dev);
              } else {
                send_mqtt_ack_exact(sub_f.seq, sub_req_id, 0x04, sub_f.cmd, OTA_ERR_BUSY, t_dev);
              }
            }
          }
          break;
        }
      }
    }
    if ((topic_equals(event->topic, event->topic_len, s_sub_ota_topic) ||
         (strlen(s_alt_sub_ota_topic) > 0 &&
          topic_equals(event->topic, event->topic_len, s_alt_sub_ota_topic)) ||
         topic_equals(event->topic, event->topic_len, s_sub_cmd_topic) ||
         (strlen(s_alt_sub_cmd_topic) > 0 &&
          topic_equals(event->topic, event->topic_len, s_alt_sub_cmd_topic)) ||
         topic_equals(event->topic, event->topic_len, s_sub_unclaim_topic) ||
         (strlen(s_alt_sub_unclaim_topic) > 0 &&
          topic_equals(event->topic, event->topic_len, s_alt_sub_unclaim_topic))) &&
        event->data_len >= 19 && (uint8_t)event->data[0] == BLE_FRAME_SOF) {
      ESP_LOG_BUFFER_HEX_LEVEL(TAG, event->data, event->data_len, ESP_LOG_DEBUG);
      handle_proto_v2_binary_cmd((const uint8_t *)event->data, (uint16_t)event->data_len, get_cloud_device_id());
      break;
    }

    char *payload = malloc(event->data_len + 1);
    if (payload == NULL) {
      ESP_LOGE(TAG, "Out of memory to allocate payload buffer.");
      break;
    }
    memcpy(payload, event->data, event->data_len);
    payload[event->data_len] = '\0';
    ESP_LOGI(TAG, "Payload: %s", payload);

    // 1. /gateway/{id}/subkey_response and /gateway/{id}/subkey_sync
    if (topic_equals(event->topic, event->topic_len, s_sub_subkey_resp_topic) ||
        (strlen(s_alt_sub_subkey_resp_topic) > 0 &&
         topic_equals(event->topic, event->topic_len, s_alt_sub_subkey_resp_topic)) ||
        topic_equals(event->topic, event->topic_len, s_sub_subkey_sync_topic) ||
        (strlen(s_alt_sub_subkey_sync_topic) > 0 &&
         topic_equals(event->topic, event->topic_len, s_alt_sub_subkey_sync_topic))) {
      bool is_sync = topic_equals(event->topic, event->topic_len, s_sub_subkey_sync_topic) ||
                     (strlen(s_alt_sub_subkey_sync_topic) > 0 &&
                      topic_equals(event->topic, event->topic_len, s_alt_sub_subkey_sync_topic));
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *req_id_item = cJSON_GetObjectItem(root, "requestId");
        cJSON *dev_id_item = cJSON_GetObjectItem(root, "targetDeviceId");
        if (!cJSON_IsString(dev_id_item)) {
          dev_id_item = cJSON_GetObjectItem(root, "deviceId");
        }
        cJSON *key_b64_item = cJSON_GetObjectItem(root, "localKey");
        cJSON *ver_item = cJSON_GetObjectItem(root, "keyVersion");
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");

        const char *sync_res = "error";
        if (cJSON_IsString(dev_id_item) && cJSON_IsString(key_b64_item)) {
          uint8_t raw_key[32];
          size_t out_len = 0;
          int ret = mbedtls_base64_decode(raw_key, sizeof(raw_key), &out_len,
                                          (const unsigned char *)key_b64_item->valuestring,
                                          strlen(key_b64_item->valuestring));
          if (ret == 0 && out_len == 32) {
            subkey_entry_t entry;
            memset(&entry, 0, sizeof(entry));
            strncpy(entry.device_id, dev_id_item->valuestring, sizeof(entry.device_id) - 1);
            entry.key_version = (ver_item && cJSON_IsNumber(ver_item)) ? ver_item->valueint : 1;
            entry.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item)) ? addr_type_item->valueint : 0;
            if (cJSON_IsString(mac_item)) {
              mac_str_to_bytes(mac_item->valuestring, entry.mac);
            }
            memcpy(entry.local_key, raw_key, 32);
            subkey_put(&entry);
            mqtt_manager_subscribe_subdevice(entry.device_id);
            sync_res = "ok";
            ESP_LOGI(TAG, "Subkey for device '%s' saved to NVS via %s",
                     entry.device_id, is_sync ? "subkey_sync" : "subkey_response");

            if (!is_sync && s_subkey_req_sem != NULL) {
              xSemaphoreGive(s_subkey_req_sem);
            }
          } else {
            ESP_LOGE(TAG, "Failed to base64-decode localKey (ret=%d, len=%u)", ret, (unsigned)out_len);
          }
        }

        if (is_sync) {
          cJSON *ack = cJSON_CreateObject();
          if (ack != NULL) {
            if (req_id_item && cJSON_IsString(req_id_item)) {
              cJSON_AddStringToObject(ack, "requestId", req_id_item->valuestring);
            } else if (req_id_item && cJSON_IsNumber(req_id_item)) {
              cJSON_AddNumberToObject(ack, "requestId", req_id_item->valueint);
            }
            if (cJSON_IsString(dev_id_item)) {
              cJSON_AddStringToObject(ack, "targetDeviceId", dev_id_item->valuestring);
            }
            cJSON_AddStringToObject(ack, "result", sync_res);
            char *ack_str = cJSON_PrintUnformatted(ack);
            if (ack_str != NULL) {
              esp_mqtt_client_publish(client, s_pub_subkey_sync_ack_topic, ack_str, 0, 1, 0);
              if (strlen(s_alt_pub_subkey_sync_ack_topic) > 0 &&
                  strcmp(s_pub_subkey_sync_ack_topic, s_alt_pub_subkey_sync_ack_topic) != 0) {
                esp_mqtt_client_publish(client, s_alt_pub_subkey_sync_ack_topic, ack_str, 0, 1, 0);
              }
              free(ack_str);
            }
            cJSON_Delete(ack);
          }
        }
        cJSON_Delete(root);
      }
    }
    // 2. /gateway/{id}/command
    else if (topic_equals(event->topic, event->topic_len, s_sub_cmd_topic) ||
        (strlen(s_alt_sub_cmd_topic) > 0 &&
         topic_equals(event->topic, event->topic_len, s_alt_sub_cmd_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");
        cJSON *cmd_item = cJSON_GetObjectItem(root, "command");
        cJSON *srv_uuid_item = cJSON_GetObjectItem(root, "service_uuid");
        cJSON *chr_uuid_item = cJSON_GetObjectItem(root, "char_uuid");
        cJSON *tx_chr_uuid_item = cJSON_GetObjectItem(root, "tx_char_uuid");
        cJSON *req_id = cJSON_GetObjectItem(root, "requestId");
        cJSON *target_id = cJSON_GetObjectItem(root, "targetDeviceId");
        cJSON *timeout_item = cJSON_GetObjectItem(root, "timeout_ms");
        cJSON *enc_item = cJSON_GetObjectItem(root, "is_encrypted");

        bool has_target = (target_id && cJSON_IsString(target_id) && strlen(target_id->valuestring) > 0);
        bool has_mac = (mac_item && cJSON_IsString(mac_item) && strlen(mac_item->valuestring) > 0);
        bool target_is_gw = (!has_target || is_id_for_this_gateway(target_id->valuestring));
        bool mac_is_gw = (!has_mac || is_gw_mac_str(mac_item->valuestring));
        bool gw_handled = false;

        if (cJSON_IsString(cmd_item) && target_is_gw && mac_is_gw) {
          const char *cmd_str = cmd_item->valuestring;
          char req_buf[64] = {0};
          if (req_id && cJSON_IsString(req_id)) {
            snprintf(req_buf, sizeof(req_buf), "%s", req_id->valuestring);
          } else if (req_id && cJSON_IsNumber(req_id)) {
            snprintf(req_buf, sizeof(req_buf), "%d", req_id->valueint);
          }

          if (strcasecmp(cmd_str, "factory_reset") == 0 ||
              strcasecmp(cmd_str, "reset") == 0 ||
              strcasecmp(cmd_str, "unclaim") == 0 ||
              strcasecmp(cmd_str, "server_disconnect") == 0 ||
              strcasecmp(cmd_str, "wifi_reset") == 0) {
            ESP_LOGW(TAG, "GW JSON command '%s' received on /command -> factory reset & reboot", cmd_str);
            uint8_t zero_mac[6] = {0};
            mqtt_manager_publish_command_ack(req_buf, has_target ? target_id->valuestring : get_cloud_device_id(),
                                             zero_mac, "ok", NULL);
            vTaskDelay(pdMS_TO_TICKS(300));
            config_manager_reset();
            esp_restart();
            gw_handled = true;
          } else if ((strncasecmp(cmd_str, "4f01", 4) == 0 || strncasecmp(cmd_str, "4f02", 4) == 0) &&
                     strlen(cmd_str) >= 38) {
            uint8_t cmd_bytes[700];
            size_t cmd_len = hex_to_bytes(cmd_str, cmd_bytes, sizeof(cmd_bytes));
            if (cmd_len >= 19 && cmd_bytes[0] == BLE_FRAME_SOF &&
                (cmd_bytes[1] == 0x01 || cmd_bytes[1] == 0x02)) {
              uint8_t bcmd = cmd_bytes[3];
              bool is_gw_bcmd = (bcmd == BLE_CMD_SERVER_DISCONNECT ||
                                 bcmd == BLE_CMD_FACTORY_RESET ||
                                 bcmd == BLE_CMD_UNCLAIM ||
                                 bcmd == BLE_CMD_WIFI_RESET ||
                                 bcmd == BLE_CMD_GET_FIRMWARE_INFO ||
                                 (bcmd == BLE_CMD_FIRMWARE_UPDATE && cmd_len >= 24 && cmd_bytes[17 + 4] == FW_TARGET_UNIT1_ESP));
              if (is_gw_bcmd) {
                uint8_t zero_mac[6] = {0};
                mqtt_manager_publish_command_ack(req_buf, has_target ? target_id->valuestring : get_cloud_device_id(),
                                                 zero_mac, "ok", NULL);
                handle_proto_v2_binary_cmd(cmd_bytes, (uint16_t)cmd_len, get_cloud_device_id());
                gw_handled = true;
              }
            }
          }
        }

        if (gw_handled) {
          cJSON_Delete(root);
        } else if (cJSON_IsString(cmd_item) && (cJSON_IsString(mac_item) || cJSON_IsString(target_id))) {
          ble_lock_cmd_t ble_cmd;
          memset(&ble_cmd, 0, sizeof(ble_lock_cmd_t));
          ble_cmd.op_type = BLE_OP_PASSTHROUGH_CMD;

          if (cJSON_IsString(mac_item)) {
            mac_str_to_bytes(mac_item->valuestring, ble_cmd.mac);
          }
          if (cJSON_IsString(target_id)) {
            snprintf(ble_cmd.target_device_id, sizeof(ble_cmd.target_device_id), "%s", target_id->valuestring);
          }

          // If MAC is all zeroes, resolve from subkey store by targetDeviceId
          if (ble_cmd.mac[0] == 0 && ble_cmd.mac[1] == 0 && ble_cmd.mac[2] == 0 &&
              ble_cmd.mac[3] == 0 && ble_cmd.mac[4] == 0 && ble_cmd.mac[5] == 0) {
            subkey_entry_t sk;
            if (subkey_get_by_device_id(ble_cmd.target_device_id, &sk) == ESP_OK) {
              memcpy(ble_cmd.mac, sk.mac, 6);
              ble_cmd.addr_type = sk.addr_type;
            }
          } else {
            ble_cmd.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item))
                                    ? addr_type_item->valueint : 0;
          }

          if (cJSON_IsString(srv_uuid_item) && strlen(srv_uuid_item->valuestring) > 0) {
            snprintf(ble_cmd.service_uuid, sizeof(ble_cmd.service_uuid), "%s", srv_uuid_item->valuestring);
          } else {
            snprintf(ble_cmd.service_uuid, sizeof(ble_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
          }

          if (cJSON_IsString(chr_uuid_item) && strlen(chr_uuid_item->valuestring) > 0) {
            snprintf(ble_cmd.char_uuid, sizeof(ble_cmd.char_uuid), "%s", chr_uuid_item->valuestring);
          } else {
            snprintf(ble_cmd.char_uuid, sizeof(ble_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
          }

          if (cJSON_IsString(tx_chr_uuid_item) && strlen(tx_chr_uuid_item->valuestring) > 0) {
            snprintf(ble_cmd.tx_char_uuid, sizeof(ble_cmd.tx_char_uuid), "%s", tx_chr_uuid_item->valuestring);
          } else {
            snprintf(ble_cmd.tx_char_uuid, sizeof(ble_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);
          }

          if (req_id && cJSON_IsString(req_id)) {
            snprintf(ble_cmd.request_id, sizeof(ble_cmd.request_id), "%s", req_id->valuestring);
          } else if (req_id && cJSON_IsNumber(req_id)) {
            snprintf(ble_cmd.request_id, sizeof(ble_cmd.request_id), "%d", req_id->valueint);
          }

          cJSON *inline_key_item = cJSON_GetObjectItem(root, "localKey");
          cJSON *inline_ver_item = cJSON_GetObjectItem(root, "keyVersion");
          if (cJSON_IsString(inline_key_item) && strlen(inline_key_item->valuestring) > 0) {
            uint8_t raw_key[32];
            size_t out_len = 0;
            if (mbedtls_base64_decode(raw_key, sizeof(raw_key), &out_len,
                                      (const unsigned char *)inline_key_item->valuestring,
                                      strlen(inline_key_item->valuestring)) == 0 &&
                out_len == 32) {
              subkey_entry_t sk_entry;
              memset(&sk_entry, 0, sizeof(sk_entry));
              memcpy(sk_entry.mac, ble_cmd.mac, 6);
              sk_entry.addr_type = ble_cmd.addr_type;
              strncpy(sk_entry.device_id, ble_cmd.target_device_id, sizeof(sk_entry.device_id) - 1);
              memcpy(sk_entry.local_key, raw_key, 32);
              sk_entry.key_version = (inline_ver_item && cJSON_IsNumber(inline_ver_item)) ? inline_ver_item->valueint : 1;
              subkey_put(&sk_entry);
              mqtt_manager_subscribe_subdevice(sk_entry.device_id);
              ESP_LOGI(TAG, "Saved inline localKey from /command for '%s'", sk_entry.device_id);
            }
          }

          ble_cmd.timeout_ms = (timeout_item && cJSON_IsNumber(timeout_item)) ? timeout_item->valueint : 8000;
          ble_cmd.is_encrypted = (enc_item && cJSON_IsBool(enc_item)) ? cJSON_IsTrue(enc_item) : false;
          ble_cmd.cmd_len = hex_to_bytes(cmd_item->valuestring, ble_cmd.cmd_data, sizeof(ble_cmd.cmd_data));

          ESP_LOGI(TAG, "Decoded incoming passthrough command for ReqID: %s, target: %s, len: %u",
                   ble_cmd.request_id, ble_cmd.target_device_id, ble_cmd.cmd_len);

          if (ble_cmd_queue != NULL) {
            if (xQueueSend(ble_cmd_queue, &ble_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
              ESP_LOGE(TAG, "Failed to push command to ble_cmd_queue (queue full).");
              mqtt_manager_publish_command_ack(ble_cmd.request_id, ble_cmd.target_device_id, ble_cmd.mac, "error", "Queue full");
            }
          }
        } else {
          ESP_LOGE(TAG, "Invalid fields in JSON command payload (mac/targetDeviceId or command missing).");
        }
        cJSON_Delete(root);
      }
    }
    // 3. /gateway/{id}/ota
    else if (topic_equals(event->topic, event->topic_len, s_sub_ota_topic) ||
               (strlen(s_alt_sub_ota_topic) > 0 &&
                topic_equals(event->topic, event->topic_len, s_alt_sub_ota_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *url_item = cJSON_GetObjectItem(root, "url");
        cJSON *ver_item = cJSON_GetObjectItem(root, "version");
        cJSON *sha_item = cJSON_GetObjectItem(root, "sha256");
        cJSON *sig_item = cJSON_GetObjectItem(root, "signature");
        cJSON *cmd_item = cJSON_GetObjectItem(root, "command");

        if (cJSON_IsString(cmd_item) && strlen(cmd_item->valuestring) >= 38) {
          uint8_t cmd_bytes[700];
          size_t cmd_len = hex_to_bytes(cmd_item->valuestring, cmd_bytes, sizeof(cmd_bytes));
          if (cmd_len >= 19 && cmd_bytes[0] == BLE_FRAME_SOF) {
            handle_proto_v2_binary_cmd(cmd_bytes, (uint16_t)cmd_len, get_cloud_device_id());
          }
        } else if (cJSON_IsString(url_item)) {
          ota_update_params_t ota_params;
          memset(&ota_params, 0, sizeof(ota_params));
          strncpy(ota_params.url, url_item->valuestring, sizeof(ota_params.url) - 1);
          if (cJSON_IsString(ver_item))
            strncpy(ota_params.version, ver_item->valuestring, sizeof(ota_params.version) - 1);
          if (cJSON_IsString(sha_item))
            strncpy(ota_params.sha256, sha_item->valuestring, sizeof(ota_params.sha256) - 1);
          if (cJSON_IsString(sig_item))
            strncpy(ota_params.signature, sig_item->valuestring, sizeof(ota_params.signature) - 1);

          ESP_LOGI(TAG, "Received OTA update request: URL=%s, Ver=%s, SHA=%s",
                   ota_params.url, ota_params.version, ota_params.sha256);
          ota_manager_start_update(&ota_params);
        } else {
          ESP_LOGE(TAG, "Missing 'url' field in OTA JSON payload.");
        }
        cJSON_Delete(root);
      }
    }
    // 4. /gateway/{id}/sub_ota (v1.4 Section 6.2.4)
    else if (topic_equals(event->topic, event->topic_len, s_sub_sub_ota_topic) ||
               (strlen(s_alt_sub_sub_ota_topic) > 0 &&
                topic_equals(event->topic, event->topic_len, s_alt_sub_sub_ota_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *target_id = cJSON_GetObjectItem(root, "targetDeviceId");
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");
        cJSON *srv_uuid_item = cJSON_GetObjectItem(root, "service_uuid");
        cJSON *chr_uuid_item = cJSON_GetObjectItem(root, "char_uuid");
        cJSON *cmd_item = cJSON_GetObjectItem(root, "command");
        cJSON *req_id = cJSON_GetObjectItem(root, "requestId");
        cJSON *fw_target_item = cJSON_GetObjectItem(root, "firmwareTarget");

        if (cJSON_IsString(cmd_item)) {
          uint8_t cmd_bytes[700];
          size_t cmd_len = hex_to_bytes(cmd_item->valuestring, cmd_bytes, sizeof(cmd_bytes));
          ble_frame_t ota_f;
          bool is_ble_sub_ota = false;

          if (cmd_len >= 19 && ble_frame_parse_with_auth(cmd_bytes, (uint16_t)cmd_len, &ota_f, NULL, NULL) &&
              ota_f.cmd == BLE_CMD_FIRMWARE_UPDATE && ota_f.len >= 5) {
            uint8_t f_target = ota_f.payload[4];
            if (f_target == FW_TARGET_UNIT3_BLE_SUB_ESP || f_target == FW_TARGET_UNIT4_BLE_SUB_STM ||
                (fw_target_item && cJSON_IsNumber(fw_target_item) &&
                 (fw_target_item->valueint == 3 || fw_target_item->valueint == 4))) {
              is_ble_sub_ota = true;
            }
          }

          if (is_ble_sub_ota) {
            ESP_LOGI(TAG, "sub_ota: Detected v1.4/v2.20 BLE Sub-device FIRMWARE_UPDATE (0x53), starting GW staging OTA");
            handle_proto_v2_binary_cmd(cmd_bytes, (uint16_t)cmd_len, get_cloud_device_id());

            cJSON *ack = cJSON_CreateObject();
            cJSON_AddStringToObject(ack, "result", "accepted");
            if (cJSON_IsString(target_id)) {
              cJSON_AddStringToObject(ack, "targetDeviceId", target_id->valuestring);
            }
            if (req_id) {
              if (cJSON_IsString(req_id))
                cJSON_AddStringToObject(ack, "requestId", req_id->valuestring);
              else if (cJSON_IsNumber(req_id))
                cJSON_AddNumberToObject(ack, "requestId", req_id->valueint);
            }
            char *ack_str = cJSON_PrintUnformatted(ack);
            if (ack_str != NULL) {
              esp_mqtt_client_publish(client, s_pub_sub_ota_ack_topic, ack_str, 0, 1, 0);
              if (strlen(s_alt_pub_sub_ota_ack_topic) > 0 && strcmp(s_pub_sub_ota_ack_topic, s_alt_pub_sub_ota_ack_topic) != 0) {
                esp_mqtt_client_publish(client, s_alt_pub_sub_ota_ack_topic, ack_str, 0, 1, 0);
              }
              free(ack_str);
            }
            cJSON_Delete(ack);
          } else if (cJSON_IsString(mac_item)) {
            ble_lock_cmd_t sub_ota_cmd;
            memset(&sub_ota_cmd, 0, sizeof(ble_lock_cmd_t));
            sub_ota_cmd.op_type = BLE_OP_PASSTHROUGH_CMD;

            mac_str_to_bytes(mac_item->valuestring, sub_ota_cmd.mac);
            sub_ota_cmd.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item)) ? addr_type_item->valueint : 0;
            if (cJSON_IsString(target_id)) {
              snprintf(sub_ota_cmd.target_device_id, sizeof(sub_ota_cmd.target_device_id), "%s", target_id->valuestring);
            }
            if (cJSON_IsString(srv_uuid_item) && strlen(srv_uuid_item->valuestring) > 0) {
              snprintf(sub_ota_cmd.service_uuid, sizeof(sub_ota_cmd.service_uuid), "%s", srv_uuid_item->valuestring);
            } else {
              snprintf(sub_ota_cmd.service_uuid, sizeof(sub_ota_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
            }
            if (cJSON_IsString(chr_uuid_item) && strlen(chr_uuid_item->valuestring) > 0) {
              snprintf(sub_ota_cmd.char_uuid, sizeof(sub_ota_cmd.char_uuid), "%s", chr_uuid_item->valuestring);
            } else {
              snprintf(sub_ota_cmd.char_uuid, sizeof(sub_ota_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
            }
            snprintf(sub_ota_cmd.tx_char_uuid, sizeof(sub_ota_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);

            if (req_id && cJSON_IsString(req_id)) {
              snprintf(sub_ota_cmd.request_id, sizeof(sub_ota_cmd.request_id), "%s", req_id->valuestring);
            } else if (req_id && cJSON_IsNumber(req_id)) {
              snprintf(sub_ota_cmd.request_id, sizeof(sub_ota_cmd.request_id), "%d", req_id->valueint);
            }

            sub_ota_cmd.timeout_ms = 8000;
            sub_ota_cmd.cmd_len = (cmd_len <= sizeof(sub_ota_cmd.cmd_data)) ? (uint16_t)cmd_len : sizeof(sub_ota_cmd.cmd_data);
            memcpy(sub_ota_cmd.cmd_data, cmd_bytes, sub_ota_cmd.cmd_len);

            if (ble_cmd_queue != NULL) {
              xQueueSend(ble_cmd_queue, &sub_ota_cmd, pdMS_TO_TICKS(1000));
            }

            cJSON *ack = cJSON_CreateObject();
            cJSON_AddStringToObject(ack, "result", "relayed");
            if (strlen(sub_ota_cmd.target_device_id) > 0) {
              cJSON_AddStringToObject(ack, "targetDeviceId", sub_ota_cmd.target_device_id);
            }
            if (req_id) {
              if (cJSON_IsString(req_id))
                cJSON_AddStringToObject(ack, "requestId", req_id->valuestring);
              else if (cJSON_IsNumber(req_id))
                cJSON_AddNumberToObject(ack, "requestId", req_id->valueint);
            }
            char *ack_str = cJSON_PrintUnformatted(ack);
            if (ack_str != NULL) {
              esp_mqtt_client_publish(client, s_pub_sub_ota_ack_topic, ack_str, 0, 1, 0);
              if (strlen(s_alt_pub_sub_ota_ack_topic) > 0 && strcmp(s_pub_sub_ota_ack_topic, s_alt_pub_sub_ota_ack_topic) != 0) {
                esp_mqtt_client_publish(client, s_alt_pub_sub_ota_ack_topic, ack_str, 0, 1, 0);
              }
              free(ack_str);
            }
            cJSON_Delete(ack);
          }
        }
        cJSON_Delete(root);
      }
    }
    // 5. /gateway/{id}/device_claim
    else if (topic_equals(event->topic, event->topic_len, s_sub_claim_topic) ||
               (strlen(s_alt_sub_claim_topic) > 0 &&
                topic_equals(event->topic, event->topic_len, s_alt_sub_claim_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *req_id = cJSON_GetObjectItem(root, "requestId");
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");
        cJSON *srv_uuid_item = cJSON_GetObjectItem(root, "service_uuid");

        if (cJSON_IsString(mac_item)) {
          ESP_LOGI(TAG, "Enqueuing BLE device_claim for MAC: %s", mac_item->valuestring);

          ble_lock_cmd_t claim_cmd;
          memset(&claim_cmd, 0, sizeof(ble_lock_cmd_t));
          claim_cmd.op_type = BLE_OP_DEVICE_CLAIM;
          mac_str_to_bytes(mac_item->valuestring, claim_cmd.mac);
          claim_cmd.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item)) ? addr_type_item->valueint : 0;
          if (cJSON_IsString(srv_uuid_item) && strlen(srv_uuid_item->valuestring) > 0) {
            snprintf(claim_cmd.service_uuid, sizeof(claim_cmd.service_uuid), "%s", srv_uuid_item->valuestring);
          } else {
            snprintf(claim_cmd.service_uuid, sizeof(claim_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
          }
          snprintf(claim_cmd.char_uuid, sizeof(claim_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
          snprintf(claim_cmd.tx_char_uuid, sizeof(claim_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);

          if (req_id && cJSON_IsString(req_id)) {
            snprintf(claim_cmd.request_id, sizeof(claim_cmd.request_id), "%s", req_id->valuestring);
          } else if (req_id && cJSON_IsNumber(req_id)) {
            snprintf(claim_cmd.request_id, sizeof(claim_cmd.request_id), "%d", req_id->valueint);
          }
          claim_cmd.timeout_ms = 15000;

          if (ble_cmd_queue != NULL) {
            if (xQueueSend(ble_cmd_queue, &claim_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
              ESP_LOGE(TAG, "Failed to push claim request to ble_cmd_queue (queue full).");
              mqtt_manager_publish_claim_ack(claim_cmd.request_id, mac_item->valuestring, NULL, NULL, NULL, 0, "error", "Queue full");
            }
          }
        } else {
          ESP_LOGE(TAG, "Missing 'mac' in device_claim payload");
        }
        cJSON_Delete(root);
      }
    }
    // 6. /gateway/{id}/device_unclaim
    else if (topic_equals(event->topic, event->topic_len, s_sub_unclaim_topic) ||
               (strlen(s_alt_sub_unclaim_topic) > 0 &&
                topic_equals(event->topic, event->topic_len, s_alt_sub_unclaim_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *req_id = cJSON_GetObjectItem(root, "requestId");
        cJSON *target_id = cJSON_GetObjectItem(root, "targetDeviceId");
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");

        char req_str[64] = {0};
        if (req_id && cJSON_IsString(req_id)) {
          strncpy(req_str, req_id->valuestring, sizeof(req_str) - 1);
        } else if (req_id && cJSON_IsNumber(req_id)) {
          snprintf(req_str, sizeof(req_str), "%d", req_id->valueint);
        }
        char target_dev[32] = {0};
        if (target_id && cJSON_IsString(target_id)) {
          strncpy(target_dev, target_id->valuestring, sizeof(target_dev) - 1);
        }

        bool target_is_gw = (strlen(target_dev) == 0 || is_id_for_this_gateway(target_dev));
        bool mac_is_gw = (!cJSON_IsString(mac_item) || strlen(mac_item->valuestring) == 0 ||
                          is_gw_mac_str(mac_item->valuestring));
        if (target_is_gw && mac_is_gw) {
          ESP_LOGW(TAG, "GW JSON /device_unclaim received (target='%s') -> factory reset & reboot", target_dev);
          mqtt_manager_publish_unclaim_ack(req_str,
                                           (strlen(target_dev) > 0) ? target_dev : get_cloud_device_id(),
                                           "ok", NULL);
          vTaskDelay(pdMS_TO_TICKS(300));
          config_manager_reset();
          esp_restart();
          cJSON_Delete(root);
          free(payload);
          break;
        }

        ble_lock_cmd_t unclaim_cmd;
        memset(&unclaim_cmd, 0, sizeof(ble_lock_cmd_t));
        unclaim_cmd.op_type = BLE_OP_DEVICE_UNCLAIM;
        strncpy(unclaim_cmd.request_id, req_str, sizeof(unclaim_cmd.request_id) - 1);
        strncpy(unclaim_cmd.target_device_id, target_dev, sizeof(unclaim_cmd.target_device_id) - 1);
        unclaim_cmd.timeout_ms = 10000;

        bool found = false;
        if (cJSON_IsString(mac_item)) {
          mac_str_to_bytes(mac_item->valuestring, unclaim_cmd.mac);
          unclaim_cmd.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item)) ? addr_type_item->valueint : 0;
          found = true;
        } else if (strlen(target_dev) > 0) {
          subkey_entry_t sk;
          if (subkey_get_by_device_id(target_dev, &sk) == ESP_OK) {
            memcpy(unclaim_cmd.mac, sk.mac, 6);
            unclaim_cmd.addr_type = sk.addr_type;
            found = true;
          }
        }

        if (!found) {
          ESP_LOGE(TAG, "Unclaim failed: device '%s' not found in local key store", target_dev);
          mqtt_manager_publish_unclaim_ack(req_str, target_dev, "error", "Device not found in NVS");
        } else {
          snprintf(unclaim_cmd.service_uuid, sizeof(unclaim_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
          snprintf(unclaim_cmd.char_uuid, sizeof(unclaim_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
          snprintf(unclaim_cmd.tx_char_uuid, sizeof(unclaim_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);

          if (ble_cmd_queue != NULL) {
            if (xQueueSend(ble_cmd_queue, &unclaim_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
              ESP_LOGE(TAG, "Failed to push unclaim to ble_cmd_queue (queue full)");
              mqtt_manager_publish_unclaim_ack(req_str, target_dev, "error", "Queue full");
            }
          }
        }
        cJSON_Delete(root);
      }
    }
    // 7. /gateway/{id}/key_rotate
    else if (topic_equals(event->topic, event->topic_len, s_sub_keyrot_topic) ||
               (strlen(s_alt_sub_keyrot_topic) > 0 &&
                topic_equals(event->topic, event->topic_len, s_alt_sub_keyrot_topic))) {
      cJSON *root = cJSON_Parse(payload);
      if (root != NULL) {
        cJSON *req_id = cJSON_GetObjectItem(root, "requestId");
        cJSON *target_id = cJSON_GetObjectItem(root, "targetDeviceId");
        cJSON *ver_item = cJSON_GetObjectItem(root, "currentKeyVersion");
        cJSON *mac_item = cJSON_GetObjectItem(root, "mac");
        cJSON *addr_type_item = cJSON_GetObjectItem(root, "addr_type");

        char req_str[64] = {0};
        if (req_id && cJSON_IsString(req_id)) {
          strncpy(req_str, req_id->valuestring, sizeof(req_str) - 1);
        } else if (req_id && cJSON_IsNumber(req_id)) {
          snprintf(req_str, sizeof(req_str), "%d", req_id->valueint);
        }
        char target_dev[32] = {0};
        if (target_id && cJSON_IsString(target_id)) {
          strncpy(target_dev, target_id->valuestring, sizeof(target_dev) - 1);
        }

        ble_lock_cmd_t rot_cmd;
        memset(&rot_cmd, 0, sizeof(ble_lock_cmd_t));
        rot_cmd.op_type = BLE_OP_KEY_ROTATE;
        strncpy(rot_cmd.request_id, req_str, sizeof(rot_cmd.request_id) - 1);
        strncpy(rot_cmd.target_device_id, target_dev, sizeof(rot_cmd.target_device_id) - 1);
        rot_cmd.current_key_version = (ver_item && cJSON_IsNumber(ver_item)) ? ver_item->valueint : 1;
        rot_cmd.timeout_ms = 10000;

        bool found = false;
        if (cJSON_IsString(mac_item)) {
          mac_str_to_bytes(mac_item->valuestring, rot_cmd.mac);
          rot_cmd.addr_type = (addr_type_item && cJSON_IsNumber(addr_type_item)) ? addr_type_item->valueint : 0;
          found = true;
        } else if (strlen(target_dev) > 0) {
          subkey_entry_t sk;
          if (subkey_get_by_device_id(target_dev, &sk) == ESP_OK) {
            memcpy(rot_cmd.mac, sk.mac, 6);
            rot_cmd.addr_type = sk.addr_type;
            found = true;
          }
        }

        if (!found) {
          ESP_LOGE(TAG, "Key rotate failed: device '%s' not found in local key store", target_dev);
          mqtt_manager_publish_keyrot_ack(req_str, target_dev, NULL, 0, "error", "Device not found in NVS");
        } else {
          snprintf(rot_cmd.service_uuid, sizeof(rot_cmd.service_uuid), "%s", ONLOI_NUS_SVC_UUID);
          snprintf(rot_cmd.char_uuid, sizeof(rot_cmd.char_uuid), "%s", ONLOI_NUS_RX_UUID);
          snprintf(rot_cmd.tx_char_uuid, sizeof(rot_cmd.tx_char_uuid), "%s", ONLOI_NUS_TX_UUID);

          if (ble_cmd_queue != NULL) {
            if (xQueueSend(ble_cmd_queue, &rot_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
              ESP_LOGE(TAG, "Failed to push key rotate to ble_cmd_queue (queue full)");
              mqtt_manager_publish_keyrot_ack(req_str, target_dev, NULL, 0, "error", "Queue full");
            }
          }
        }
        cJSON_Delete(root);
      }
    }

    free(payload);
    break;
  }

  case MQTT_EVENT_PUBLISHED:
    ESP_LOGD(TAG, "Publish complete (Msg ID: %d)", event->msg_id);
    break;

  case MQTT_EVENT_ERROR:
    ESP_LOGE(TAG, "MQTT event error: %d", event->error_handle->error_type);
    break;

  default:
    break;
  }
}

static void mqtt_publisher_task(void *pvParameters) {
  ble_scan_report_t report;
  ESP_LOGI(TAG, "MQTT Publisher Task started.");

  while (1) {
    if (xQueueReceive(ble_scan_queue, &report, portMAX_DELAY) == pdTRUE) {
      if (!s_mqtt_connected || client == NULL || ota_manager_is_running()) {
        continue;
      }

      cJSON *root = cJSON_CreateObject();
      if (root == NULL) {
        continue;
      }

      char mac_str[18];
      snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
               report.mac[0], report.mac[1], report.mac[2], report.mac[3],
               report.mac[4], report.mac[5]);

      char hex_data[64] = {0};
      bytes_to_hex(report.data, report.data_len, hex_data);

      cJSON_AddStringToObject(root, "mac", mac_str);
      cJSON_AddNumberToObject(root, "rssi", report.rssi);
      cJSON_AddStringToObject(root, "data", hex_data);
      if (strlen(report.device_code) > 0) {
        cJSON_AddStringToObject(root, "deviceCode", report.device_code);
      }
      cJSON_AddBoolToObject(root, "is_onloi", report.is_onloi_beacon);
      cJSON_AddBoolToObject(root, "claimed", report.claimed);

      char *json_str = cJSON_PrintUnformatted(root);
      if (json_str != NULL) {
        esp_mqtt_client_publish(client, s_pub_scan_topic, json_str, 0, 1, 0);
        if (strlen(s_alt_pub_scan_topic) > 0 &&
            strcmp(s_pub_scan_topic, s_alt_pub_scan_topic) != 0) {
          esp_mqtt_client_publish(client, s_alt_pub_scan_topic, json_str, 0, 1, 0);
        }
        free(json_str);
      }
      cJSON_Delete(root);
    }
  }
}

esp_err_t mqtt_manager_init(const char *uri, uint16_t port,
                            const char *device_id, const char *client_id,
                            const char *username, const char *password,
                            uint16_t session_epoch) {
  ESP_LOGI(TAG, "Initializing MQTT Manager (URI: %s, Port: %d, Device ID: %s)",
           uri, port, device_id);

  if (s_subkey_req_sem == NULL) {
    s_subkey_req_sem = xSemaphoreCreateBinary();
  }

  strncpy(s_device_id, device_id, sizeof(s_device_id) - 1);
  s_session_epoch = session_epoch;

  int raw_len = 0;
  for (size_t i = 0; i < strlen(device_id) && raw_len < (int)sizeof(s_raw_device_id) - 1; i++) {
    if (device_id[i] != ':') {
      s_raw_device_id[raw_len++] = device_id[i];
    }
  }
  s_raw_device_id[raw_len] = '\0';

  sprintf(s_pub_scan_topic, "/gateway/%s/scan_report", s_device_id);
  sprintf(s_alt_pub_scan_topic, "/gateway/%s/scan_report", s_raw_device_id);
  sprintf(s_pub_status_topic, "/gateway/%s/status", s_device_id);
  sprintf(s_alt_pub_status_topic, "/gateway/%s/status", s_raw_device_id);
  sprintf(s_pub_notify_topic, "/gateway/%s/notify", s_device_id);
  sprintf(s_alt_pub_notify_topic, "/gateway/%s/notify", s_raw_device_id);
  sprintf(s_pub_ota_status_topic, "/gateway/%s/ota/status", s_device_id);
  sprintf(s_sub_cmd_topic, "/gateway/%s/command", s_device_id);
  sprintf(s_alt_sub_cmd_topic, "/gateway/%s/command", s_raw_device_id);
  sprintf(s_pub_cmd_ack_topic, "/gateway/%s/command/ack", s_device_id);
  sprintf(s_alt_pub_cmd_ack_topic, "/gateway/%s/command/ack", s_raw_device_id);
  sprintf(s_sub_ota_topic, "/gateway/%s/ota", s_device_id);
  sprintf(s_alt_sub_ota_topic, "/gateway/%s/ota", s_raw_device_id);
  sprintf(s_sub_sub_ota_topic, "/gateway/%s/sub_ota", s_device_id);
  sprintf(s_alt_sub_sub_ota_topic, "/gateway/%s/sub_ota", s_raw_device_id);
  sprintf(s_pub_sub_ota_ack_topic, "/gateway/%s/sub_ota/ack", s_device_id);
  sprintf(s_alt_pub_sub_ota_ack_topic, "/gateway/%s/sub_ota/ack", s_raw_device_id);
  sprintf(s_sub_claim_topic, "/gateway/%s/device_claim", s_device_id);
  sprintf(s_alt_sub_claim_topic, "/gateway/%s/device_claim", s_raw_device_id);
  sprintf(s_pub_claim_ack_topic, "/gateway/%s/device_claim/ack", s_device_id);
  sprintf(s_alt_pub_claim_ack_topic, "/gateway/%s/device_claim/ack", s_raw_device_id);
  sprintf(s_sub_unclaim_topic, "/gateway/%s/device_unclaim", s_device_id);
  sprintf(s_alt_sub_unclaim_topic, "/gateway/%s/device_unclaim", s_raw_device_id);
  sprintf(s_pub_unclaim_ack_topic, "/gateway/%s/device_unclaim/ack", s_device_id);
  sprintf(s_alt_pub_unclaim_ack_topic, "/gateway/%s/device_unclaim/ack", s_raw_device_id);
  sprintf(s_sub_keyrot_topic, "/gateway/%s/key_rotate", s_device_id);
  sprintf(s_alt_sub_keyrot_topic, "/gateway/%s/key_rotate", s_raw_device_id);
  sprintf(s_pub_keyrot_ack_topic, "/gateway/%s/key_rotate/ack", s_device_id);
  sprintf(s_alt_pub_keyrot_ack_topic, "/gateway/%s/key_rotate/ack", s_raw_device_id);
  sprintf(s_pub_subkey_req_topic, "/gateway/%s/subkey_request", s_device_id);
  sprintf(s_alt_pub_subkey_req_topic, "/gateway/%s/subkey_request", s_raw_device_id);
  sprintf(s_sub_subkey_resp_topic, "/gateway/%s/subkey_response", s_device_id);
  sprintf(s_alt_sub_subkey_resp_topic, "/gateway/%s/subkey_response", s_raw_device_id);
  sprintf(s_sub_subkey_sync_topic, "/gateway/%s/subkey_sync", s_device_id);
  sprintf(s_alt_sub_subkey_sync_topic, "/gateway/%s/subkey_sync", s_raw_device_id);
  sprintf(s_pub_subkey_sync_ack_topic, "/gateway/%s/subkey_sync/ack", s_device_id);
  sprintf(s_alt_pub_subkey_sync_ack_topic, "/gateway/%s/subkey_sync/ack", s_raw_device_id);

  snprintf(s_proto_lifecycle_topic, sizeof(s_proto_lifecycle_topic), "onloi/v1/d/%s/lifecycle", s_device_id);
  snprintf(s_alt_proto_lifecycle_topic, sizeof(s_alt_proto_lifecycle_topic), "onloi/v1/d/%s/lifecycle", s_raw_device_id);
  snprintf(s_proto_event_topic, sizeof(s_proto_event_topic), "onloi/v1/d/%s/event", s_device_id);
  snprintf(s_alt_proto_event_topic, sizeof(s_alt_proto_event_topic), "onloi/v1/d/%s/event", s_raw_device_id);
  snprintf(s_sub_proto_cmd_topic, sizeof(s_sub_proto_cmd_topic), "onloi/v1/d/%s/cmd", s_device_id);
  snprintf(s_alt_sub_proto_cmd_topic, sizeof(s_alt_sub_proto_cmd_topic), "onloi/v1/d/%s/cmd", s_raw_device_id);
  snprintf(s_sub_proto_reply_topic, sizeof(s_sub_proto_reply_topic), "onloi/v1/d/%s/reply", s_device_id);
  snprintf(s_sub_proto_config_topic, sizeof(s_sub_proto_config_topic), "onloi/v1/d/%s/config", s_device_id);

  memset(s_cloud_device_id, 0, sizeof(s_cloud_device_id));
  memset(s_cloud_proto_lifecycle_topic, 0, sizeof(s_cloud_proto_lifecycle_topic));
  memset(s_cloud_proto_event_topic, 0, sizeof(s_cloud_proto_event_topic));
  if (client_id != NULL && strlen(client_id) > 0 && strncmp(client_id, "gw-", 3) != 0) {
    const char *cid_stripped = (strncmp(client_id, "onloi_d_", 8) == 0 && strlen(client_id) > 8)
                                   ? (client_id + 8)
                                   : client_id;
    strncpy(s_cloud_device_id, cid_stripped, sizeof(s_cloud_device_id) - 1);
    snprintf(s_cloud_proto_lifecycle_topic, sizeof(s_cloud_proto_lifecycle_topic), "onloi/v1/d/%s/lifecycle", s_cloud_device_id);
    snprintf(s_cloud_proto_event_topic, sizeof(s_cloud_proto_event_topic), "onloi/v1/d/%s/event", s_cloud_device_id);
  }

  ota_manager_set_status_cb(mqtt_manager_publish_ota_status);
  ota_manager_set_fw_status_cb(mqtt_on_fw_status);

  static char s_mqtt_host[64] = {0};
  memset(s_mqtt_host, 0, sizeof(s_mqtt_host));
  const char *p = strstr(uri, "://");
  if (p != NULL) {
    p += 3;
    const char *colon = strchr(p, ':');
    if (colon != NULL) {
      strncpy(s_mqtt_host, p, colon - p);
    } else {
      const char *slash = strchr(p, '/');
      if (slash != NULL) {
        strncpy(s_mqtt_host, p, slash - p);
      } else {
        strncpy(s_mqtt_host, p, sizeof(s_mqtt_host) - 1);
      }
    }
  } else {
    strncpy(s_mqtt_host, uri, sizeof(s_mqtt_host) - 1);
  }

  static char s_mqtt_client_id[64] = {0};
  if (client_id != NULL && strlen(client_id) > 0) {
    strncpy(s_mqtt_client_id, client_id, sizeof(s_mqtt_client_id) - 1);
  } else {
    snprintf(s_mqtt_client_id, sizeof(s_mqtt_client_id), "gw-%s", s_device_id);
  }

  static char s_mqtt_username[64] = {0};
  if (username != NULL) {
    strncpy(s_mqtt_username, username, sizeof(s_mqtt_username) - 1);
  }
  static char s_mqtt_password[64] = {0};
  if (password != NULL) {
    strncpy(s_mqtt_password, password, sizeof(s_mqtt_password) - 1);
  }

  esp_mqtt_transport_t transport = (port == 8883) ? MQTT_TRANSPORT_OVER_SSL : MQTT_TRANSPORT_OVER_TCP;

  esp_mqtt_client_config_t mqtt_cfg = {
      .broker.address.hostname = s_mqtt_host,
      .broker.address.port = port,
      .broker.address.transport = transport,
      .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
      .credentials.username = s_mqtt_username,
      .credentials.authentication.password = s_mqtt_password,
      .credentials.client_id = s_mqtt_client_id,
      .session = {.disable_clean_session = true,
                  .keepalive = MQTT_KEEPALIVE_SEC,
                  .last_will = {.topic = s_pub_status_topic,
                                .msg = "{\"status\":\"offline\"}",
                                .msg_len = 0,
                                .qos = 1,
                                .retain = 1}}};

  client = esp_mqtt_client_init(&mqtt_cfg);
  if (client == NULL) {
    ESP_LOGE(TAG, "Failed to initialize ESP MQTT Client.");
    return ESP_FAIL;
  }

  esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
  return ESP_OK;
}

esp_err_t mqtt_manager_start(void) {
  if (client == NULL) {
    ESP_LOGE(TAG, "Cannot start MQTT client (not initialized).");
    return ESP_ERR_INVALID_STATE;
  }

  ESP_LOGI(TAG, "Starting MQTT connection to broker...");
  esp_err_t err = esp_mqtt_client_start(client);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Failed to start MQTT client: %s", esp_err_to_name(err));
    return err;
  }

  xTaskCreate(&mqtt_publisher_task, "mqtt_pub_task", 4096, NULL, 5, NULL);
  return ESP_OK;
}

esp_err_t mqtt_manager_stop(void) {
  if (client == NULL) return ESP_OK;
  ESP_LOGI(TAG, "Stopping MQTT Client...");
  esp_err_t err = esp_mqtt_client_stop(client);
  if (err == ESP_OK) {
    s_mqtt_connected = false;
    ESP_LOGI(TAG, "MQTT Client stopped.");
  }
  return err;
}

bool mqtt_manager_is_connected(void) { return s_mqtt_connected; }

void mqtt_manager_publish_notification(const uint8_t *mac, const uint8_t *data, size_t data_len) {
  mqtt_manager_publish_notification_ext(mac, NULL, NULL, data, data_len);
}

void mqtt_manager_publish_notification_ext(const uint8_t *mac,
                                           const char *request_id,
                                           const char *target_device_id,
                                           const uint8_t *data,
                                           size_t data_len) {
  mqtt_notify_relay_t relay;
  memset(&relay, 0, sizeof(relay));
  if (mac) memcpy(relay.mac, mac, 6);
  if (request_id) strncpy(relay.request_id, request_id, sizeof(relay.request_id) - 1);
  if (target_device_id) strncpy(relay.target_device_id, target_device_id, sizeof(relay.target_device_id) - 1);
  relay.frame_data = data;
  relay.frame_len = data_len;
  relay.result = "ok";
  mqtt_manager_publish_notify_relay(&relay);
}

void mqtt_manager_publish_notify_relay(const mqtt_notify_relay_t *relay) {
  if (!s_mqtt_connected || client == NULL || relay == NULL) return;

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) return;

  char mac_str[18];
  snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
           relay->mac[0], relay->mac[1], relay->mac[2],
           relay->mac[3], relay->mac[4], relay->mac[5]);
  cJSON_AddStringToObject(root, "mac", mac_str);

  if (strlen(relay->target_device_id) > 0) {
    cJSON_AddStringToObject(root, "targetDeviceId", relay->target_device_id);
  }
  if (strlen(relay->request_id) > 0) {
    cJSON_AddStringToObject(root, "requestId", relay->request_id);
  }

  // Section 7.2: sessionEphemeralPubKeys: {peer: <hex>, device: <hex>}
  if (relay->gw_eph_pub != NULL && relay->dev_eph_pub != NULL) {
    cJSON *eph_obj = cJSON_CreateObject();
    char peer_hex[65] = {0};
    char dev_hex[65] = {0};
    bytes_to_hex(relay->gw_eph_pub, 32, peer_hex);
    bytes_to_hex(relay->dev_eph_pub, 32, dev_hex);
    cJSON_AddStringToObject(eph_obj, "peer", peer_hex);
    cJSON_AddStringToObject(eph_obj, "device", dev_hex);
    cJSON_AddItemToObject(root, "sessionEphemeralPubKeys", eph_obj);
  }

  // Section 7.2: connNonce: <hex>
  if (relay->conn_nonce != NULL) {
    char nonce_hex[17] = {0};
    bytes_to_hex(relay->conn_nonce, 8, nonce_hex);
    cJSON_AddStringToObject(root, "connNonce", nonce_hex);
  }

  // Raw encrypted frame hex
  if (relay->frame_data != NULL && relay->frame_len > 0) {
    char *data_hex = malloc(relay->frame_len * 2 + 1);
    if (data_hex != NULL) {
      bytes_to_hex(relay->frame_data, relay->frame_len, data_hex);
      cJSON_AddStringToObject(root, "data", data_hex);
      free(data_hex);
    }
  }

  // Decrypted plaintext v2.19/v2.20 Onloi frame hex, seq & CMD code (v1.4 Section 7.2)
  if (relay->has_seq) {
    cJSON_AddNumberToObject(root, "seq", relay->seq);
  }
  if (relay->has_cmd) {
    cJSON_AddNumberToObject(root, "cmd", relay->cmd_code);
  }
  if (relay->dec_frame_data != NULL && relay->dec_frame_len > 0) {
    char *dec_hex = malloc(relay->dec_frame_len * 2 + 1);
    if (dec_hex != NULL) {
      bytes_to_hex(relay->dec_frame_data, relay->dec_frame_len, dec_hex);
      cJSON_AddStringToObject(root, "decrypted_data", dec_hex);
      free(dec_hex);
    }
  }

  cJSON_AddStringToObject(root, "result", (relay->result != NULL) ? relay->result : "ok");
  if (relay->reason != NULL && strlen(relay->reason) > 0) {
    cJSON_AddStringToObject(root, "reason", relay->reason);
  }

  char *json_str = cJSON_PrintUnformatted(root);
  if (json_str != NULL) {
    ESP_LOGI(TAG, "[NOTIFY RELAY] %s", json_str);
    esp_mqtt_client_publish(client, s_pub_notify_topic, json_str, 0, 1, 0);
    if (strlen(s_alt_pub_notify_topic) > 0 &&
        strcmp(s_pub_notify_topic, s_alt_pub_notify_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_notify_topic, json_str, 0, 1, 0);
    }
    free(json_str);
  }
  cJSON_Delete(root);
}

void mqtt_manager_publish_command_ack(const char *request_id,
                                      const char *target_device_id,
                                      const uint8_t *mac,
                                      const char *result,
                                      const char *reason) {
  if (!s_mqtt_connected || client == NULL) return;

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) return;

  if (request_id && strlen(request_id) > 0) {
    cJSON_AddStringToObject(root, "requestId", request_id);
  }
  if (target_device_id && strlen(target_device_id) > 0) {
    cJSON_AddStringToObject(root, "targetDeviceId", target_device_id);
  }
  if (mac != NULL) {
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "mac", mac_str);
  }
  cJSON_AddStringToObject(root, "result", result ? result : "ok");
  if (reason && strlen(reason) > 0) {
    cJSON_AddStringToObject(root, "reason", reason);
  }

  char *json_str = cJSON_PrintUnformatted(root);
  if (json_str != NULL) {
    ESP_LOGI(TAG, "[COMMAND ACK] %s", json_str);
    esp_mqtt_client_publish(client, s_pub_cmd_ack_topic, json_str, 0, 1, 0);
    esp_mqtt_client_publish(client, s_pub_notify_topic, json_str, 0, 1, 0);
    if (strlen(s_alt_pub_notify_topic) > 0 &&
        strcmp(s_pub_notify_topic, s_alt_pub_notify_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_notify_topic, json_str, 0, 1, 0);
    }
    free(json_str);
  }
  cJSON_Delete(root);
}

void mqtt_manager_publish_ota_status(const char *status, const char *reason) {
  if (!s_mqtt_connected || client == NULL) return;

  cJSON *root = cJSON_CreateObject();
  if (root == NULL) return;

  cJSON_AddStringToObject(root, "status", status);
  if (reason != NULL) {
    cJSON_AddStringToObject(root, "reason", reason);
  }

  char *json_str = cJSON_PrintUnformatted(root);
  if (json_str != NULL) {
    ESP_LOGI(TAG, "[OTA STATUS] %s", json_str);
    esp_mqtt_client_publish(client, s_pub_ota_status_topic, json_str, 0, 1, 0);
    free(json_str);
  }
  cJSON_Delete(root);
}

void mqtt_manager_publish_claim_ack(const char *request_id, const char *mac,
                                    const char *device_id,
                                    const char *device_code,
                                    const char *local_key_b64, int key_version,
                                    const char *result, const char *error_msg) {
  if (!s_mqtt_connected || client == NULL) return;

  cJSON *ack = cJSON_CreateObject();
  if (ack == NULL) return;

  if (request_id && strlen(request_id) > 0) {
    cJSON_AddStringToObject(ack, "requestId", request_id);
  }
  if (mac && strlen(mac) > 0) {
    cJSON_AddStringToObject(ack, "mac", mac);
  }
  if (device_id && strlen(device_id) > 0) {
    cJSON_AddStringToObject(ack, "deviceId", device_id);
    if (result == NULL || strcasecmp(result, "ok") == 0) {
      mqtt_manager_subscribe_subdevice(device_id);
    }
  }
  if (device_code && strlen(device_code) > 0) {
    cJSON_AddStringToObject(ack, "deviceCode", device_code);
  }
  if (local_key_b64 && strlen(local_key_b64) > 0) {
    cJSON_AddStringToObject(ack, "localKey", local_key_b64);
    cJSON_AddNumberToObject(ack, "keyVersion", key_version > 0 ? key_version : 1);
  }
  cJSON_AddStringToObject(ack, "result", result ? result : "ok");
  if (error_msg && strlen(error_msg) > 0) {
    cJSON_AddStringToObject(ack, "error", error_msg);
  }

  char *ack_str = cJSON_PrintUnformatted(ack);
  if (ack_str != NULL) {
    ESP_LOGI(TAG, "[PUBLISH CLAIM ACK] %s", ack_str);
    esp_mqtt_client_publish(client, s_pub_claim_ack_topic, ack_str, 0, 1, 0);
    if (strlen(s_alt_pub_claim_ack_topic) > 0 &&
        strcmp(s_pub_claim_ack_topic, s_alt_pub_claim_ack_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_claim_ack_topic, ack_str, 0, 1, 0);
    }
    free(ack_str);
  }
  cJSON_Delete(ack);
}

void mqtt_manager_publish_unclaim_ack(const char *request_id,
                                      const char *target_device_id,
                                      const char *result,
                                      const char *reason) {
  if (!s_mqtt_connected || client == NULL) return;

  cJSON *ack = cJSON_CreateObject();
  if (ack == NULL) return;

  if (request_id && strlen(request_id) > 0) {
    cJSON_AddStringToObject(ack, "requestId", request_id);
  }
  if (target_device_id && strlen(target_device_id) > 0) {
    cJSON_AddStringToObject(ack, "targetDeviceId", target_device_id);
  }
  cJSON_AddStringToObject(ack, "result", result ? result : "ok");
  if (reason && strlen(reason) > 0) {
    cJSON_AddStringToObject(ack, "reason", reason);
  }

  char *ack_str = cJSON_PrintUnformatted(ack);
  if (ack_str != NULL) {
    ESP_LOGI(TAG, "[PUBLISH UNCLAIM ACK] %s", ack_str);
    esp_mqtt_client_publish(client, s_pub_unclaim_ack_topic, ack_str, 0, 1, 0);
    if (strlen(s_alt_pub_unclaim_ack_topic) > 0 &&
        strcmp(s_pub_unclaim_ack_topic, s_alt_pub_unclaim_ack_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_unclaim_ack_topic, ack_str, 0, 1, 0);
    }
    free(ack_str);
  }
  cJSON_Delete(ack);
}

void mqtt_manager_publish_keyrot_ack(const char *request_id,
                                     const char *target_device_id,
                                     const char *new_local_key_b64,
                                     int key_version,
                                     const char *result,
                                     const char *reason) {
  if (!s_mqtt_connected || client == NULL) return;

  cJSON *ack = cJSON_CreateObject();
  if (ack == NULL) return;

  if (request_id && strlen(request_id) > 0) {
    cJSON_AddStringToObject(ack, "requestId", request_id);
  }
  if (target_device_id && strlen(target_device_id) > 0) {
    cJSON_AddStringToObject(ack, "targetDeviceId", target_device_id);
  }
  if (new_local_key_b64 && strlen(new_local_key_b64) > 0) {
    cJSON_AddStringToObject(ack, "newLocalKey", new_local_key_b64);
    cJSON_AddNumberToObject(ack, "keyVersion", key_version);
  }
  cJSON_AddStringToObject(ack, "result", result ? result : "ok");
  if (reason && strlen(reason) > 0) {
    cJSON_AddStringToObject(ack, "reason", reason);
  }

  char *ack_str = cJSON_PrintUnformatted(ack);
  if (ack_str != NULL) {
    ESP_LOGI(TAG, "[PUBLISH KEYROT ACK] %s", ack_str);
    esp_mqtt_client_publish(client, s_pub_keyrot_ack_topic, ack_str, 0, 1, 0);
    if (strlen(s_alt_pub_keyrot_ack_topic) > 0 &&
        strcmp(s_pub_keyrot_ack_topic, s_alt_pub_keyrot_ack_topic) != 0) {
      esp_mqtt_client_publish(client, s_alt_pub_keyrot_ack_topic, ack_str, 0, 1, 0);
    }
    free(ack_str);
  }
  cJSON_Delete(ack);
}

esp_err_t mqtt_manager_request_subkey(const char *device_id, uint32_t timeout_ms) {
  if (!device_id || strlen(device_id) == 0 || !s_mqtt_connected || client == NULL) {
    return ESP_ERR_INVALID_STATE;
  }

  if (s_subkey_req_sem != NULL) {
    while (xSemaphoreTake(s_subkey_req_sem, 0) == pdTRUE) {}
  }

  cJSON *req = cJSON_CreateObject();
  if (req == NULL) return ESP_ERR_NO_MEM;
  cJSON_AddStringToObject(req, "deviceId", device_id);

  char *req_str = cJSON_PrintUnformatted(req);
  if (req_str == NULL) {
    cJSON_Delete(req);
    return ESP_ERR_NO_MEM;
  }

  ESP_LOGI(TAG, "[SUBKEY REQUEST] Publishing to %s: %s", s_pub_subkey_req_topic, req_str);
  esp_mqtt_client_publish(client, s_pub_subkey_req_topic, req_str, 0, 1, 0);
  if (strlen(s_alt_pub_subkey_req_topic) > 0 &&
      strcmp(s_pub_subkey_req_topic, s_alt_pub_subkey_req_topic) != 0) {
    esp_mqtt_client_publish(client, s_alt_pub_subkey_req_topic, req_str, 0, 1, 0);
  }
  free(req_str);
  cJSON_Delete(req);

  if (s_subkey_req_sem != NULL) {
    if (xSemaphoreTake(s_subkey_req_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
      subkey_entry_t sk;
      if (subkey_get_by_device_id(device_id, &sk) == ESP_OK) {
        return ESP_OK;
      }
    }
  }
  return ESP_ERR_TIMEOUT;
}
