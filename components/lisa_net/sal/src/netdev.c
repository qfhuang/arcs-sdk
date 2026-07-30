/**
 * @file netdev.c
 * @brief Network Device Abstraction Layer Implementation
 * @details Multi-network interface management for FreeRTOS
 *
 * Adapted from RT-Thread netdev component for FreeRTOS environment
 */

#include "netdev.h"
#include "netdev_lwip.h"
#include "netdev_at.h"
#include <string.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

/* Logging macros (can be adapted to your logging system) */
#define NETDEV_LOG_E(fmt, ...) printf("[NETDEV_E] " fmt "\n", ##__VA_ARGS__)
#define NETDEV_LOG_W(fmt, ...) printf("[NETDEV_W] " fmt "\n", ##__VA_ARGS__)
#define NETDEV_LOG_I(fmt, ...) printf("[NETDEV_I] " fmt "\n", ##__VA_ARGS__)
#define NETDEV_LOG_D(fmt, ...) printf("[NETDEV_D] " fmt "\n", ##__VA_ARGS__)

/* Global variables */
struct netdev *netdev_list = NULL;
struct netdev *netdev_default = NULL;
static SemaphoreHandle_t netdev_lock = NULL;
static QueueHandle_t netdev_manager_queue = NULL;
static bool netdev_initialized = false;
static int next_ifindex = 1;  /* Interface index counter */
static netdev_default_callback_fn netdev_default_callback = NULL;

#ifndef CONFIG_NETDEV_FAILBACK_DELAY_MS
#define CONFIG_NETDEV_FAILBACK_DELAY_MS 10000
#endif

#ifndef CONFIG_NETDEV_MANAGER_TASK_STACK
#define CONFIG_NETDEV_MANAGER_TASK_STACK 3072
#endif

#define NETDEV_MANAGER_POLL_MS  500
#define NETDEV_MANAGER_EVENT     1U

/* Helper functions for IP address comparison */
static inline bool ip_addr_cmp(const netdev_ip_addr_t *addr1, const netdev_ip_addr_t *addr2)
{
    return (addr1->addr == addr2->addr);
}

static inline bool ip_addr_isany(const netdev_ip_addr_t *ipaddr)
{
    return (ipaddr->addr == 0);
}

static inline void ip_addr_set_zero(netdev_ip_addr_t *ipaddr)
{
    ipaddr->addr = 0;
}

static inline void ip_addr_copy(netdev_ip_addr_t *dest, const netdev_ip_addr_t *src)
{
    dest->addr = src->addr;
}

/* Lock/unlock functions */
static inline void netdev_core_lock(void)
{
    if (netdev_lock) {
        xSemaphoreTake(netdev_lock, portMAX_DELAY);
    }
}

static inline void netdev_core_unlock(void)
{
    if (netdev_lock) {
        xSemaphoreGive(netdev_lock);
    }
}

static void netdev_request_evaluation(void)
{
    uint8_t event = NETDEV_MANAGER_EVENT;

    if (netdev_manager_queue != NULL) {
        (void)xQueueOverwrite(netdev_manager_queue, &event);
    }
}

static struct netdev *netdev_find_best_available_locked(void)
{
    struct netdev *netdev;

    for (netdev = netdev_list; netdev != NULL; netdev = netdev->next) {
        if (netdev_is_available(netdev)) {
            return netdev;
        }
    }

    return NULL;
}

static int netdev_apply_default(struct netdev *target)
{
    struct netdev *old_netdev;
    struct netdev *backend_netdev;
    netdev_default_callback_fn callback;

    netdev_core_lock();
    old_netdev = netdev_default;
    if (target == old_netdev) {
        netdev_core_unlock();
        return 0;
    }
    if (target != NULL && !netdev_is_available(target)) {
        netdev_core_unlock();
        return -1;
    }
    netdev_core_unlock();

    backend_netdev = target != NULL ? target : old_netdev;
    if (backend_netdev != NULL && backend_netdev->ops != NULL &&
        backend_netdev->ops->set_default != NULL &&
        backend_netdev->ops->set_default(target) != 0) {
        NETDEV_LOG_E("Failed to activate network device '%s'",
                     target != NULL ? target->name : "none");
        return -1;
    }

    netdev_core_lock();
    old_netdev = netdev_default;
    netdev_default = target;
    callback = netdev_default_callback;
    netdev_core_unlock();

    NETDEV_LOG_I("Default network device-----: %s -> %s",
                 old_netdev != NULL ? old_netdev->name : "none",
                 target != NULL ? target->name : "none");
    if (callback != NULL) {
        callback(old_netdev, target);
    }

    return 0;
}

