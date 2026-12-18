// 客户端全局状态：登录会话、用户资料、主题、侧栏折叠。
import { create } from "zustand"
import type { UserInfo } from "../api/users"
import { storageKey } from "../lib/constants"

export type Theme = "light" | "dark" | "system"

function readTheme(): Theme {
  const value = localStorage.getItem(storageKey.theme)
  return value === "light" || value === "dark" ? value : "system"
}

export function applyTheme(theme: Theme) {
  const dark = theme === "dark" || (theme === "system" && matchMedia("(prefers-color-scheme: dark)").matches)
  document.documentElement.classList.toggle("dark", dark)
}

export const fonts = {
  system: { label: "系统默认", family: "" },
  sans: { label: "黑体", family: '"PingFang SC", "Microsoft YaHei", "Noto Sans CJK SC", sans-serif' },
  serif: { label: "宋体", family: '"Songti SC", SimSun, "Noto Serif CJK SC", serif' },
  kai: { label: "楷体", family: 'KaiTi, STKaiti, "Kaiti SC", "AR PL UKai CN", serif' },
  yahei: { label: "微软雅黑", family: '"Microsoft YaHei", "Microsoft YaHei UI", sans-serif' },
  pingfang: { label: "苹方", family: '"PingFang SC", "PingFang TC", sans-serif' },
  notoSans: { label: "思源黑体", family: '"Source Han Sans SC", "Noto Sans CJK SC", "Noto Sans SC", sans-serif' },
  notoSerif: { label: "思源宋体", family: '"Source Han Serif SC", "Noto Serif CJK SC", "Noto Serif SC", serif' },
  fangsong: { label: "仿宋", family: 'FangSong, STFangsong, serif' },
  heiti: { label: "华文黑体", family: 'STHeiti, SimHei, sans-serif' },
  arial: { label: "Arial", family: 'Arial, Helvetica, sans-serif' },
  helvetica: { label: "Helvetica Neue", family: '"Helvetica Neue", Helvetica, Arial, sans-serif' },
  inter: { label: "Inter", family: 'Inter, system-ui, sans-serif' },
  times: { label: "Times New Roman", family: '"Times New Roman", Times, serif' },
  georgia: { label: "Georgia", family: 'Georgia, serif' },
  consolas: { label: "Consolas", family: 'Consolas, monospace' },
  jetbrains: { label: "JetBrains Mono", family: '"JetBrains Mono", monospace' },
  mono: { label: "等宽", family: 'ui-monospace, Consolas, Menlo, monospace' },
}
export type Font = keyof typeof fonts
export const defaultSize = 14
export const minSize = 12
export const maxSize = 18
const fontKey = "chat2data.font"
const sizeKey = "chat2data.fontSize"

function applyTypography(font: Font, size: number) {
  const style = document.documentElement.style
  style.setProperty("--font-sans", fonts[font].family)
  // 正文使用 0.875rem，按正文目标字号同步缩放菜单、标题和控件。
  style.fontSize = size === defaultSize ? "" : `${size / 0.875}px`
}

const savedFont = localStorage.getItem(fontKey)
const font = savedFont && Object.hasOwn(fonts, savedFont) ? savedFont as Font : "system"
const savedSize = Number(localStorage.getItem(sizeKey))
const fontSize = Number.isInteger(savedSize) && savedSize >= minSize && savedSize <= maxSize ? savedSize : defaultSize
applyTypography(font, fontSize)

type AppState = {
  font: Font
  fontSize: number
  setTypography: (font: Font, size: number) => void
  sessionId: string | null
  user: UserInfo | null
  theme: Theme
  sidebarCollapsed: boolean
  setSession: (sessionId: string) => void
  setUser: (user: UserInfo) => void
  clearAuth: () => void
  setTheme: (theme: Theme) => void
  toggleSidebar: () => void
}

export const useApp = create<AppState>((set) => ({
  sessionId: localStorage.getItem(storageKey.session),
  user: null,
  theme: readTheme(),
  font,
  fontSize,
  setTypography: (font, fontSize) => {
    localStorage.setItem(fontKey, font)
    localStorage.setItem(sizeKey, String(fontSize))
    applyTypography(font, fontSize)
    set({ font, fontSize })
  },
  sidebarCollapsed: false,
  setSession: (sessionId) => {
    localStorage.setItem(storageKey.session, sessionId)
    set({ sessionId })
  },
  setUser: (user) => set({ user }),
  clearAuth: () => {
    localStorage.removeItem(storageKey.session)
    set({ sessionId: null, user: null })
  },
  setTheme: (theme) => {
    if (theme === "system") localStorage.removeItem(storageKey.theme)
    else localStorage.setItem(storageKey.theme, theme)
    applyTheme(theme)
    set({ theme })
  },
  toggleSidebar: () => set((state) => ({ sidebarCollapsed: !state.sidebarCollapsed })),
}))
