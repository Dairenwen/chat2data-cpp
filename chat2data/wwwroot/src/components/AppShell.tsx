// 应用外壳：可折叠侧栏、工作区导航、最近会话、用户菜单；移动端侧栏收成抽屉。
import { aiEnabled } from "../lib/constants"
import * as DropdownMenu from "@radix-ui/react-dropdown-menu"
import * as Dialog from "@radix-ui/react-dialog"
import { useQuery } from "@tanstack/react-query"
import {
  Database, FileSpreadsheet, FolderOpen, History, LogOut, Menu, MessageSquare, Monitor, Moon,
  PanelLeftClose, PanelLeftOpen, Plus, Sun, UserRound, X,
} from "lucide-react"
import { type CSSProperties, type KeyboardEvent, type PointerEvent, type ReactNode, useEffect, useId, useMemo, useRef, useState } from "react"
import { ai } from "../api/ai"
import { type UserInfo } from "../api/users"
import { cn, dateGroup, dateGroups } from "../lib/utils"
import { type Route, navigate } from "../lib/router"
import { type Theme, useApp } from "../store/app"
import { Brand } from "./Brand"
import { Button } from "./ui"
import { useMediaQuery } from "../hooks/useMediaQuery"

const navItems: { route: Route; label: string; icon: typeof Database }[] = [
  { route: "plain", label: "普通对话", icon: MessageSquare },
  { route: "excel", label: "智能 Excel 助手", icon: FileSpreadsheet },
  { route: "db", label: "智能 DB 助手", icon: Database },
  { route: "files", label: "我的文件", icon: FolderOpen },
  { route: "history", label: "历史会话", icon: History },
  { route: "profile", label: "个人中心", icon: UserRound },
]

const themeItems: { value: Theme; label: string; icon: typeof Sun }[] = [
  { value: "light", label: "浅色", icon: Sun },
  { value: "dark", label: "深色", icon: Moon },
  { value: "system", label: "跟随系统", icon: Monitor },
]

const menuItem = "flex cursor-pointer items-center gap-2 rounded-md px-3 py-2 text-sm outline-none data-[highlighted]:bg-accent"

export function Avatar({ nickname, className }: { nickname: string; className?: string }) {
  return (
    <span aria-hidden="true" className={cn("grid size-8 shrink-0 place-items-center rounded-full bg-secondary text-sm", className)}>
      {Array.from(nickname)[0]?.toUpperCase() || "U"}
    </span>
  )
}

function UserMenu({ user, onLogout }: { user: UserInfo; onLogout: () => void }) {
  const { theme, setTheme } = useApp()
  return (
    <DropdownMenu.Root>
      <DropdownMenu.Trigger asChild>
        <button
          aria-label="用户菜单"
          className="flex w-full items-center gap-2 rounded-md p-2 text-left transition-ui hover:bg-accent"
        >
          <Avatar nickname={user.nickname} />
          <span className="sidebar-label min-w-0 flex-1">
            <span className="block truncate text-sm" title={user.nickname}>{user.nickname}</span>
            <span className="block truncate text-xs text-muted-foreground" title={user.email}>{user.email}</span>
          </span>
        </button>
      </DropdownMenu.Trigger>
      <DropdownMenu.Portal>
      <DropdownMenu.Content side="top" align="start" sideOffset={8} className="z-50 w-56 rounded-xl border bg-popover p-1.5 shadow-float">
          <DropdownMenu.Item className={menuItem} onSelect={() => navigate("profile")}>
            <UserRound className="size-4" strokeWidth={1.5} />个人中心
          </DropdownMenu.Item>
          <DropdownMenu.Separator className="my-1 h-px bg-border" />
          <DropdownMenu.RadioGroup aria-label="主题" value={theme} onValueChange={(value) => setTheme(value as Theme)}>
            {themeItems.map(({ value, label, icon: Icon }) => (
              <DropdownMenu.RadioItem key={value} value={value} className={menuItem}>
                <Icon className="size-4" strokeWidth={1.5} />{label}
                <DropdownMenu.ItemIndicator className="ml-auto text-xs text-muted-foreground">当前</DropdownMenu.ItemIndicator>
              </DropdownMenu.RadioItem>
            ))}
          </DropdownMenu.RadioGroup>
          <DropdownMenu.Separator className="my-1 h-px bg-border" />
          <DropdownMenu.Item className={menuItem} onSelect={onLogout}>
            <LogOut className="size-4" strokeWidth={1.5} />退出登录
          </DropdownMenu.Item>
        </DropdownMenu.Content>
      </DropdownMenu.Portal>
    </DropdownMenu.Root>
  )
}

