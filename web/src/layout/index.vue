<template>
  <el-container class="app" :class="{ 'app--mobile': isMobile }">
    <!-- 手机：侧栏整个收掉，改用底部标签栏 -->
    <el-aside v-if="!isMobile" :width="collapsed ? '64px' : '210px'" class="app__aside">
      <Sidebar :collapse="collapsed" />
    </el-aside>

    <el-container class="app__body">
      <el-header height="56px" class="app__header">
        <Navbar v-model:collapse="collapsed" :show-toggle="!isMobile" />
      </el-header>

      <el-main class="app__main">
        <el-alert
          v-if="device.error"
          :title="device.error"
          type="error"
          show-icon
          :closable="false"
          class="app__alert"
        />
        <router-view v-slot="{ Component }">
          <component :is="Component" />
        </router-view>
      </el-main>
    </el-container>

    <BottomNav v-if="isMobile" />
  </el-container>
</template>

<script setup>
import { onMounted, ref, watch } from 'vue'
import Sidebar from './components/Sidebar.vue'
import Navbar from './components/Navbar.vue'
import BottomNav from './components/BottomNav.vue'
import { device, startPolling } from '../store/device'
import { useIsMobile } from '../composables/useIsMobile'

/* 手机（<=768px）：隐藏侧栏，底部标签栏导航
 * 平板（769~900px）：侧栏收成图标条，顶栏按钮可展开 */
const isMobile = useIsMobile()
const collapsed = ref(window.innerWidth > 768 && window.innerWidth < 900)

watch(isMobile, (mobile) => {
  if (!mobile && window.innerWidth < 900) {
    collapsed.value = true
  }
})

onMounted(startPolling)
</script>

<style scoped>
.app {
  height: 100vh;
  height: 100dvh;   /* 手机上地址栏收起/展开时不会闪一下 */
  overflow: hidden;
}

.app__aside {
  background-color: #304156;
  overflow: hidden;
}

.app__body {
  min-width: 0;
}

.app__header {
  padding: 0;
  background-color: #fff;
  border-bottom: 1px solid #e6e6e6;
  box-shadow: 0 1px 4px rgba(0, 21, 41, 0.06);
}

.app__main {
  padding: 0;
  background-color: #f0f2f5;
  overflow-y: auto;
}

/* 手机：给底部标签栏留出高度，否则最后一张卡片会被挡住 */
.app--mobile .app__main {
  padding-bottom: calc(60px + env(safe-area-inset-bottom));
}

.app__alert {
  margin: 16px 16px 0;
}
</style>
