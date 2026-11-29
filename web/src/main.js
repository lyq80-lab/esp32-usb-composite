import { createApp } from 'vue'
import ElementPlus from 'element-plus'
import zhCn from 'element-plus/es/locale/lang/zh-cn'
import * as ElementPlusIconsVue from '@element-plus/icons-vue'
import 'element-plus/dist/index.css'

import App from './App.vue'
import router from './router'
import UsbDiskIcon from './components/UsbDiskIcon.vue'
import './styles/index.css'

const app = createApp(App)

// 图标全量注册，模板里可以直接 <el-icon><Refresh /></el-icon> 或 :is="'Monitor'"
for (const [name, comp] of Object.entries(ElementPlusIconsVue)) {
  app.component(name, comp)
}

// 自己画的 U 盘图标（Element Plus 没有），菜单里用 meta.icon = 'UsbDisk' 引用
app.component('UsbDisk', UsbDiskIcon)

app.use(router)
app.use(ElementPlus, { locale: zhCn })
app.mount('#app')
