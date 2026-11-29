# MP3 音频组件：ES8388 编解码器 + I2S + MP3 播放
#
# 文件职责：
#   es8388.c    —— ES8388 寄存器配置（I2C，地址 0x10）
#   audio_i2s.c —— I2S 初始化与写数据（ESP-IDF 5.3 新 API）
#   mp3_player.c—— 播放器状态机、MP3 解码、任务
idf_component_register(
    SRCS
        "es8388.c"
        "audio_i2s.c"
        "mp3_player.c"
        "lrc.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        driver
        freertos
        chmorgan__esp-libhelix-mp3
        usb_storage
        key_button
    PRIV_REQUIRES
        esp_common
        nvs_flash
)