// 最近会话：按今天、昨天、近 7 天、更早分组；接口未接通时给出明确提示。
function RecentSessions({ onPick }: { onPick: () => void }) {
  const query = useQuery({ queryKey: ["chatSessions"], queryFn: ai.sessions, enabled: aiEnabled })
  const groups = useMemo(() => {
    const sorted = [...(query.data ?? [])].sort((a, b) => b.updatedAt - a.updatedAt).slice(0, 30)
    return dateGroups
      .map((name) => ({ name, items: sorted.filter((item) => dateGroup(item.updatedAt) === name) }))
      .filter((group) => group.items.length)
  }, [query.data])

  if (!aiEnabled) return <p className="px-2 text-xs text-muted-foreground">AI 会话将在服务开放后启用。</p>
  if (query.isPending) return <p className="px-2 text-xs text-muted-foreground" role="status">加载中…</p>
  if (query.isError) {
    return (
      <p className="px-2 text-xs text-muted-foreground" role="alert">
        暂无法获取最近会话。
        <button className="ml-1 text-ember-text underline" onClick={() => void query.refetch()}>重试</button>
      </p>
    )
  }
  if (!groups.length) return <p className="px-2 text-xs text-muted-foreground">还没有会话</p>
  return (
    <div className="grid gap-3">
      {groups.map((group) => (
        <div key={group.name}>
          <p className="px-2 pb-1 text-xs text-muted-foreground">{group.name}</p>
          {group.items.map((item) => {
            const title = (item.title || item.firstUserMessageContent || "新会话").slice(0, 20)
            return (
              <button
                key={item.chatSessionId}
                title={title}
                onClick={() => { navigate(item.sessionType, { open: item.chatSessionId }); onPick() }}
                className="block w-full truncate rounded-md px-2 py-1.5 text-left text-sm transition-ui hover:bg-accent"
              >
                {title}
              </button>
            )
          })}
        </div>
      ))}
    </div>
  )
}

type Props = { route: Route; user: UserInfo; onLogout: () => void; children: ReactNode }

const collapsedWidth = 64
const collapseThreshold = 136
const defaultSidebarWidth = 240

