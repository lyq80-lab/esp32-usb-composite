import { onMounted, onUnmounted, ref } from 'vue'

/**
 * 是否为窄屏（手机）。
 * 布局和设备页共用，避免各写一份 resize 监听。
 */
export function useIsMobile(breakpoint = 768) {
  const isMobile = ref(window.innerWidth <= breakpoint)

  function onResize() {
    isMobile.value = window.innerWidth <= breakpoint
  }

  onMounted(() => window.addEventListener('resize', onResize))
  onUnmounted(() => window.removeEventListener('resize', onResize))

  return isMobile
}
