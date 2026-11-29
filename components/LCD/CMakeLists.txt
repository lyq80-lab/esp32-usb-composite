# 文件职责：
#   lcd_init.c        SPI2 / ST7735 底层 + LVGL 9 移植层
#   ui/               界面（按界面拆成多个模块，见 ui/ui_internal.h）
#     ui.c            骨架：状态机 / 按键分发 / 定时器 / 初始化
#     ui_common.c     标题、5 行文本列表、加载动画、公共小工具
#     ui_standby.c    待机页 5 张卡片 + 上滑动画
#     ui_menu.c       功能选择（主菜单滚轮）
#     ui_settings.c   设置页 + 音量
#     ui_music.c      曲库扫描 / 歌曲列表 / 播放器 / 歌词
#     ui_record.c     录音子菜单 / 录音中 / 文件列表 / 播放删除
#   font/...          GB2312 一级常用字（3755 字）+ ASCII + 16px 小字 + 图标
#
# 字体用 lv_font_conv 从 SimHei 生成，必须加 --no-compress。
idf_component_register(
    SRCS
        "lcd_init.c"
        "ui/ui.c"
        "ui/ui_common.c"
        "ui/ui_standby.c"
        "ui/ui_menu.c"
        "ui/ui_settings.c"
        "ui/ui_music.c"
        "ui/ui_record.c"
        "ui/ui_file.c"
        "ui/ui_voice.c"
        "font/lv_font_cjk_16.c"
        "font/lv_font_cn_12.c"
        "font/lv_font_cn_16.c"
        "font/ui_icons.c"
        "font/ui_file_icons.c"
    INCLUDE_DIRS
        "include"
        "ui"
    REQUIRES
        driver
        esp_lcd
        esp_lcd_st7735
        esp_common
        esp_wifi          # 待机页读 Wi-Fi 信号
        lvgl              # LVGL 图形库
        esp_lvgl_port     # LVGL 移植层（taskLVGL / 锁）
        MP3               # 播放器、音量、耳机/扬声器
        recoder           # 录音 + MP3 压缩
        key_button        # 按键队列、XL9555 功放/背光/LCD 控制
        usb_storage       # /udisk 挂载点切换
        app_settings      # U盘模式 / 网卡模式 / 息屏时间
        net_bridge        # 设置里开关 USB 网卡
        voice             # 语音命令识别（ui_voice 调用）
)