export function AppShell({ route, user, onLogout, children }: Props) {
  const { sidebarCollapsed, toggleSidebar } = useApp()
  const [drawerOpen, setDrawerOpen] = useState(false)
  const [sidebarWidth, setSidebarWidth] = useState(defaultSidebarWidth)
  const [dragWidth, setDragWidth] = useState<number | null>(null)
  const drag = useRef<{ pointerId: number; clientX: number; width: number; narrowest: number } | null>(null)
  const sidebarId = useId()
  const desktop = useMediaQuery("(min-width: 768px)")
  const visibleWidth = dragWidth ?? (sidebarCollapsed ? collapsedWidth : sidebarWidth)
  useEffect(() => { if (desktop) setDrawerOpen(false) }, [desktop])

  function startResize(event: PointerEvent<HTMLDivElement>) {
    if (event.button !== 0 || drag.current || sidebarCollapsed) return
    event.preventDefault()
    event.currentTarget.setPointerCapture(event.pointerId)
    drag.current = { pointerId: event.pointerId, clientX: event.clientX, width: sidebarWidth, narrowest: sidebarWidth }
    setDragWidth(sidebarWidth)
  }

  function resizeFromPointer(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    // 仅记录更窄的宽度，向右移动指针时保留当前位置。
    start.narrowest = Math.min(start.narrowest, start.width + event.clientX - start.clientX)
    if (start.narrowest <= collapseThreshold) {
      // 拖过阈值时吸附到图标栏，重新展开沿用拖动前的宽度。
      toggleSidebar()
      cancelResize()
      event.currentTarget.releasePointerCapture(event.pointerId)
    } else {
      setDragWidth(start.narrowest)
    }
  }

  function cancelResize() {
    drag.current = null
    setDragWidth(null)
  }

  function finishResize(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    setSidebarWidth(start.narrowest)
    cancelResize()
  }

  function resizeFromKeyboard(event: KeyboardEvent<HTMLDivElement>) {
    if (!["ArrowLeft", "ArrowRight", "Home", "End", "Enter"].includes(event.key)) return
    event.preventDefault()
    if (event.key === "ArrowRight" || event.key === "End") return
    if (event.key === "Home" || event.key === "Enter" || sidebarWidth - 16 <= collapseThreshold) {
      toggleSidebar()
    } else {
      setSidebarWidth(sidebarWidth - 16)
    }
  }

  // 抽屉始终展开显示；桌面端按折叠状态显示图标态。
  const sidebar = (collapsed: boolean, closeDrawer: () => void) => (
    <div className="sidebar-content flex h-full min-w-0 flex-col gap-4 overflow-hidden p-3" data-collapsed={collapsed}>
      <div className="flex items-center justify-between">
        <span className="sidebar-label min-w-0 flex-1 overflow-hidden whitespace-nowrap"><Brand /></span>
        <Button
          variant="ghost"
          size="icon"
          aria-label={collapsed ? "展开侧栏" : "收起侧栏"}
          aria-expanded={!collapsed}
          aria-controls={sidebarId}
          className="hidden md:inline-flex"
          onClick={toggleSidebar}
        >
          {collapsed ? <PanelLeftOpen /> : <PanelLeftClose />}
        </Button>
        <Button variant="ghost" size="icon" aria-label="关闭导航" className="md:hidden" onClick={closeDrawer}>
          <X />
        </Button>
      </div>
      <Button
        variant="outline"
        aria-label={aiEnabled ? "新建会话" : "新建工作区"}
        title={aiEnabled ? "新建会话" : "新建工作区"}
        className="h-10 justify-start gap-0 overflow-hidden border-transparent bg-background/70 px-3 shadow-sm"
        onClick={() => { navigate(route === "db" || route === "excel" ? route : "plain", { new: String(Date.now()) }); closeDrawer() }}
      >
        <Plus /><span className="sidebar-label ml-2 whitespace-nowrap">{aiEnabled ? "新建会话" : "新建工作区"}</span>
      </Button>
      <nav aria-label="主导航" className="grid gap-0.5">
        {navItems.map(({ route: target, label, icon: Icon }) => {
          const active = route === target
          return (
            <button
              key={target}
              aria-current={active ? "page" : undefined}
              aria-label={label}
              title={label}
              onClick={() => { navigate(target); closeDrawer() }}
              className="nav-link overflow-hidden transition-ui"
            >
              <Icon className="size-4 shrink-0" strokeWidth={1.5} />
              <span className="sidebar-label whitespace-nowrap">{label}</span>
            </button>
          )
        })}
      </nav>
      <div className="sidebar-label min-h-0 flex-1 overflow-y-auto" inert={collapsed}>
        <p className="px-3 pb-3 pt-1 text-xs text-muted-foreground">最近会话</p>
        <RecentSessions onPick={closeDrawer} />
      </div>
      <UserMenu user={user} onLogout={onLogout} />
    </div>
  )

  return (
    <div className="app-shell flex h-dvh overflow-hidden bg-background">
      <aside
        id={sidebarId}
        aria-label="侧栏"
        data-resizing={dragWidth !== null}
        style={{ "--sidebar-width": `${visibleWidth}px` } as CSSProperties}
        className="app-sidebar relative hidden shrink-0 bg-sidebar md:block"
      >
        {sidebar(sidebarCollapsed, () => {})}
        <div
          role="separator"
          aria-label="调整侧栏宽度"
          aria-orientation="vertical"
          aria-controls={sidebarId}
          aria-valuemin={collapsedWidth}
          aria-valuemax={defaultSidebarWidth}
          aria-valuenow={Math.round(visibleWidth)}
          aria-description="向左缩窄侧栏，收起后使用顶部按钮展开"
          hidden={sidebarCollapsed}
          tabIndex={0}
          onPointerDown={startResize}
          onPointerMove={resizeFromPointer}
          onPointerUp={finishResize}
          onLostPointerCapture={cancelResize}
          onKeyDown={resizeFromKeyboard}
          className="sidebar-divider resize-divider absolute inset-y-[52px_4px] -right-1.5 z-20 w-3 touch-none select-none"
        />
      </aside>

      <Dialog.Root open={drawerOpen} onOpenChange={setDrawerOpen}>
        <Dialog.Portal>
          <Dialog.Overlay className="fixed inset-0 z-40 animate-[fade-in_180ms_ease-out] bg-black/30 backdrop-blur-xs md:hidden" />
          <Dialog.Content aria-describedby={undefined} className="fixed inset-y-0 left-0 z-50 w-72 max-w-[85vw] animate-[drawer-enter_180ms_ease-out] border-r border-sidebar-border bg-sidebar md:hidden">
            <Dialog.Title className="sr-only">导航</Dialog.Title>
            <aside aria-label="侧栏" className="h-full">
            {sidebar(false, () => setDrawerOpen(false))}
            </aside>
          </Dialog.Content>
        </Dialog.Portal>
      </Dialog.Root>

      <div className="flex min-w-0 flex-1 flex-col">
        <header className="flex h-[52px] shrink-0 items-center gap-2 border-b px-3 md:hidden">
          <Button variant="ghost" size="icon" aria-label="打开导航" onClick={() => setDrawerOpen(true)}><Menu /></Button>
          <Brand />
        </header>
        <main className="min-h-0 flex-1 overflow-hidden"><div key={route} className="h-full">{children}</div></main>
      </div>
    </div>
  )
}
