# 录音 + MP3 压缩组件
#
# recoder.c        WAV 录音、ES8388/I2S 录音模式、MP3 编码流程
# shine/           Shine 定点 MP3 编码器（LGPL，见 shine/COPYING）
idf_component_register(
    SRCS
        "recoder.c"
        "shine/bitstream.c"
        "shine/huffman.c"
        "shine/l3bitstream.c"
        "shine/l3loop.c"
        "shine/l3mdct.c"
        "shine/l3subband.c"
        "shine/layer3.c"
        "shine/reservoir.c"
        "shine/tables.c"
    INCLUDE_DIRS
        "include"
        "shine"
    REQUIRES
        freertos
        esp_common
        MP3
        key_button
        usb_storage
    PRIV_REQUIRES
        fatfs
        vfs
)