static void netdev_evaluate_default(bool refresh_active)
{
    struct netdev *active;
    struct netdev *best;
    struct netdev *target;
    TickType_t now = xTaskGetTickCount();
    TickType_t failback_delay = pdMS_TO_TICKS(CONFIG_NETDEV_FAILBACK_DELAY_MS);

    netdev_core_lock();
    active = netdev_default;
    best = netdev_find_best_available_locked();
    target = active;

    if (active == NULL || !netdev_is_available(active)) {
        target = best;
    } else if (best != NULL && best != active && best->priority > active->priority &&
               (failback_delay == 0 ||
                (TickType_t)(now - (TickType_t)best->ready_since_ticks) >= failback_delay)) {
        target = best;
    }
    netdev_core_unlock();

    if (target != active) {
        (void)netdev_apply_default(target);
    } else if (refresh_active && active != NULL && netdev_is_available(active) &&
               active->ops != NULL && active->ops->set_default != NULL) {
        /* A non-active lwIP DHCP client may have changed the global route/DNS. */
        (void)active->ops->set_default(active);
    }
}

static void netdev_manager_task(void *arg)
{
    uint8_t event;

    (void)arg;
    for (;;) {
        BaseType_t received;

        received = xQueueReceive(netdev_manager_queue, &event, pdMS_TO_TICKS(NETDEV_MANAGER_POLL_MS));
        netdev_evaluate_default(received == pdPASS);
    }
}

/**
 * @brief Initialize netdev subsystem
 */
