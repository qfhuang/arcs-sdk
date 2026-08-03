#ifndef DISABLE_PEER_SIGNALING
#include <assert.h>
#include <errno.h>
#include <cJSON.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "mbedtls/x509_crt.h"
#include <core_mqtt.h>
#include <http_parser.h>
#include <core_http_client.h>

#include "base64.h"
#include "config.h"
#include "peer_signaling.h"
#include "ports.h"
#include "ssl_transport.h"
#include "utils.h"

#define KEEP_ALIVE_TIMEOUT_SECONDS 60
/* Public brokers routinely take 700 ms or more to answer a CONNECT over TLS,
 * so a 1 s budget makes the very first handshake fail more often than not. */
#define CONNACK_RECV_TIMEOUT_MS 5000

#define PATH_MAX_LEN 128
#define HOST_MAX_LEN 64
#define URL_MAX_LEN (PATH_MAX_LEN + HOST_MAX_LEN + 8)
#define TOPIC_MAX_LEN URL_MAX_LEN
#define TOKEN_MAX_LEN 256

#define RPC_VERSION "2.0"
#define RPC_METHOD_STATE "state"
#define RPC_METHOD_OFFER "offer"
#define RPC_METHOD_ANSWER "answer"
#define RPC_METHOD_CLOSE "close"

#define RPC_ERROR_PARSE_ERROR "{\"code\":-32700,\"message\":\"Parse error\"}"
#define RPC_ERROR_INVALID_REQUEST "{\"code\":-32600,\"message\":\"Invalid Request\"}"
#define RPC_ERROR_METHOD_NOT_FOUND "{\"code\":-32601,\"message\":\"Method not found\"}"
#define RPC_ERROR_INVALID_PARAMS "{\"code\":-32602,\"message\":\"Invalid params\"}"
#define RPC_ERROR_INTERNAL_ERROR "{\"code\":-32603,\"message\":\"Internal error\"}"

/* coreHTTP and coreMQTT expose different TransportInterface_t layouts.
 * Keep the HTTP layout local and pass it only to the coreHTTP ABI. */
typedef struct PeerHttpTransportInterface {
  TransportRecv_t recv;
  TransportSend_t send;
  NetworkContext_t* pNetworkContext;
  http_parser httpParser;
} PeerHttpTransportInterface;

_Static_assert(offsetof(TransportInterface_t, writev) == (2 * sizeof(void*)),
               "coreMQTT transport interface layout mismatch");
_Static_assert(offsetof(TransportInterface_t, pNetworkContext) == (3 * sizeof(void*)),
               "coreMQTT network context offset mismatch");
_Static_assert(offsetof(PeerHttpTransportInterface, pNetworkContext) == (2 * sizeof(void*)),
               "coreHTTP network context offset mismatch");

typedef struct PeerSignaling {
  MQTTContext_t mqtt_ctx;
  MQTTFixedBuffer_t mqtt_fixed_buf;

  TransportInterface_t transport;
  NetworkContext_t net_ctx;

  uint8_t mqtt_buf[CONFIG_MQTT_BUFFER_SIZE];
  uint8_t http_buf[CONFIG_HTTP_BUFFER_SIZE];

  char subtopic[TOPIC_MAX_LEN];
  char pubtopic[TOPIC_MAX_LEN];

  uint16_t packet_id;
  int id;

  int proto;  // 0: MQTT, 1: HTTP
  int port;
  char host[HOST_MAX_LEN];
  char path[PATH_MAX_LEN];
  char token[TOKEN_MAX_LEN];
  char client_id[32];

  PeerConnection* pc;
  char* cacert;
  char* pending_result;
  int pending_offer_id;
  int awaiting_answer;
  int connected;
  int mqtt_connected;

} PeerSignaling;

static PeerSignaling g_ps = {0};

