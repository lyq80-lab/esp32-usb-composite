<template>
  <div class="sidebar" :class="{ 'sidebar--collapsed': collapse }">
    <div class="sidebar__logo">
      <el-icon :size="18"><Monitor /></el-icon>
      <span v-if="!collapse">ESP32-S3</span>
    </div>

    <el-menu
      class="sidebar__menu"
      :default-active="activePath"
      :collapse="collapse"
      :collapse-transition="false"
      background-color="#304156"
      text-color="#bfcbd9"
      active-text-color="#409eff"
      router
    >
      <el-menu-item v-for="item in menu" :key="item.path" :index="item.path">
        <el-icon><component :is="item.icon" /></el-icon>
        <template #title>{{ item.title }}</template>
      </el-menu-item>
    </el-menu>

    <div v-if="!collapse" class="sidebar__foot">OneNET · {{ online ? '在线' : '离线' }}</div>
  </div>
</template>

<script setup>
import { computed } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { Monitor } from '@element-plus/icons-vue'
import { online } from '../../store/device'

defineProps({
  collapse: { type: Boolean, default: false }
})

const route = useRoute()
const router = useRouter()

/* 菜单从路由表推导：路由对象本身没有 title/icon，要取 meta 里的 */
const menu = computed(() =>
  router.options.routes
    .filter((r) => r.meta && r.meta.title)
    .map((r) => ({ path: r.path, title: r.meta.title, icon: r.meta.icon || 'Menu' }))
)
const activePath = computed(() => route.path)
</script>

<style scoped>
.sidebar {
  display: flex;
  flex-direction: column;
  height: 100%;
  background-color: #304156;
}

.sidebar__logo {
  display: flex;
  align-items: center;
  gap: 8px;
  height: 56px;
  padding: 0 18px;
  color: #fff;
  font-size: 15px;
  font-weight: 600;
  letter-spacing: 0.5px;
  background-color: #2b3a4d;
  flex-shrink: 0;
  white-space: nowrap;
  overflow: hidden;
}

.sidebar--collapsed .sidebar__logo {
  justify-content: center;
  padding: 0;
}

.sidebar__menu {
  flex: 1;
  border-right: none;
  overflow-y: auto;
  overflow-x: hidden;
}

.sidebar__menu:not(.el-menu--collapse) {
  width: 210px;
}

.sidebar__menu :deep(.el-menu-item.is-active) {
  background-color: #263445;
}

.sidebar__menu :deep(.el-menu-item:hover) {
  background-color: #263445;
}

.sidebar__foot {
  padding: 12px 18px;
  font-size: 12px;
  color: #8492a6;
  border-top: 1px solid #263445;
  flex-shrink: 0;
  white-space: nowrap;
  overflow: hidden;
}
</style>
