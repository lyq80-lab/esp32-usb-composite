# 文件职责：
#   voice.c       离线命令词识别：PTT 录音 → AFE → MultiNet7 → 命令回调
#   include/voice.h  对外接口（voice_init / start / stop / 回调）
#
# 模型放在 flash 的 model 分区（见 partitions.csv），由 esp-sr 的
# srmodels_bin 目标在构建时打包并烧入。
idf_component_register(
    SRCS "voice.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp-sr        # AFE + MultiNet7
        MP3           # audio_i2s / es8388（录音链路）
        esp_common
        esp_timer     # 识别耗时统计
        key_button    # xl9555_spk_enable（录音时关功放）
)
