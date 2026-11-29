<template>
  <div class="page">
    <el-card shadow="never">
      <template #header>
        <div class="head">
          <span class="head__title">
            设备列表
            <span class="head__count">共 {{ device.devices.length }} 台</span>
          </span>
          <el-button type="primary" :icon="Plus" @click="openAdd">添加设备</el-button>
        </div>
      </template>

      <el-empty v-if="device.devices.length === 0" description="还没有登记设备" :image-size="80" />

      <div
        v-for="d in device.devices"
        :key="d.id"
        class="dev"
        :class="{ 'dev--active': d.id === device.activeId }"
      >
        <div class="dev__icon">
          <el-icon :size="22"><UsbDisk /></el-icon>
        </div>

        <div class="dev__info">
          <div class="dev__name">
            {{ d.name || d.device_name }}
            <el-tag v-if="d.id === device.activeId" size="small" type="success" effect="light">
              使用中
            </el-tag>
          </div>
          <div class="dev__sub">{{ d.product_id }} / {{ d.device_name }}</div>
        </div>

        <div class="dev__actions">
          <el-button
            size="small"
            :disabled="d.id === device.activeId || busy"
            @click="use(d)"
          >切换</el-button>
          <el-button size="small" :disabled="busy" @click="openEdit(d)">编辑</el-button>
          <el-button
            size="small"
            type="danger"
            text
            :disabled="device.devices.length <= 1 || busy"
            @click="del(d)"
          >删除</el-button>
        </div>
      </div>
    </el-card>

    <!-- 添加 / 编辑：手机上铺满宽度，字段标签放上面 -->
    <el-dialog
      v-model="dialog"
      :title="mode === 'add' ? '添加设备' : '设备详情 / 编辑'"
      :width="isMobile ? '94%' : '520px'"
      :close-on-click-modal="false"
      align-center
    >
      <el-descriptions
        v-if="mode === 'edit'"
        :column="isMobile ? 1 : 2"
        size="small"
        border
        class="info"
      >
        <el-descriptions-item label="设备 ID">{{ editing.id }}</el-descriptions-item>
        <el-descriptions-item label="状态">
          {{ editing.active ? '使用中' : '未使用' }}
        </el-descriptions-item>
      </el-descriptions>

      <el-form
        :model="form"
        :label-position="isMobile ? 'top' : 'right'"
        :label-width="isMobile ? undefined : '92px'"
        class="form"
      >
        <el-form-item label="显示名称">
          <el-input v-model="form.name" placeholder="列表里显示的名字，留空用设备名称" />
        </el-form-item>

        <el-form-item label="设备ID" required>
          <el-input v-model="form.product_id" placeholder="控制台 → 产品概况 → 产品ID" />
        </el-form-item>

        <el-form-item label="设备名称" required>
          <el-input v-model="form.device_name" placeholder="如 ESP-S3-TEST" />
        </el-form-item>

        <el-form-item label="设备密钥" required>
          <el-input
            v-model="form.device_key"
            type="textarea"
            :rows="2"
            placeholder="Base64 字符串，控制台设备详情里点复制"
          />
        </el-form-item>
      </el-form>

      <template #footer>
        <el-button @click="dialog = false">取消</el-button>
        <el-button type="primary" :loading="busy" @click="submit">
          {{ mode === 'add' ? '保存并切换' : '保存' }}
        </el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup>
import { reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Plus } from '@element-plus/icons-vue'
import {
  addDevice,
  device,
  removeDevice,
  selectDevice,
  updateDevice
} from '../store/device'
import { useIsMobile } from '../composables/useIsMobile'

const dialog = ref(false)
const mode = ref('add')          // 'add' | 'edit'
const editing = ref({})
const busy = ref(false)

const isMobile = useIsMobile()

const form = reactive({
  name: '',
  product_id: '',
  device_name: '',
  device_key: ''
})

function resetForm() {
  form.name = ''
  form.product_id = ''
  form.device_name = ''
  form.device_key = ''
}

function openAdd() {
  mode.value = 'add'
  resetForm()
  dialog.value = true
}

function openEdit(d) {
  mode.value = 'edit'
  editing.value = d
  form.name = d.name || ''
  form.product_id = d.product_id || ''
  form.device_name = d.device_name || ''
  // 密钥直接回填，方便查看/复制/修改
  form.device_key = d.device_key || ''
  dialog.value = true
}

async function submit() {
  if (!form.product_id.trim() || !form.device_name.trim()) {
    ElMessage({ message: '设备ID 和 设备名称 必填', type: 'warning' })
    return
  }
  if (!form.device_key.trim()) {
    ElMessage({ message: '设备密钥必填（网页要用它算 token）', type: 'warning' })
    return
  }

  busy.value = true
  try {
    if (mode.value === 'add') {
      await addDevice({ ...form })
      ElMessage({ message: '已添加并切换', type: 'success' })
    } else {
      await updateDevice({ id: editing.value.id, ...form })
      ElMessage({ message: '已保存', type: 'success' })
    }
    dialog.value = false
    resetForm()
  } catch (e) {
    ElMessage({ message: e.message, type: 'error', duration: 4000 })
  } finally {
    busy.value = false
  }
}

async function use(d) {
  busy.value = true
  try {
    await selectDevice(d.id)
    ElMessage({ message: `已切换到 ${d.device_name}`, type: 'success' })
  } catch (e) {
    ElMessage({ message: e.message, type: 'error', duration: 4000 })
  } finally {
    busy.value = false
  }
}

async function del(d) {
  try {
    await ElMessageBox.confirm(
      `确定删除「${d.device_name}」？只删本地记录，不影响云端设备。`,
      '删除设备',
      { type: 'warning', confirmButtonText: '删除', cancelButtonText: '取消' }
    )
  } catch {
    return
  }
  busy.value = true
  try {
    await removeDevice(d.id)
    ElMessage({ message: '已删除', type: 'success' })
  } catch (e) {
    ElMessage({ message: e.message, type: 'error', duration: 4000 })
  } finally {
    busy.value = false
  }
}
</script>

<style scoped>
.head {
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.head__title {
  font-weight: 600;
  color: #303133;
}

.head__count {
  margin-left: 8px;
  font-size: 12.5px;
  font-weight: 400;
  color: #909399;
}

.dev {
  display: flex;
  align-items: center;
  gap: 14px;
  padding: 14px 12px;
  border: 1px solid #ebeef5;
  border-radius: 10px;
  margin-bottom: 10px;
  transition: border-color 0.15s, background-color 0.15s;
}

.dev--active {
  border-color: #b3d8ff;
  background: #f5f9ff;
}

.dev__icon {
  display: flex;
  align-items: center;
  justify-content: center;
  width: 42px;
  height: 42px;
  border-radius: 10px;
  background: #ecf5ff;
  color: #409eff;
  flex-shrink: 0;
}

.dev__info {
  flex: 1;
  min-width: 0;
}

.dev__name {
  display: flex;
  align-items: center;
  gap: 8px;
  font-size: 15px;
  font-weight: 600;
  color: #303133;
}

.dev__sub {
  margin-top: 3px;
  font-size: 12.5px;
  color: #909399;
  word-break: break-all;
}

.dev__actions {
  display: flex;
  gap: 6px;
  flex-shrink: 0;
}

.info {
  margin-bottom: 16px;
}

.form :deep(.el-form-item) {
  margin-bottom: 14px;
}

/* 手机上按钮换到下一行，避免把设备名挤没 */
@media (max-width: 640px) {
  .dev {
    flex-wrap: wrap;
  }

  .dev__actions {
    width: 100%;
    justify-content: flex-end;
  }
}
</style>
