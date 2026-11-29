<template>
  <nav class="bottom-nav">
    <router-link
      v-for="item in menu"
      :key="item.path"
      :to="item.path"
      class="bottom-nav__item"
      :class="{ 'bottom-nav__item--active': route.path === item.path }"
    >
      <el-icon :size="20"><component :is="item.icon" /></el-icon>
      <span class="bottom-nav__label">{{ item.title }}</span>
    </router-link>
  </nav>
</template>

<script setup>
import { computed } from 'vue'
import { useRoute, useRouter } from 'vue-router'

const route = useRoute()
const router = useRouter()

/* 和 Sidebar 一样从路由表推导，但手机上把"设备"挪到最右（像 App 的个人中心） */
const menu = computed(() => {
  const all = router.options.routes
    .filter((r) => r.meta && r.meta.title)
    .map((r) => ({ path: r.path, title: r.meta.title, icon: r.meta.icon || 'Menu' }))
  const normal = all.filter((i) => i.path !== '/devices')
  const devices = all.filter((i) => i.path === '/devices')
  return [...normal, ...devices]
})
</script>

<style scoped>
.bottom-nav {
  position: fixed;
  left: 0;
  right: 0;
  bottom: 0;
  z-index: 100;
  display: flex;
  align-items: stretch;
  height: calc(56px + env(safe-area-inset-bottom));
  padding-bottom: env(safe-area-inset-bottom);
  background: #fff;
  border-top: 1px solid #e6e6e6;
  box-shadow: 0 -2px 8px rgba(0, 21, 41, 0.06);
}

.bottom-nav__item {
  flex: 1;
  display: flex;
  flex-direction: column;
  align-items: center;
  justify-content: center;
  gap: 2px;
  text-decoration: none;
  color: #909399;
  font-size: 11px;
  -webkit-tap-highlight-color: transparent;
  transition: color 0.15s;
}

.bottom-nav__item--active {
  color: #409eff;
}

.bottom-nav__label {
  line-height: 1;
}
</style>
