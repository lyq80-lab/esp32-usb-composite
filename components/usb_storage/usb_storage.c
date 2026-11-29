/*
 * SPDX-FileCopyrightText: 2022-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include "usb_storage.h"

#include <string.h>
// 模拟U盘
#include "esp_log.h"
#include "esp_check.h"
#if CONFIG_TINYUSB_MSC_ENABLED
#include "tinyusb_msc.h"
// sdmmc模式
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
// 后备存储（TF 卡认不到时退回用 SPI Flash 分区）
#include "esp_partition.h"
#include "wear_levelling.h"
#endif

/* ==========================================================================
 * TF 卡（microSD）接线 —— SDMMC 原生 1-bit 模式
 * ==========================================================================
 *   TF 引脚 5  (CLK)           → GPIO12   SDMMC_CLK
 *   TF 引脚 3  (CMD)           → GPIO11   SDMMC_CMD
 *   TF 引脚 7  (DATA0)         → GPIO13   SDMMC_D0
 *   TF 引脚 2  (DATA3 / CS)    → **不需要接**（SDMMC 模式没有片选）
 *   TF 引脚 1/8 (DATA2/DATA1)  → 不需要接（1-bit 模式）
 *   TF 引脚 9  (CD 卡检测)      → 未接（无法软件检测插拔）
 *
 *   ESP32-S3 支持用 GPIO 矩阵给 SDMMC 任意分配引脚
 *   （CONFIG_SOC_SDMMC_USE_GPIO_MATRIX=1），所以 IO11/12/13 可以用。
 * ========================================================================== */
#define TF_PIN_CLK    GPIO_NUM_12
#define TF_PIN_CMD    GPIO_NUM_11
#define TF_PIN_D0     GPIO_NUM_13

// 文件系统在 ESP32 内部的挂载点，用于APP模式
#define BASE_PATH "/udisk"

static const char *TAG = "usb_storage";

// ==================== 存储初始化（仅 MSC 开启时编译） ====================
#if CONFIG_TINYUSB_MSC_ENABLED

/* MSC 存储句柄。之前是 usb_storage_init() 的局部变量，现在提出来，
 * 供 usb_storage_get_handle() / usb_storage_set_mount_point() 使用。 */
static tinyusb_msc_storage_handle_t s_storage_hdl = NULL;

/* "U 盘模式"：true = TF 卡空闲时交给电脑（电脑能看到盘符）；
 * false = 卡始终留在应用侧 /udisk，电脑只看到"无介质"的 U 盘。 */
static bool s_host_sharing = true;

void usb_storage_set_host_sharing(bool on)
{
    s_host_sharing = on;
}

bool usb_storage_get_host_sharing(void)
{
    return s_host_sharing;
}

esp_err_t usb_storage_return_to_host(void)
{
    return usb_storage_set_mount_point(s_host_sharing
                                       ? TINYUSB_MSC_STORAGE_MOUNT_USB
                                       : TINYUSB_MSC_STORAGE_MOUNT_APP);
}

/**
 * @brief 初始化 TF 卡（SDMMC 原生 1-bit 模式）
 *
 * @param[out] out_card 初始化好的卡描述符（内部静态存储，生命周期到掉电）
 */
static esp_err_t storage_init_tf_card(sdmmc_card_t **out_card)
{
    ESP_LOGI(TAG, "初始化 TF 卡 (SDMMC 1-bit): CLK=%d CMD=%d D0=%d",
             (int)TF_PIN_CLK, (int)TF_PIN_CMD, (int)TF_PIN_D0);

/* -------------------------------------------------------------------------- */
/* 初始化 SDMMC 主机                                                             */
/* -------------------------------------------------------------------------- */
    // ESP32-S3 上默认用 SLOT_1 （SDMMC 硬件控制器的一个逻辑通道（或引脚路由单元））
    // SLOT_1 支持 GPIO 矩阵
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();   
    // 1-bit 模式
    host.flags = SDMMC_HOST_FLAG_1BIT;          
    // 高速频率（40MHZ）
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;     

    esp_err_t err = sdmmc_host_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sdmmc_host_init 失败: %s", esp_err_to_name(err));
        return err;
    }