int peer_signaling_set_ca_cert(const char* cacert) {
  mbedtls_x509_crt cert;
  char* cert_copy;
  size_t cert_len;
  int ret;

  if (cacert == NULL || cacert[0] == '\0' || g_ps.connected) {
    LOGE("CA certificate must be set before connecting");
    return -1;
  }

  mbedtls_x509_crt_init(&cert);
  ret = mbedtls_x509_crt_parse(&cert, (const unsigned char*)cacert, strlen(cacert) + 1);
  mbedtls_x509_crt_free(&cert);
  if (ret != 0) {
    LOGE("Invalid CA certificate: -0x%x", (unsigned int)-ret);
    return -1;
  }

  cert_len = strlen(cacert);
  cert_copy = malloc(cert_len + 1);
  if (cert_copy == NULL) {
    LOGE("Failed to allocate CA certificate");
    return -1;
  }
  memcpy(cert_copy, cacert, cert_len + 1);

  free(g_ps.cacert);
  g_ps.cacert = cert_copy;
  return 0;
}

static int peer_signaling_resolve_token(const char* token, char* username, char* password) {
  char plaintext[TOKEN_MAX_LEN] = {0};
  char* colon;

  if (token == NULL || strlen(token) == 0) {
    LOGW("Invalid token");
    return -1;
  }
  base64_decode(token, strlen(token), (unsigned char*)plaintext, sizeof(plaintext));
  colon = strchr(plaintext, ':');
  if (colon == NULL) {
    LOGW("Invalid signaling token");
    return -1;
  }

  if ((size_t)(colon - plaintext) >= TOKEN_MAX_LEN || strlen(colon + 1) >= TOKEN_MAX_LEN) {
    LOGW("Token is too long");
    return -1;
  }
  snprintf(username, TOKEN_MAX_LEN, "%.*s", (int)(colon - plaintext), plaintext);
  snprintf(password, TOKEN_MAX_LEN, "%s", colon + 1);
  return 0;
}

static int peer_signaling_resolve_url(const char* url, char* host, int* port, char* path) {
  const char *port_start, *path_start, *authority_end;
  char* port_end;
  size_t host_len, path_len;
  unsigned long parsed_port;
  int proto = 0;

  if (url == NULL || host == NULL || port == NULL || path == NULL || strlen(url) == 0) {
    LOGW("Invalid URL");
    return -1;
  }

  if (strncmp(url, "mqtts://", 8) == 0) {
    *port = 8883;
    url += 8;
  } else if (strncmp(url, "https://", 8) == 0) {
    *port = 443;
    url += 8;
    proto = 1;
  } else if (strncmp(url, "mqtt://", 7) == 0) {
    *port = 1883;
    url += 7;
  } else if (strncmp(url, "http://", 7) == 0) {
    *port = 80;
    url += 7;
    proto = 1;
  } else {
    LOGW("Invalid URL: %s", url);
    return -1;
  }

  memset(host, 0, HOST_MAX_LEN);
  memset(path, 0, PATH_MAX_LEN);
  path_start = strchr(url, '/');
  authority_end = path_start != NULL ? path_start : url + strlen(url);
  port_start = memchr(url, ':', (size_t)(authority_end - url));
  host_len = port_start != NULL ? (size_t)(port_start - url) : (size_t)(authority_end - url);

  if (host_len == 0 || host_len >= HOST_MAX_LEN) {
    LOGW("Invalid signaling host");
    return -1;
  }
  memcpy(host, url, host_len);

  if (port_start != NULL) {
    errno = 0;
    parsed_port = strtoul(port_start + 1, &port_end, 10);
    if (errno != 0 || port_end != authority_end || parsed_port == 0 || parsed_port > 65535) {
      LOGW("Invalid signaling port");
      return -1;
    }
    *port = (int)parsed_port;
  }

  if (path_start != NULL) {
    path_len = strlen(path_start);
    if (path_len >= PATH_MAX_LEN) {
      LOGW("Signaling path is too long");
      return -1;
    }
    memcpy(path, path_start, path_len);
  }

  LOGI("Host: %s, Port: %d, Path: %s", host, *port, path);
  return proto;
}