int netdev_init(void)
{
    if (netdev_initialized) {
        NETDEV_LOG_D("Network device subsystem already initialized");
        return 0;
    }

    /* Create mutex for thread-safe operations */
    netdev_lock = xSemaphoreCreateMutex();
    if (netdev_lock == NULL) {
        NETDEV_LOG_E("Failed to create netdev mutex");
        return -1;
    }

    netdev_manager_queue = xQueueCreate(1, sizeof(uint8_t));
    if (netdev_manager_queue == NULL) {
        NETDEV_LOG_E("Failed to create netdev manager queue");
        vSemaphoreDelete(netdev_lock);
        netdev_lock = NULL;
        return -1;
    }

    if (xTaskCreate(netdev_manager_task, "netdev_mgr", CONFIG_NETDEV_MANAGER_TASK_STACK,
                    NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        NETDEV_LOG_E("Failed to create netdev manager task");
        vQueueDelete(netdev_manager_queue);
        netdev_manager_queue = NULL;
        vSemaphoreDelete(netdev_lock);
        netdev_lock = NULL;
        return -1;
    }

    netdev_initialized = true;
    NETDEV_LOG_I("Network device subsystem initialized successfully");
    return 0;
}

/**
 * @brief Register network interface device
 */
int netdev_register(struct netdev *netdev, const char *name, uint8_t priority, void *user_data)
{
    char normalized_name[NETDEV_NAME_MAX];
    uint16_t flags_mask;
    uint8_t index;
    struct netdev *curr, *prev;

    if (!netdev || !name) {
        NETDEV_LOG_E("Invalid parameters for netdev_register");
        return -1;
    }

    if (strlen(name) >= NETDEV_NAME_MAX) {
        NETDEV_LOG_W("Network device name too long: %s", name);
    }
    strncpy(normalized_name, name, NETDEV_NAME_MAX - 1);
    normalized_name[NETDEV_NAME_MAX - 1] = '\0';

    netdev_core_lock();
    for (curr = netdev_list; curr != NULL; curr = curr->next) {
        if (curr == netdev || strcmp(curr->name, normalized_name) == 0) {
            netdev_core_unlock();
            NETDEV_LOG_E("Network device '%s' is already registered", normalized_name);
            return -1;
        }
    }

    /* Preserve backend fields prepared by the adapter and reset runtime state. */
    flags_mask = NETDEV_FLAG_UP | NETDEV_FLAG_IP_READY | NETDEV_FLAG_LINK_UP |
                 NETDEV_FLAG_INTERNET_UP | NETDEV_FLAG_DHCP | NETDEV_FLAG_REGISTERED;
    netdev->flags &= ~flags_mask;
    ip_addr_set_zero(&netdev->ip_addr);
    ip_addr_set_zero(&netdev->netmask);
    ip_addr_set_zero(&netdev->gw);
    for (index = 0; index < NETDEV_DNS_SERVERS_NUM; index++) {
        ip_addr_set_zero(&netdev->dns_servers[index]);
    }
    netdev->status_callback = NULL;
    netdev->addr_callback = NULL;
    strncpy(netdev->name, normalized_name, NETDEV_NAME_MAX);

    /* Set priority (use default if 0) */
    netdev->priority = (priority == 0) ? NETDEV_PRIORITY_DEFAULT : priority;

    netdev->user_data = user_data;
    netdev->next = NULL;
    netdev->ready_since_ticks = 0;

    /* Assign interface index while holding the list lock. */
    netdev->ifindex = next_ifindex++;

    /* Insert into device list sorted by priority (higher priority value = higher priority) */
    if (netdev_list == NULL) {
        /* Empty list - insert as first */
        netdev_list = netdev;
    } else if (netdev->priority > netdev_list->priority) {
        /* New device has higher priority than head - insert at head */
        netdev->next = netdev_list;
        netdev_list = netdev;
    } else {
        /* Find insertion point to maintain sorted order */
        prev = netdev_list;
        curr = netdev_list->next;

        while (curr != NULL && curr->priority >= netdev->priority) {
            prev = curr;
            curr = curr->next;
        }

        /* Insert between prev and curr */
        netdev->next = curr;
        prev->next = netdev;
    }

    netdev->flags |= NETDEV_FLAG_REGISTERED;
    netdev_core_unlock();

    netdev_request_evaluation();

    NETDEV_LOG_I("Network device '%s' registered successfully with priority %d",
                 netdev->name, netdev->priority);
    return 0;
}

/**
 * @brief Unregister network interface device
 */
int netdev_unregister(struct netdev *netdev)
{
    struct netdev *curr, *prev;
    bool found = false;

    if (!netdev) {
        return -1;
    }

    if (netdev_list == NULL) {
        return -1;
    }

    netdev_core_lock();

    /* Find and remove from list */
    prev = NULL;
    for (curr = netdev_list; curr != NULL; prev = curr, curr = curr->next) {
        if (curr == netdev) {
            if (prev == NULL) {
                /* Remove head */
                netdev_list = curr->next;
            } else {
                prev->next = curr->next;
            }

            found = true;
            netdev->flags &= ~(NETDEV_FLAG_REGISTERED | NETDEV_FLAG_UP | NETDEV_FLAG_LINK_UP |
                               NETDEV_FLAG_IP_READY | NETDEV_FLAG_INTERNET_UP);
            netdev->ready_since_ticks = 0;
            netdev->next = NULL;
            break;
        }
    }

    netdev_core_unlock();

    if (!found) {
        return -1;
    }

    /* Complete failover before a backend releases or clears this object. */
    netdev_evaluate_default(true);

    NETDEV_LOG_I("Network device '%s' unregistered successfully", netdev->name);
    return 0;
}

/**
 * @brief Get first network device with specified flags
 */
struct netdev *netdev_get_first_by_flags(uint16_t flags)
{
    struct netdev *netdev;

    if (netdev_list == NULL) {
        return NULL;
    }

    netdev_core_lock();

    for (netdev = netdev_list; netdev != NULL; netdev = netdev->next) {
        if ((netdev->flags & flags) != 0) {
            netdev_core_unlock();
            return netdev;
        }
    }

    netdev_core_unlock();
    return NULL;
}

/**
 * @brief Get network device by IP address
 */
struct netdev *netdev_get_by_ipaddr(netdev_ip_addr_t *ip_addr)
{
    struct netdev *netdev;

    if (netdev_list == NULL || !ip_addr) {
        return NULL;
    }

    netdev_core_lock();

    for (netdev = netdev_list; netdev != NULL; netdev = netdev->next) {
        if (ip_addr_cmp(&netdev->ip_addr, ip_addr)) {
            netdev_core_unlock();
            return netdev;
        }
    }

    netdev_core_unlock();
    return NULL;
}

/**
 * @brief Get network device by name
 */
struct netdev *netdev_get_by_name(const char *name)
{
    struct netdev *netdev;
    size_t name_len;

    if (netdev_list == NULL || !name) {
        return NULL;
    }

    name_len = strlen(name);
    if (name_len >= NETDEV_NAME_MAX) {
        name_len = NETDEV_NAME_MAX - 1;
    }

    netdev_core_lock();

    for (netdev = netdev_list; netdev != NULL; netdev = netdev->next) {
        if (strlen(netdev->name) == name_len && strncmp(netdev->name, name, name_len) == 0) {
            netdev_core_unlock();
            return netdev;
        }
    }

    netdev_core_unlock();
    return NULL;
}

/**
 * @brief Set default network device
 */
void netdev_set_default(struct netdev *netdev)
{
    (void)netdev_apply_default(netdev);
}

struct netdev *netdev_get_default(void)
{
    struct netdev *netdev;

    netdev_core_lock();
    netdev = netdev_default;
    netdev_core_unlock();
    return netdev;
}

void netdev_set_default_callback(netdev_default_callback_fn callback)
{
    netdev_core_lock();
    netdev_default_callback = callback;
    netdev_core_unlock();
}

/**
 * @brief Enable network device
 */
int netdev_set_up(struct netdev *netdev)
{
    if (!netdev) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_up) {
        NETDEV_LOG_E("Network device '%s' does not support set_up operation", netdev->name);
        return -1;
    }

    /* Check if already up */
    if (netdev_is_up(netdev)) {
        return 0;
    }

    /* Execute driver set_up operation */
    return netdev->ops->set_up(netdev);
}