/* -------------------------------------------------------------------------- */
/* 指定插槽引脚                                                                   */
/* -------------------------------------------------------------------------- */
    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    // 数据线数量，1-bit模式，所以数量为1 
    slot_cfg.width = 1;                              
    slot_cfg.clk   = TF_PIN_CLK;
    slot_cfg.cmd   = TF_PIN_CMD;
    slot_cfg.d0    = TF_PIN_D0;
    // 打开芯片内部上拉，配合板上外部上拉更保险（SD 规范要求 CMD/D0 需上拉） 
    slot_cfg.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    err = sdmmc_host_init_slot(host.slot, &slot_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sdmmc_host_init_slot 失败: %s", esp_err_to_name(err));
        return err;
    }

/* -------------------------------------------------------------------------- */
/* 初始化卡                                                                     */
/* -------------------------------------------------------------------------- */
    static sdmmc_card_t s_card;    // 结构体较大，放静态区避免占栈
    err = sdmmc_card_init(&host, &s_card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "sdmmc_card_init 失败: %s —— 请检查：卡是否插好 / "
                      "CLK(IO%d) CMD(IO%d) D0(IO%d) 接线及是否接反 / 供电",
                 esp_err_to_name(err),
                 (int)TF_PIN_CLK, (int)TF_PIN_CMD, (int)TF_PIN_D0);
        return err;
    }

    sdmmc_card_print_info(stdout, &s_card);
    *out_card = &s_card;
    return ESP_OK;
}
#endif 

// ==================== 对外接口 ====================
/**
 * @brief 后备存储：挂载 SPI Flash 上的 FAT 分区（带磨损均衡）
 *  
 * MSC 类一旦编进 USB 描述符，主机枚举时就会来问容量；
 * 如果这时候没有任何存储被注册，esp_tinyusb 会解引用空指针直接崩溃，所以用 Flash 兜底
 * （实测：_msc_storage_get_by_lun 里 LoadProhibited），芯片陷入重启循环。
 */
static esp_err_t storage_init_spiflash_fallback(wl_handle_t *wl_handle)
{
    // esp_partition_find_first 用于查找 Flash 分区表里的特定分区
    // ESP_PARTITION_TYPE_DATA 数据分区 
    // ESP_PARTITION_SUBTYPE_DATA_FAT FAT 文件系统的数据分区
    const esp_partition_t *data_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, NULL);
    if (data_partition == NULL) {
        ESP_LOGE(TAG, "后备存储：分区表里找不到 FAT 分区");
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGW(TAG, "后备存储：使用 SPI Flash 分区 '%s' (%u 字节)",
             data_partition->label, (unsigned)data_partition->size);
    return wl_mount(data_partition, wl_handle);
}

/**
 * @brief 准备 MSC 存储介质（TF 卡，失败时退回 SPI Flash）
 *
 *     usb_storage_init();      // 1. 先注册 LUN
 *     usb_core_init();         // 2. 再装驱动、启动枚举
 *     usb_ncm_bridge_init();   // 3. 最后注册 NCM
 *
 * 顺序反了的话，主机枚举时看不到 U 盘（或看到"无介质"）。
 */
