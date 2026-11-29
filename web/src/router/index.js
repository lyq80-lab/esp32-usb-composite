import { createRouter, createWebHistory } from 'vue-router'

const routes = [
  { path: '/', redirect: '/workbench' },
  /* 设备放在最前面：多设备场景下它算"入口页" */
  {
    path: '/devices',
    name: 'devices',
    component: () => import('../views/DevicesPage.vue'),
    meta: { title: '设备', icon: 'UsbDisk' }
  },
  {
    path: '/workbench',
    name: 'workbench',
    component: () => import('../views/Workbench.vue'),
    meta: { title: '工作台', icon: 'Monitor' }
  },
  {
    path: '/mp3',
    name: 'mp3',
    component: () => import('../views/Mp3Page.vue'),
    meta: { title: 'MP3 播放', icon: 'Headset' }
  },
  {
    path: '/record',
    name: 'record',
    component: () => import('../views/RecordPage.vue'),
    meta: { title: '录音', icon: 'Microphone' }
  }
]

export default createRouter({
  history: createWebHistory(),
  routes
})