/**
 * @brief Disable network device
 */
int netdev_set_down(struct netdev *netdev)
{
    if (!netdev) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_down) {
        NETDEV_LOG_E("Network device '%s' does not support set_down operation", netdev->name);
        return -1;
    }

    /* Check if already down */
    if (!netdev_is_up(netdev)) {
        return 0;
    }

    /* Execute driver set_down operation */
    return netdev->ops->set_down(netdev);
}

/**
 * @brief Enable/disable DHCP
 */
int netdev_dhcp_enabled(struct netdev *netdev, bool is_enabled)
{
    if (!netdev) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_dhcp) {
        NETDEV_LOG_E("Network device '%s' does not support DHCP operations", netdev->name);
        return -1;
    }

    /* Check if already in requested state */
    if (netdev_is_dhcp_enabled(netdev) == is_enabled) {
        return 0;
    }

    /* Execute DHCP control operations */
    return netdev->ops->set_dhcp(netdev, is_enabled);
}

/**
 * @brief Set device IP address
 */
int netdev_set_ipaddr(struct netdev *netdev, const netdev_ip_addr_t *ipaddr)
{
    if (!netdev || !ipaddr) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_addr_info) {
        NETDEV_LOG_E("Network device '%s' does not support IP address setting", netdev->name);
        return -1;
    }

    if (netdev_is_dhcp_enabled(netdev)) {
        NETDEV_LOG_E("Network device '%s' DHCP is enabled, cannot set static IP", netdev->name);
        return -1;
    }

    /* Execute set IP address operation */
    return netdev->ops->set_addr_info(netdev, (netdev_ip_addr_t *)ipaddr, NULL, NULL);
}