void usb_storage_init(void)
{
    ESP_LOGI(TAG, "=== USB 初始化开始 ===");

#if CONFIG_TINYUSB_MSC_ENABLED
    /* ---------- 0. 关掉 esp_tinyusb 的自动挂载 ----------
     * 默认行为：USB 主机一枚举（电脑一连上），驱动就把 APP 挂载的卡卸下来交给电脑，
     * 于是「U 盘模式: 关」形同虚设。这里关掉自动挂载，卡的归属完全由
     * usb_storage_set_host_sharing() / usb_storage_return_to_host() 决定。 */
    tinyusb_msc_driver_config_t msc_drv_cfg = { 0 };
    msc_drv_cfg.user_flags.auto_mount_off = 1;
    esp_err_t drv_err = tinyusb_msc_install_driver(&msc_drv_cfg);
    if (drv_err != ESP_OK && drv_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "MSC 驱动安装失败: %s", esp_err_to_name(drv_err));
    }

    // ---------- 1. 初始化存储（TF 卡作为U盘介质） ----------
    static sdmmc_card_t *s_tf_card = NULL;
    esp_err_t tf_err = storage_init_tf_card(&s_tf_card);

    s_storage_hdl = NULL;
    esp_err_t msc_err;

    if (tf_err == ESP_OK) {
/* -------------------------------------------------------------------------- */
/* 首选：TF 卡                                                                  */
/* -------------------------------------------------------------------------- */
        /*   mount_point这个字段决定存储归谁用：
         *   MOUNT_USB = 暴露给 USB 主机（电脑上那个盘）
         *   MOUNT_APP = 挂到本地 /udisk，给应用程序读写
         * 
         * esp_tinyusb 的 tud_msc_test_unit_ready_cb() 
         * 只在 mount_point == MOUNT_USB 时才回"就绪"，否则回 MEDIUM_NOT_PRESENT。
         */
        const tinyusb_msc_storage_config_t sd_cfg = {
            /* 开机按「U 盘模式」决定：关 → 卡留在应用侧，电脑看不到盘符 */
            .mount_point = s_host_sharing ? TINYUSB_MSC_STORAGE_MOUNT_USB
                                          : TINYUSB_MSC_STORAGE_MOUNT_APP,
            .medium.card = s_tf_card,                       // 载入 TF 卡
            .fat_fs = {
                .base_path = BASE_PATH,                     // 仅在切到 MOUNT_APP 时才有意义
            },
        };
        msc_err = tinyusb_msc_new_storage_sdmmc(&sd_cfg, &s_storage_hdl);
        if (msc_err != ESP_OK) {
            ESP_LOGE(TAG, "TF 卡已识别，但创建 MSC 存储失败: %s", esp_err_to_name(msc_err));
        }
    } else {
        ESP_LOGW(TAG, "TF 卡不可用(%s) → 改用 SPI Flash 后备存储。"
                      "请检查接线：CLK=IO%d CMD=IO%d D0=IO%d，以及卡座供电和上拉电阻",
                 esp_err_to_name(tf_err),
                 (int)TF_PIN_CLK, (int)TF_PIN_CMD, (int)TF_PIN_D0);

        static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
        // 退回 FLASH 存储
        msc_err = storage_init_spiflash_fallback(&s_wl_handle);
        if (msc_err == ESP_OK) {
            const tinyusb_msc_storage_config_t flash_cfg = {
                .mount_point = s_host_sharing ? TINYUSB_MSC_STORAGE_MOUNT_USB
                                              : TINYUSB_MSC_STORAGE_MOUNT_APP,
                .medium.wl_handle = s_wl_handle,            // 载入 FLASH
                .fat_fs = {
                    .base_path = BASE_PATH,
                },
            };
            msc_err = tinyusb_msc_new_storage_spiflash(&flash_cfg, &s_storage_hdl);
        }
        // 存储是否就绪可以用 msc_err 判断；不成功时 MSC 会没有介质，
        if (msc_err != ESP_OK) {
            ESP_LOGE(TAG, "MSC 存储准备失败: %s（此时 USB 会不可用）", esp_err_to_name(msc_err));
        }
    }

#else
    ESP_LOGI(TAG, "CONFIG_TINYUSB_MSC_ENABLED 未开启 → 跳过虚拟U盘");
#endif

    ESP_LOGI(TAG, "=== MSC 存储准备完成 ===");
}

#if CONFIG_TINYUSB_MSC_ENABLED
tinyusb_msc_storage_handle_t usb_storage_get_handle(void)
{
    return s_storage_hdl;
}

esp_err_t usb_storage_set_mount_point(tinyusb_msc_mount_point_t mp)
{
    if (s_storage_hdl == NULL) {
        ESP_LOGE(TAG, "存储未就绪，无法切换挂载点");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = tinyusb_msc_set_storage_mount_point(s_storage_hdl, mp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "切换挂载点失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "挂载点已切换为: %s",
             (mp == TINYUSB_MSC_STORAGE_MOUNT_APP) ? "APP(/udisk)" : "USB(电脑)");
    return ESP_OK;
}
#endif