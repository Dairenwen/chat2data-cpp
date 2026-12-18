import { clsx, type ClassValue } from "clsx"
import { twMerge } from "tailwind-merge"

export function cn(...inputs: ClassValue[]) {
  return twMerge(clsx(inputs))
}

// HTTP 开发地址通过选区复制，HTTPS 优先使用浏览器剪贴板 API。
export async function copyText(text: string) {
  if (navigator.clipboard) {
    try {
      await navigator.clipboard.writeText(text)
      return
    } catch { /* 剪贴板权限被拒绝时继续使用选区复制 */ }
  }
  const previous = document.activeElement as HTMLElement | null
  const input = document.createElement("textarea")
  input.value = text
  input.style.position = "fixed"
  input.style.opacity = "0"
  // Radix 弹窗和菜单会把焦点限制在内部。
  const container = previous?.closest('[role="menu"], [role="dialog"]') ?? document.body
  container.append(input)
  try {
    input.focus({ preventScroll: true })
    input.select()
    if (!document.execCommand("copy")) throw new Error("复制失败")
  } finally {
    input.remove()
    previous?.focus({ preventScroll: true })
  }
}

export function formatSize(bytes: number) {
  if (bytes < 1024) return `${bytes} B`
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`
  return `${(bytes / 1024 / 1024).toFixed(1)} MB`
}

// 接口设计未统一文件时间单位（示例为 Unix 秒，ModelBridge 相关为 Unix 毫秒），按数值量级归一化为毫秒。
export function toMillis(time: number) {
  return time < 1e11 ? time * 1000 : time
}

export function formatDateTime(time: number) {
  return new Date(toMillis(time)).toLocaleString("zh-CN", { hour12: false })
}

export const dateGroups = ["今天", "昨天", "近 7 天", "更早"] as const
export type DateGroup = (typeof dateGroups)[number]

export function dateGroup(time: number, now = new Date()): DateGroup {
  const day = 86_400_000
  const startOfToday = new Date(now.getFullYear(), now.getMonth(), now.getDate()).getTime()
  const value = toMillis(time)
  if (value >= startOfToday) return "今天"
  if (value >= startOfToday - day) return "昨天"
  if (value >= startOfToday - 6 * day) return "近 7 天"
  return "更早"
}