/**
 * @brief Set device netmask
 */
int netdev_set_netmask(struct netdev *netdev, const netdev_ip_addr_t *netmask)
{
    if (!netdev || !netmask) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_addr_info) {
        NETDEV_LOG_E("Network device '%s' does not support netmask setting", netdev->name);
        return -1;
    }

    if (netdev_is_dhcp_enabled(netdev)) {
        NETDEV_LOG_E("Network device '%s' DHCP is enabled, cannot set static netmask", netdev->name);
        return -1;
    }

    /* Execute set netmask operation */
    return netdev->ops->set_addr_info(netdev, NULL, (netdev_ip_addr_t *)netmask, NULL);
}

/**
 * @brief Set device gateway
 */
int netdev_set_gw(struct netdev *netdev, const netdev_ip_addr_t *gw)
{
    if (!netdev || !gw) {
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_addr_info) {
        NETDEV_LOG_E("Network device '%s' does not support gateway setting", netdev->name);
        return -1;
    }

    if (netdev_is_dhcp_enabled(netdev)) {
        NETDEV_LOG_E("Network device '%s' DHCP is enabled, cannot set static gateway", netdev->name);
        return -1;
    }

    /* Execute set gateway operation */
    return netdev->ops->set_addr_info(netdev, NULL, NULL, (netdev_ip_addr_t *)gw);
}

/**
 * @brief Set DNS server
 */
int netdev_set_dns_server(struct netdev *netdev, uint8_t dns_num, const netdev_ip_addr_t *dns_server)
{
    if (!netdev || !dns_server) {
        return -1;
    }

    if (dns_num >= NETDEV_DNS_SERVERS_NUM) {
        NETDEV_LOG_E("DNS server number %d exceeds maximum %d", dns_num, NETDEV_DNS_SERVERS_NUM);
        return -1;
    }

    if (!netdev->ops || !netdev->ops->set_dns_server) {
        NETDEV_LOG_E("Network device '%s' does not support DNS server setting", netdev->name);
        return -1;
    }

    /* Execute set DNS server operation */
    return netdev->ops->set_dns_server(netdev, dns_num, (netdev_ip_addr_t *)dns_server);
}

/**
 * @brief Set status change callback
 */
void netdev_set_status_callback(struct netdev *netdev, netdev_callback_fn status_callback)
{
    if (netdev && status_callback) {
        netdev->status_callback = status_callback;
    }
}

/**
 * @brief Set address change callback
 */
void netdev_set_addr_callback(struct netdev *netdev, netdev_callback_fn addr_callback)
{
    if (netdev && addr_callback) {
        netdev->addr_callback = addr_callback;
    }
}

/* ===== Low-Level Functions (Driver Use Only) ===== */

/**
 * @brief Set IP address (driver use only)
 */
void netdev_low_level_set_ipaddr(struct netdev *netdev, const netdev_ip_addr_t *ipaddr)
{
    netdev_callback_fn callback = NULL;
    bool changed = false;

    if (!netdev || !ipaddr) {
        return;
    }

    netdev_core_lock();
    if (!ip_addr_cmp(&netdev->ip_addr, ipaddr)) {
        ip_addr_copy(&netdev->ip_addr, ipaddr);
        callback = netdev->addr_callback;
        changed = true;
    }
    netdev_core_unlock();

    if (changed) {
        if (callback != NULL) {
            callback(netdev, NETDEV_CB_ADDR_IP);
        }
        netdev_request_evaluation();
    }
}

/**
 * @brief Set netmask (driver use only)
 */