static int peer_signaling_mqtt_publish(MQTTContext_t* mqtt_ctx, const char* message) {
  MQTTStatus_t status;
  MQTTPublishInfo_t pub_info;

  memset(&pub_info, 0, sizeof(pub_info));

  pub_info.qos = MQTTQoS0;
  pub_info.retain = false;
  pub_info.pTopicName = g_ps.pubtopic;
  pub_info.topicNameLength = strlen(g_ps.pubtopic);
  pub_info.pPayload = message;
  pub_info.payloadLength = strlen(message);

  status = MQTT_Publish(mqtt_ctx, &pub_info, MQTT_GetPacketId(mqtt_ctx));
  if (status != MQTTSuccess) {
    LOGE("MQTT_Publish failed: Status=%s.", MQTT_Status_strerror(status));
    return -1;
  }

  LOGD("MQTT_Publish succeeded.");
  return 0;
}

static void peer_signaling_on_pub_event(const char* msg, size_t size) {
  cJSON *req, *res, *item, *result, *error;
  int id = -1;
  char* payload = NULL;
  PeerConnectionState state;

  req = res = item = result = error = NULL;
  if (g_ps.pc == NULL || msg == NULL || size == 0) {
    return;
  }
  state = peer_connection_get_state(g_ps.pc);
  do {
    req = cJSON_ParseWithLength(msg, size);
    if (!req) {
      error = cJSON_CreateRaw(RPC_ERROR_PARSE_ERROR);
      LOGW("Parse json failed");
      break;
    }

    item = cJSON_GetObjectItem(req, "id");
    if (!item || !cJSON_IsNumber(item)) {
      error = cJSON_CreateRaw(RPC_ERROR_INVALID_REQUEST);
      LOGW("Cannot find id");
      break;
    }

    id = item->valueint;

    item = cJSON_GetObjectItem(req, "method");
    if (!item || !cJSON_IsString(item)) {
      error = cJSON_CreateRaw(RPC_ERROR_INVALID_REQUEST);
      LOGW("Cannot find method");
      break;
    }

    if (strcmp(item->valuestring, RPC_METHOD_OFFER) == 0) {
      switch (state) {
        case PEER_CONNECTION_NEW:
        case PEER_CONNECTION_DISCONNECTED:
        case PEER_CONNECTION_FAILED:
        case PEER_CONNECTION_CLOSED: {
          /* Defer ICE gathering and the response publish until after
           * MQTT_ProcessLoop returns; coreMQTT callbacks must not re-enter
           * MQTT_Publish on the same context. */
          if (g_ps.pending_offer_id > 0 || g_ps.awaiting_answer) {
            LOGW("Ignoring offer while negotiation is pending");
            error = cJSON_CreateRaw(RPC_ERROR_INTERNAL_ERROR);
          } else {
            g_ps.pending_offer_id = id;
          }
        } break;
        default: {
          error = cJSON_CreateRaw(RPC_ERROR_INTERNAL_ERROR);
        } break;
      }
    } else if (strcmp(item->valuestring, RPC_METHOD_ANSWER) == 0) {
      item = cJSON_GetObjectItem(req, "params");
      if (!item || !cJSON_IsString(item)) {
        error = cJSON_CreateRaw(RPC_ERROR_INVALID_PARAMS);
        LOGW("Cannot find params");
        break;
      }

      /* Multiple clients can share an MQTT room. Only the first answer to the
       * current offer may advance ICE and reset the DTLS session. */
      if (!g_ps.awaiting_answer) {
        LOGW("Ignoring unexpected answer in state %s",
             peer_connection_state_to_string(state));
        break;
      }
      g_ps.awaiting_answer = 0;
      peer_connection_set_remote_description(g_ps.pc, item->valuestring, SDP_TYPE_ANSWER);

    } else if (strcmp(item->valuestring, RPC_METHOD_STATE) == 0) {
      result = cJSON_CreateString(peer_connection_state_to_string(state));

    } else if (strcmp(item->valuestring, RPC_METHOD_CLOSE) == 0) {
      g_ps.pending_offer_id = 0;
      g_ps.awaiting_answer = 0;
      peer_connection_close(g_ps.pc);
      result = cJSON_CreateString("");

    } else {
      error = cJSON_CreateRaw(RPC_ERROR_METHOD_NOT_FOUND);
      LOGW("Unsupport method");
    }

  } while (0);

  if (result || error) {
    res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "jsonrpc", RPC_VERSION);
    cJSON_AddNumberToObject(res, "id", id);

    if (result) {
      cJSON_AddItemToObject(res, "result", result);
    } else if (error) {
      cJSON_AddItemToObject(res, "error", error);
    }

    payload = cJSON_PrintUnformatted(res);

    if (payload) {
      free(g_ps.pending_result);
      g_ps.pending_result = payload;
    }
    cJSON_Delete(res);
  }

  if (req) {
    cJSON_Delete(req);
  }
}

