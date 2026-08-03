#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>
#include "address.h"
#include "socket.h"
#include "utils.h"

#define MDNS_GROUP "224.0.0.251"
#define MDNS_PORT 5353

typedef struct DnsHeader {
  uint16_t id;
  uint16_t flags;
  uint16_t qestions;
  uint16_t answer_rrs;
  uint16_t authority_rrs;
  uint16_t additional_rrs;
} DnsHeader;

typedef struct DnsAnswer {
  uint16_t type;
  uint16_t class;
  uint32_t ttl;
  uint16_t length;
  uint8_t data[0];
} DnsAnswer;

typedef struct DnsQuery {
  uint16_t type;
  uint16_t class;
} DnsQuery;

static int mdns_add_hostname(const char* hostname, uint8_t* buf, int size) {
  const char *label, *dot;
  int len, offset;

  offset = 0;
  label = hostname;
  while (*label) {
    dot = strchr(label, '.');
    if (!dot) {
      dot = label + strlen(label);
    }
    len = dot - label;
    buf[offset++] = len;
    memcpy(buf + offset, label, len);
    offset += len;
    label = *dot ? dot + 1 : dot;
  }
  buf[offset++] = 0x00;
  return offset;
}
static int mdns_skip_name(const uint8_t* buf, int size, int offset) {
  while (offset < size) {
    uint8_t length = buf[offset];

    if (length == 0) {
      return offset + 1;
    }
    if ((length & 0xc0) == 0xc0) {
      return offset + 2;
    }
    if ((length & 0xc0) != 0 || length > 63 || offset + 1 + length > size) {
      return -1;
    }
    offset += 1 + length;
  }
  return -1;
}

static int mdns_parse_answer(uint8_t* buf, int size, Address* addr, const char* hostname) {
  int offset;
  uint16_t questions;
  uint16_t answers;
  uint16_t authorities;
  uint16_t additionals;
  uint32_t records;
  DnsHeader* header;

  (void)hostname;
  if (size < (int)sizeof(DnsHeader)) {
    LOGE("response too short");
    return -1;
  }

  header = (DnsHeader*)buf;
  if ((ntohs(header->flags) & 0x8000) == 0) {
    LOGD("flag is not a DNS response");
    return -1;
  }

  questions = ntohs(header->qestions);
  answers = ntohs(header->answer_rrs);
  authorities = ntohs(header->authority_rrs);
  additionals = ntohs(header->additional_rrs);
  records = (uint32_t)answers + authorities + additionals;
  offset = sizeof(DnsHeader);

  for (uint16_t i = 0; i < questions; i++) {
    offset = mdns_skip_name(buf, size, offset);
    if (offset < 0 || offset + 4 > size) {
      return -1;
    }
    offset += 4;
  }

  for (uint32_t i = 0; i < records; i++) {
    uint16_t type;
    uint16_t data_length;
    uint16_t network_type;
    uint16_t network_length;

    offset = mdns_skip_name(buf, size, offset);
    if (offset < 0 || offset + 10 > size) {
      return -1;
    }

    memcpy(&network_type, buf + offset, sizeof(network_type));
    memcpy(&network_length, buf + offset + 8, sizeof(network_length));
    type = ntohs(network_type);
    data_length = ntohs(network_length);
    offset += 10;
    if (offset + data_length > size) {
      return -1;
    }

    if (type == 1 && data_length == 4) {
      memset(addr, 0, sizeof(*addr));
      addr_set_family(addr, AF_INET);
      memcpy(&addr->sin.sin_addr, buf + offset, 4);
      return 0;
    }
    offset += data_length;
  }

  return -1;
}

static int mdns_build_query(const char* hostname, uint8_t* buf, int size) {
  int total_size, offset;
  DnsHeader* dns_header;
  DnsQuery* dns_query;

  total_size = sizeof(DnsHeader) + strlen(hostname) + sizeof(DnsQuery) + 2;
  if (size < total_size) {
    printf("buf size is not enough");
    return -1;
  }

  memset(buf, 0, size);
  dns_header = (DnsHeader*)buf;
  dns_header->qestions = htons(1);
  offset = sizeof(DnsHeader);

  // Append hostname to query
  offset += mdns_add_hostname(hostname, buf + offset, size - offset);

  dns_query = (DnsQuery*)(buf + offset);
  dns_query->type = htons(1);
  dns_query->class = htons(1);
  return total_size;
}

int mdns_resolve_addr(const char* hostname, Address* addr) {
  Address mcast_addr = {0};
  UdpSocket udp_socket;
  uint8_t buf[256];
  char addr_string[ADDRSTRLEN];
  struct timeval tv = {1, 0};
  fd_set rfds;
  int maxfd, send_retry, recv_retry, size, ret;

  if (udp_socket_open(&udp_socket, AF_INET, MDNS_PORT) < 0) {
    LOGE("Failed to create socket");
    return -1;
  }

  addr_from_string(MDNS_GROUP, &mcast_addr);
  addr_set_port(&mcast_addr, MDNS_PORT);
  if (udp_socket_add_multicast_group(&udp_socket, &mcast_addr) < 0) {
    LOGE("Failed to add multicast group");
    return -1;
  }

  maxfd = udp_socket.fd;
  FD_ZERO(&rfds);

  for (send_retry = 3; send_retry > 0; send_retry--) {
    size = mdns_build_query(hostname, buf, sizeof(buf));
    udp_socket_sendto(&udp_socket, &mcast_addr, buf, size);
    for (recv_retry = 5; recv_retry > 0; recv_retry--) {
      FD_SET(udp_socket.fd, &rfds);
      ret = select(maxfd + 1, &rfds, NULL, NULL, &tv);

      if (ret < 0) {
        LOGE("select error");
        break;
      } else if (ret > 0 && FD_ISSET(udp_socket.fd, &rfds)) {
        ret = udp_socket_recvfrom(&udp_socket, NULL, buf, sizeof(buf));
        if (!mdns_parse_answer(buf, ret, addr, hostname)) {
          addr_to_string(addr, addr_string, sizeof(addr_string));
          addr_set_family(addr, AF_INET);
          LOGI("Resolved %s -> %s", hostname, addr_string);
          udp_socket_close(&udp_socket);
          return 1;
        } else {
          LOGD("timeout");
        }
      }
    }
  }

  LOGI("Failed to resolve hostname");
  udp_socket_close(&udp_socket);
  return 0;
}