void netdev_low_level_set_netmask(struct netdev *netdev, const netdev_ip_addr_t *netmask)
{
    netdev_callback_fn callback = NULL;
    bool changed = false;

    if (!netdev || !netmask) {
        return;
    }

    netdev_core_lock();
    if (!ip_addr_cmp(&netdev->netmask, netmask)) {
        ip_addr_copy(&netdev->netmask, netmask);
        callback = netdev->addr_callback;
        changed = true;
    }
    netdev_core_unlock();

    if (changed) {
        if (callback != NULL) {
            callback(netdev, NETDEV_CB_ADDR_NETMASK);
        }
        netdev_request_evaluation();
    }
}

/**
 * @brief Set gateway (driver use only)
 */
void netdev_low_level_set_gw(struct netdev *netdev, const netdev_ip_addr_t *gw)
{
    netdev_callback_fn callback = NULL;
    bool changed = false;

    if (!netdev || !gw) {
        return;
    }

    netdev_core_lock();
    if (!ip_addr_cmp(&netdev->gw, gw)) {
        ip_addr_copy(&netdev->gw, gw);
        callback = netdev->addr_callback;
        changed = true;
    }
    netdev_core_unlock();

    if (changed) {
        if (callback != NULL) {
            callback(netdev, NETDEV_CB_ADDR_GATEWAY);
        }
        netdev_request_evaluation();
    }
}

/**
 * @brief Set DNS server (driver use only)
 */
void netdev_low_level_set_dns_server(struct netdev *netdev, uint8_t dns_num, const netdev_ip_addr_t *dns_server)
{
    netdev_callback_fn callback = NULL;
    bool changed = false;

    if (!netdev || !dns_server || dns_num >= NETDEV_DNS_SERVERS_NUM) {
        return;
    }

    netdev_core_lock();
    if (!ip_addr_cmp(&netdev->dns_servers[dns_num], dns_server)) {
        ip_addr_copy(&netdev->dns_servers[dns_num], dns_server);
        callback = netdev->addr_callback;
        changed = true;
    }
    netdev_core_unlock();

    if (changed) {
        if (callback != NULL) {
            callback(netdev, NETDEV_CB_ADDR_DNS_SERVER);
        }
        netdev_request_evaluation();
    }
}

/**
 * @brief Atomically update device state used by the selection policy
 */
void netdev_low_level_update_status(struct netdev *netdev, bool is_up, bool link_up,
                                    bool ip_ready, bool internet_up)
{
    bool old_up;
    bool old_link_up;
    bool old_internet_up;
    bool was_available;
    bool available;
    netdev_callback_fn callback;

    if (!netdev) {
        return;
    }

    netdev_core_lock();
    old_up = netdev_is_up(netdev);
    old_link_up = netdev_is_link_up(netdev);
    old_internet_up = netdev_is_internet_up(netdev);
    was_available = netdev_is_available(netdev);
    netdev->flags = is_up ? (netdev->flags | NETDEV_FLAG_UP) : (netdev->flags & ~NETDEV_FLAG_UP);
    netdev->flags = link_up ? (netdev->flags | NETDEV_FLAG_LINK_UP) : (netdev->flags & ~NETDEV_FLAG_LINK_UP);
    netdev->flags = ip_ready ? (netdev->flags | NETDEV_FLAG_IP_READY) : (netdev->flags & ~NETDEV_FLAG_IP_READY);
    netdev->flags = internet_up ? (netdev->flags | NETDEV_FLAG_INTERNET_UP)
                                : (netdev->flags & ~NETDEV_FLAG_INTERNET_UP);

    available = netdev_is_available(netdev);
    if (!was_available && available) {
        netdev->ready_since_ticks = (uint32_t)xTaskGetTickCount();
    } else if (was_available && !available) {
        netdev->ready_since_ticks = 0;
    }
    callback = netdev->status_callback;
    netdev_core_unlock();

    if (callback != NULL) {
        if (old_up != is_up) {
            callback(netdev, is_up ? NETDEV_CB_STATUS_UP : NETDEV_CB_STATUS_DOWN);
        }
        if (old_link_up != link_up) {
            callback(netdev, link_up ? NETDEV_CB_STATUS_LINK_UP : NETDEV_CB_STATUS_LINK_DOWN);
        }
        if (old_internet_up != internet_up) {
            callback(netdev, internet_up ? NETDEV_CB_STATUS_INTERNET_UP
                                         : NETDEV_CB_STATUS_INTERNET_DOWN);
        }
    }

    netdev_request_evaluation();
}

