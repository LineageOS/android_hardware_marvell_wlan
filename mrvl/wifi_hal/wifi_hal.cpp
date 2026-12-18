/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Minimal Wi-Fi HAL for Marvell SD8xxx chips.
 *
 * The Marvell drivers do not implement any of the vendor nl80211 commands
 * the Wi-Fi HAL is built around, so this only provides the life cycle and
 * interface enumeration the framework needs to bring the chip up. Station
 * and soft AP functionality is handled by wpa_supplicant and hostapd, and
 * every other entry point keeps the stub of the Wi-Fi HAL service.
 */

#define LOG_TAG "WifiHAL"

#include <dirent.h>
#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <log/log.h>

#include "wifi_hal.h"

#define SYSFS_NET_DIR "/sys/class/net"
#define MAX_INTERFACES 8

struct interface_info {
    wifi_handle handle;
    char name[IFNAMSIZ];
};

struct hal_info {
    int exit_sockets[2];
    wifi_cleaned_up_handler cleaned_up_handler;
    interface_info *interfaces[MAX_INTERFACES];
    int num_interfaces;
    wifi_interface_handle handles[MAX_INTERFACES];
};

static hal_info *getHalInfo(wifi_handle handle) {
    return reinterpret_cast<hal_info *>(handle);
}

static wifi_handle getWifiHandle(hal_info *info) {
    return reinterpret_cast<wifi_handle>(info);
}

static bool is_wifi_interface(const char *name) {
    char path[PATH_MAX];
    struct stat st;

    snprintf(path, sizeof(path), SYSFS_NET_DIR "/%s/phy80211", name);
    return stat(path, &st) == 0;
}

static void free_interfaces(hal_info *info) {
    for (int i = 0; i < info->num_interfaces; i++) {
        free(info->interfaces[i]);
        info->interfaces[i] = NULL;
    }
    info->num_interfaces = 0;
}

static wifi_error init_interfaces(hal_info *info) {
    DIR *d = opendir(SYSFS_NET_DIR);
    struct dirent *de;

    if (!d) {
        ALOGE("Could not open %s: %s", SYSFS_NET_DIR, strerror(errno));
        return WIFI_ERROR_UNKNOWN;
    }

    free_interfaces(info);
    while ((de = readdir(d)) != NULL && info->num_interfaces < MAX_INTERFACES) {
        if (de->d_name[0] == '.' || !is_wifi_interface(de->d_name))
            continue;

        interface_info *iface =
                static_cast<interface_info *>(calloc(1, sizeof(*iface)));
        if (!iface) {
            closedir(d);
            free_interfaces(info);
            return WIFI_ERROR_OUT_OF_MEMORY;
        }
        iface->handle = getWifiHandle(info);
        strlcpy(iface->name, de->d_name, sizeof(iface->name));
        info->interfaces[info->num_interfaces] = iface;
        info->handles[info->num_interfaces] =
                reinterpret_cast<wifi_interface_handle>(iface);
        info->num_interfaces++;
    }
    closedir(d);

    ALOGI("Found %d interfaces", info->num_interfaces);
    return WIFI_SUCCESS;
}

wifi_error wifi_initialize(wifi_handle *handle) {
    hal_info *info = static_cast<hal_info *>(calloc(1, sizeof(*info)));

    if (!info) {
        ALOGE("Could not allocate hal_info");
        return WIFI_ERROR_OUT_OF_MEMORY;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, info->exit_sockets) == -1) {
        ALOGE("Could not create exit sockets: %s", strerror(errno));
        free(info);
        return WIFI_ERROR_UNKNOWN;
    }

    wifi_error status = init_interfaces(info);
    if (status != WIFI_SUCCESS) {
        close(info->exit_sockets[0]);
        close(info->exit_sockets[1]);
        free(info);
        return status;
    }

    *handle = getWifiHandle(info);
    ALOGI("Initialized Wifi HAL successfully");
    return WIFI_SUCCESS;
}

void wifi_cleanup(wifi_handle handle, wifi_cleaned_up_handler handler) {
    hal_info *info = getHalInfo(handle);
    char buf = 'T';

    info->cleaned_up_handler = handler;
    if (TEMP_FAILURE_RETRY(write(info->exit_sockets[0], &buf, 1)) < 1)
        ALOGE("Could not signal event loop to exit: %s", strerror(errno));
}

void wifi_event_loop(wifi_handle handle) {
    hal_info *info = getHalInfo(handle);
    struct pollfd pfd = {
        .fd = info->exit_sockets[1],
        .events = POLLIN,
    };

    while (true) {
        int ret = poll(&pfd, 1, -1);
        if (ret < 0 && errno == EINTR)
            continue;
        if (ret < 0)
            ALOGE("Event loop poll failed: %s", strerror(errno));
        break;
    }

    wifi_cleaned_up_handler handler = info->cleaned_up_handler;

    close(info->exit_sockets[0]);
    close(info->exit_sockets[1]);
    free_interfaces(info);
    free(info);

    if (handler)
        handler(handle);
    ALOGI("Exit Wifi HAL event loop");
}

wifi_error wifi_get_ifaces(wifi_handle handle, int *num,
        wifi_interface_handle **interfaces) {
    hal_info *info = getHalInfo(handle);

    *num = info->num_interfaces;
    *interfaces = info->handles;
    return WIFI_SUCCESS;
}

wifi_error wifi_get_iface_name(wifi_interface_handle handle, char *name,
        size_t size) {
    interface_info *iface = reinterpret_cast<interface_info *>(handle);

    strlcpy(name, iface->name, size);
    return WIFI_SUCCESS;
}

wifi_error init_wifi_vendor_hal_func_table(wifi_hal_fn *fn) {
    if (fn == NULL)
        return WIFI_ERROR_UNKNOWN;

    fn->wifi_initialize = wifi_initialize;
    fn->wifi_cleanup = wifi_cleanup;
    fn->wifi_event_loop = wifi_event_loop;
    fn->wifi_get_ifaces = wifi_get_ifaces;
    fn->wifi_get_iface_name = wifi_get_iface_name;

    return WIFI_SUCCESS;
}