HTTPResponse_t peer_signaling_http_request(const PeerHttpTransportInterface* transport_interface,
                                           const char* method,
                                           size_t method_len,
                                           const char* host,
                                           size_t host_len,
                                           const char* path,
                                           size_t path_len,
                                           const char* auth,
                                           size_t auth_len,
                                           const char* body,
                                           size_t body_len) {
  HTTPStatus_t status = HTTPSuccess;
  HTTPRequestInfo_t request_info = {0};
  HTTPResponse_t response = {0};
  HTTPRequestHeaders_t request_headers = {0};

  request_info.pMethod = method;
  request_info.methodLen = method_len;
  request_info.pHost = host;
  request_info.hostLen = host_len;
  request_info.pPath = path;
  request_info.pathLen = path_len;
  request_info.reqFlags = HTTP_REQUEST_KEEP_ALIVE_FLAG;

  request_headers.pBuffer = g_ps.http_buf;
  request_headers.bufferLen = sizeof(g_ps.http_buf);

  status = HTTPClient_InitializeRequestHeaders(&request_headers, &request_info);

  if (status == HTTPSuccess) {
    HTTPClient_AddHeader(&request_headers,
                         "Content-Type", strlen("Content-Type"), "application/sdp", strlen("application/sdp"));

    if (auth_len > 0) {
      HTTPClient_AddHeader(&request_headers,
                           "Authorization", strlen("Authorization"), auth, auth_len);
    }

    response.pBuffer = g_ps.http_buf;
    response.bufferLen = sizeof(g_ps.http_buf);

    status = HTTPClient_Send((const TransportInterface_t*)transport_interface,
                             &request_headers, (uint8_t*)body, body ? body_len : 0, &response, 0);

  } else {
    LOGE("Failed to initialize HTTP request headers: Error=%s.", HTTPClient_strerror(status));
  }

  return response;
}

static int peer_signaling_http_post(const char* hostname, const char* path, int port, const char* auth, const char* body) {
  int ret = 0;
  PeerHttpTransportInterface trans_if = {0};
  NetworkContext_t net_ctx;
  HTTPResponse_t res;

  trans_if.recv = ssl_transport_recv;
  trans_if.send = ssl_transport_send;
  trans_if.pNetworkContext = &net_ctx;

  if (hostname == NULL || path == NULL || body == NULL || port <= 0 || g_ps.cacert == NULL) {
    LOGE("Invalid HTTPS signaling request");
    return -1;
  }

  ret = ssl_transport_connect(&net_ctx, hostname, port, g_ps.cacert);

  if (ret < 0) {
    LOGE("Failed to connect to %s:%d", hostname, port);
    return ret;
  }

  res = peer_signaling_http_request(&trans_if, "POST", 4, hostname, strlen(hostname), path,
                                    strlen(path), auth, strlen(auth), body, strlen(body));

  ssl_transport_disconnect(&net_ctx);

  if (res.pHeaders == NULL) {
    LOGE("Response headers are NULL");
    return -1;
  }

  if (res.pBody == NULL) {
    LOGE("Response body is NULL");
    return -1;
  }

  LOGI(
      "Received HTTP response from %s%s\n"
      "Response Headers: %s\nResponse Status: %u\nResponse Body: %s\n",
      hostname, path, res.pHeaders, res.statusCode, res.pBody);

  if (res.statusCode != 201) {
    LOGE("HTTPS signaling request failed: status=%u", res.statusCode);
    return -1;
  }

  peer_connection_set_remote_description(g_ps.pc, (const char*)res.pBody, SDP_TYPE_ANSWER);
  return 0;
}