/**
 * @brief Set device status (driver use only)
 */
void netdev_low_level_set_status(struct netdev *netdev, bool is_up)
{
    if (!netdev) {
        return;
    }

    netdev_low_level_update_status(netdev, is_up, netdev_is_link_up(netdev),
                                   (netdev->flags & NETDEV_FLAG_IP_READY) != 0,
                                   netdev_is_internet_up(netdev));
}

/**
 * @brief Set link status (driver use only)
 */
void netdev_low_level_set_link_status(struct netdev *netdev, bool is_up)
{
    if (!netdev) {
        return;
    }

    netdev_low_level_update_status(netdev, netdev_is_up(netdev), is_up,
                                   (netdev->flags & NETDEV_FLAG_IP_READY) != 0,
                                   is_up && netdev_is_internet_up(netdev));
}

/**
 * @brief Set internet status (driver use only)
 */
void netdev_low_level_set_internet_status(struct netdev *netdev, bool is_up)
{
    if (!netdev) {
        return;
    }

    netdev_low_level_update_status(netdev, netdev_is_up(netdev), netdev_is_link_up(netdev),
                                   (netdev->flags & NETDEV_FLAG_IP_READY) != 0, is_up);
}

void netdev_low_level_set_ip_ready(struct netdev *netdev, bool is_ready)
{
    if (!netdev) {
        return;
    }

    netdev_low_level_update_status(netdev, netdev_is_up(netdev), netdev_is_link_up(netdev),
                                   is_ready, netdev_is_internet_up(netdev));
}

/**
 * @brief Set DHCP status (driver use only)
 */
void netdev_low_level_set_dhcp_status(struct netdev *netdev, bool is_enable)
{
    if (!netdev) {
        return;
    }

    if (netdev_is_dhcp_enabled(netdev) != is_enable) {
        if (is_enable) {
            netdev->flags |= NETDEV_FLAG_DHCP;
        } else {
            netdev->flags &= ~NETDEV_FLAG_DHCP;
        }

        /* Execute DHCP status change callback */
        if (netdev->status_callback) {
            netdev->status_callback(netdev, is_enable ? NETDEV_CB_STATUS_DHCP_ENABLE : NETDEV_CB_STATUS_DHCP_DISABLE);
        }
    }
}

/* ===== Priority Management ===== */

/**
 * @brief Set network device priority
 */
int netdev_set_priority(const char *name, uint8_t priority)
{
    struct netdev *netdev, *curr, *prev;
    uint8_t new_priority;

    if (!name) {
        NETDEV_LOG_E("Invalid name parameter");
        return -1;
    }

    /* Find device by name */
    netdev = netdev_get_by_name(name);
    if (!netdev) {
        NETDEV_LOG_E("Network device '%s' not found", name);
        return -1;
    }

    /* Use default priority if 0 */
    new_priority = (priority == 0) ? NETDEV_PRIORITY_DEFAULT : priority;

    /* If priority unchanged, nothing to do */
    if (netdev->priority == new_priority) {
        return 0;
    }

    netdev_core_lock();

    /* Remove device from current position in list */
    if (netdev_list == netdev) {
        /* Device is at head */
        netdev_list = netdev->next;
    } else {
        /* Find and remove from middle/tail */
        prev = NULL;
        for (curr = netdev_list; curr != NULL; prev = curr, curr = curr->next) {
            if (curr == netdev) {
                if (prev) {
                    prev->next = curr->next;
                }
                break;
            }
        }

        if (curr == NULL) {
            /* Device not found in list - should not happen */
            netdev_core_unlock();
            NETDEV_LOG_E("Device '%s' not found in list", netdev->name);
            return -1;
        }
    }

    /* Update priority */
    netdev->priority = new_priority;
    netdev->next = NULL;

    /* Re-insert into sorted list */
    if (netdev_list == NULL) {
        /* List is now empty - insert as first */
        netdev_list = netdev;
    } else if (netdev->priority > netdev_list->priority) {
        /* New priority is higher than head - insert at head */
        netdev->next = netdev_list;
        netdev_list = netdev;
    } else {
        /* Find insertion point to maintain sorted order */
        prev = netdev_list;
        curr = netdev_list->next;

        while (curr != NULL && curr->priority >= netdev->priority) {
            prev = curr;
            curr = curr->next;
        }

        /* Insert between prev and curr */
        netdev->next = curr;
        prev->next = netdev;
    }

    netdev_core_unlock();

    netdev_request_evaluation();
    NETDEV_LOG_I("Network device '%s' priority changed to %d", netdev->name, new_priority);
    return 0;
}

/**
 * @brief Get network device priority
 */
int netdev_get_priority(const char *name)
{
    struct netdev *netdev;

    if (!name) {
        NETDEV_LOG_E("Invalid name parameter");
        return -1;
    }

    /* Find device by name */
    netdev = netdev_get_by_name(name);
    if (!netdev) {
        NETDEV_LOG_E("Network device '%s' not found", name);
        return -1;
    }

    return (int)netdev->priority;
}

/**
 * @brief Generic network device registration dispatcher
 *
 * This function dispatches using an explicit backend type.
 * @return 0 on success, -1 on failure
 */
int app_netdev_register(const struct app_netdev_config *config, struct netdev **netdev_out)
{
    struct netdev *netdev = NULL;

    if (netdev_out != NULL) {
        *netdev_out = NULL;
    }
    if (config == NULL || config->name == NULL || config->backend_data == NULL) {
        NETDEV_LOG_E("Invalid network device configuration");
        return -1;
    }

    switch (config->backend_type) {
    case NETDEV_BACKEND_LWIP:
        netdev = netdev_lwip_register(config->name, config->priority, config->backend_data);
        break;
    case NETDEV_BACKEND_AT:
#if CONFIG_LISA_MODEM
        netdev = netdev_at_register(config->name, config->priority, config->backend_data);
#else
        NETDEV_LOG_E("LISA_MODEM is not enabled");
        return -1;
#endif
        break;
    default:
        NETDEV_LOG_E("Unsupported backend type %d", (int)config->backend_type);
        return -1;
    }

    if (netdev == NULL) {
        return -1;
    }
    if (netdev_out != NULL) {
        *netdev_out = netdev;
    }
    return 0;
}

/**
 * @brief Generic network device unregistration dispatcher
 *
 * This function dispatches to the backend recorded by the network device.
 *
 * @param name Device name to unregister
 * @return 0 on success, -1 on failure
 */
int netdev_unregister_by_name(const char *name)
{
    struct netdev *netdev;

    if (!name) {
        NETDEV_LOG_E("Invalid device name");
        return -1;
    }

    netdev = netdev_get_by_name(name);
    if (netdev == NULL) {
        NETDEV_LOG_E("Network device '%s' not found", name);
        return -1;
    }

    if (netdev->backend_type == NETDEV_BACKEND_LWIP) {
        return netdev_lwip_unregister(name);
    } else if (netdev->backend_type == NETDEV_BACKEND_AT) {
#if CONFIG_LISA_MODEM
        return netdev_at_unregister(name);
#else
        return netdev_unregister(netdev);
#endif
    }

    NETDEV_LOG_E("Network device '%s' has no backend", name);
    return -1;
}

/**
 * @brief Check if the active network device is WiFi
 *
 * This compatibility helper returns true for the lwIP data backend. Both WiFi
 * and USB ECM require the software TLS path used by its callers.
 *
 * @return true if the active device uses lwIP, false otherwise
 */
bool netdev_is_wifi(void)
{
    struct netdev *netdev;

    netdev = netdev_get_default();

    if (netdev == NULL) {
        return false;
    }

    return netdev->backend_type == NETDEV_BACKEND_LWIP;
}