static void peer_signaling_mqtt_event_cb(MQTTContext_t* mqtt_ctx,
                                         MQTTPacketInfo_t* packet_info,
                                         MQTTDeserializedInfo_t* deserialized_info) {
  MQTTStatus_t status = MQTTSuccess;
  switch (packet_info->type) {
    case MQTT_PACKET_TYPE_PUBLISH:
      LOGD("MQTT received message: %.*s",
           deserialized_info->pPublishInfo->payloadLength,
           (char*)deserialized_info->pPublishInfo->pPayload);
      peer_signaling_on_pub_event(deserialized_info->pPublishInfo->pPayload,
                                  deserialized_info->pPublishInfo->payloadLength);
      break;
    case MQTT_PACKET_TYPE_SUBACK: {
      size_t ncodes = 0;
      int i = 0;
      uint8_t* codes = NULL;
      status = MQTT_GetSubAckStatusCodes(packet_info, &codes, &ncodes);

      assert(status == MQTTSuccess);

      assert(ncodes == 1);

      for (i = 0; i < ncodes; i++) {
        if (codes[0] == MQTTSubAckFailure) {
          LOGE("MQTT Subscription failed. Please check authorization");
          break;
        }
      }

      if (i == ncodes) {
        LOGI("MQTT Subscribe succeeded.");
      }
    } break;
    case MQTT_PACKET_TYPE_UNSUBACK:
      LOGI("MQTT Unsubscribe succeeded.");
      break;
    default:
      break;
  }
}

static int peer_signaling_mqtt_connect(const char* hostname, int port) {
  MQTTStatus_t status;
  MQTTConnectInfo_t conn_info;
  bool session_present;
  char username[TOKEN_MAX_LEN] = {0};
  char password[TOKEN_MAX_LEN] = {0};

  if (g_ps.cacert == NULL) {
    LOGE("No CA certificate configured for MQTT signaling");
    return -1;
  }

  if (ssl_transport_connect(&g_ps.net_ctx, hostname, port, g_ps.cacert) < 0) {
    LOGE("ssl transport connect failed");
    return -1;
  }

  memset(&g_ps.transport, 0, sizeof(g_ps.transport));
  g_ps.transport.recv = ssl_transport_recv;
  g_ps.transport.send = ssl_transport_send;
  g_ps.transport.pNetworkContext = &g_ps.net_ctx;
  g_ps.mqtt_fixed_buf.pBuffer = g_ps.mqtt_buf;
  g_ps.mqtt_fixed_buf.size = sizeof(g_ps.mqtt_buf);
  status = MQTT_Init(&g_ps.mqtt_ctx, &g_ps.transport,
                     ports_get_epoch_time, peer_signaling_mqtt_event_cb, &g_ps.mqtt_fixed_buf);
  if (status != MQTTSuccess) {
    LOGE("MQTT_Init failed: Status=%s.", MQTT_Status_strerror(status));
    ssl_transport_disconnect(&g_ps.net_ctx);
    return -1;
  }

  memset(&conn_info, 0, sizeof(conn_info));

  /* A persistent session with the fixed client id makes the broker queue
   * signaling requests across reboots, so a fresh boot first receives stale
   * offers from peers that no longer exist. Signaling is soft realtime;
   * always start clean. */
  conn_info.cleanSession = true;

  if (strlen(g_ps.token) > 0) {
    if (peer_signaling_resolve_token(g_ps.token, username, password) < 0) {
      ssl_transport_disconnect(&g_ps.net_ctx);
      return -1;
    }
    conn_info.pUserName = username;
    conn_info.userNameLength = strlen(username);
    conn_info.pPassword = password;
    conn_info.passwordLength = strlen(password);
  }

  if (strlen(g_ps.client_id) > 0) {
    conn_info.pClientIdentifier = g_ps.client_id;
    conn_info.clientIdentifierLength = strlen(g_ps.client_id);
  }

  conn_info.keepAliveSeconds = KEEP_ALIVE_TIMEOUT_SECONDS;

  status = MQTT_Connect(&g_ps.mqtt_ctx,
                        &conn_info, NULL, CONNACK_RECV_TIMEOUT_MS, &session_present);

  if (status != MQTTSuccess) {
    LOGE("MQTT_Connect failed: Status=%s.", MQTT_Status_strerror(status));
    ssl_transport_disconnect(&g_ps.net_ctx);
    return -1;
  }

  LOGI("MQTT_Connect succeeded.");
  g_ps.mqtt_connected = 1;
  return 0;
}

static int peer_signaling_mqtt_subscribe(int subscribed) {
  MQTTStatus_t status = MQTTSuccess;
  MQTTSubscribeInfo_t sub_info;

  uint16_t packet_id = MQTT_GetPacketId(&g_ps.mqtt_ctx);

  memset(&sub_info, 0, sizeof(sub_info));
  sub_info.qos = MQTTQoS0;
  sub_info.pTopicFilter = g_ps.subtopic;
  sub_info.topicFilterLength = strlen(g_ps.subtopic);

  if (subscribed) {
    LOGI("Subscribing topic %s", g_ps.subtopic);
    status = MQTT_Subscribe(&g_ps.mqtt_ctx, &sub_info, 1, packet_id);
  } else {
    status = MQTT_Unsubscribe(&g_ps.mqtt_ctx, &sub_info, 1, packet_id);
  }
  if (status != MQTTSuccess) {
    LOGE("MQTT_Subscribe failed: Status=%s.", MQTT_Status_strerror(status));
    return -1;
  }

  status = MQTT_ProcessLoop(&g_ps.mqtt_ctx);

  if (status != MQTTSuccess && status != MQTTNoDataAvailable &&
      status != MQTTNeedMoreBytes) {
    LOGE("MQTT_ProcessLoop failed: Status=%s.", MQTT_Status_strerror(status));
    return -1;
  }

  return 0;
}

static void peer_signaling_onicecandidate(char* description, void* userdata) {
  cJSON* res;
  char* payload;
  (void)userdata;

  if (!g_ps.connected || description == NULL) {
    return;
  }

  if (g_ps.id > 0) {
    res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "jsonrpc", RPC_VERSION);
    cJSON_AddNumberToObject(res, "id", g_ps.id);
    cJSON_AddStringToObject(res, "result", description);
    payload = cJSON_PrintUnformatted(res);
    if (payload) {
      free(g_ps.pending_result);
      g_ps.pending_result = payload;
    }
    cJSON_Delete(res);
    g_ps.id = 0;
  } else {
    if (strlen(g_ps.token) > 0) {
      char cred[TOKEN_MAX_LEN + 10];
      memset(cred, 0, sizeof(cred));
      snprintf(cred, sizeof(cred), "Bearer %s", g_ps.token);
      peer_signaling_http_post(g_ps.host, g_ps.path, g_ps.port, cred, description);
    } else {
      peer_signaling_http_post(g_ps.host, g_ps.path, g_ps.port, "", description);
    }
  }
}

int peer_signaling_connect(const char* url, const char* token, PeerConnection* pc) {
  char* client_id;
  int proto;

  if (url == NULL || pc == NULL || g_ps.cacert == NULL) {
    LOGE("Signaling requires a URL, peer connection, and CA certificate");
    return -1;
  }

  if (g_ps.connected) {
    peer_signaling_disconnect();
  }

  proto = peer_signaling_resolve_url(url, g_ps.host, &g_ps.port, g_ps.path);
  if (proto < 0) {
    LOGE("Resolve URL failed");
    return -1;
  }
  g_ps.proto = proto;

  memset(g_ps.token, 0, sizeof(g_ps.token));
  if (token != NULL && token[0] != '\0') {
    if (strlen(token) >= sizeof(g_ps.token)) {
      LOGE("Signaling token is too long");
      return -1;
    }
    snprintf(g_ps.token, sizeof(g_ps.token), "%s", token);
  }

  g_ps.pc = pc;
  peer_connection_onicecandidate(g_ps.pc, peer_signaling_onicecandidate);

  switch (g_ps.proto) {
    case 0: {  // MQTT
      client_id = strrchr(g_ps.path, '/');
      if (client_id == NULL || client_id[1] == '\0') {
        LOGE("MQTT signaling URL must contain a client id");
        return -1;
      }
      snprintf(g_ps.client_id, sizeof(g_ps.client_id), "%s", client_id + 1);
      snprintf(g_ps.subtopic, sizeof(g_ps.subtopic), "%s/invoke", g_ps.path);
      snprintf(g_ps.pubtopic, sizeof(g_ps.pubtopic), "%s/result", g_ps.path);
      if (peer_signaling_mqtt_connect(g_ps.host, g_ps.port) < 0) {
        return -1;
      }
      g_ps.connected = 1;
      if (peer_signaling_mqtt_subscribe(1) < 0) {
        peer_signaling_disconnect();
        return -1;
      }
    } break;
    case 1: {  // HTTP
      g_ps.connected = 1;
      peer_connection_create_offer(g_ps.pc);
    } break;
    default:
      return -1;
  }

  return 0;
}

void peer_signaling_disconnect() {
  MQTTStatus_t status;

  if (g_ps.mqtt_connected) {
    if (peer_signaling_mqtt_subscribe(0) < 0) {
      LOGW("MQTT unsubscribe failed during disconnect");
    }
    status = MQTT_Disconnect(&g_ps.mqtt_ctx);
    if (status != MQTTSuccess) {
      LOGE("Failed to disconnect with broker: %s", MQTT_Status_strerror(status));
    }
    ssl_transport_disconnect(&g_ps.net_ctx);
    g_ps.mqtt_connected = 0;
  }

  free(g_ps.pending_result);
  g_ps.pending_result = NULL;
  g_ps.connected = 0;
  g_ps.pending_offer_id = 0;
  g_ps.awaiting_answer = 0;
  g_ps.pc = NULL;
  g_ps.proto = -1;
  LOGI("Disconnected");
}

int peer_signaling_loop() {
  MQTTStatus_t status;
  char *pending_result;

  if (!g_ps.mqtt_connected) {
    return 0;
  }

  pending_result = g_ps.pending_result;
  g_ps.pending_result = NULL;
  if (pending_result != NULL) {
    status = peer_signaling_mqtt_publish(&g_ps.mqtt_ctx, pending_result) == 0
                 ? MQTTSuccess
                 : MQTTSendFailed;
    free(pending_result);
    if (status != MQTTSuccess) {
      return -1;
    }
  }

  status = MQTT_ProcessLoop(&g_ps.mqtt_ctx);
  if (status != MQTTSuccess && status != MQTTNoDataAvailable &&
      status != MQTTNeedMoreBytes) {
    LOGE("MQTT_ProcessLoop failed: Status=%s.", MQTT_Status_strerror(status));
    return -1;
  }

  if (g_ps.pending_offer_id > 0 && g_ps.connected && g_ps.pc != NULL) {
    g_ps.id = g_ps.pending_offer_id;
    g_ps.pending_offer_id = 0;
    if (peer_connection_create_offer(g_ps.pc) == NULL) {
      g_ps.id = 0;
      g_ps.awaiting_answer = 0;
      LOGE("Failed to create WebRTC offer");
      return -1;
    }
    g_ps.awaiting_answer = 1;
  }

  return 0;
}
#endif  // DISABLE_PEER_SIGNALING
