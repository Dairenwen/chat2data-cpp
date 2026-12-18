// 应用外壳：可折叠侧栏、工作区导航、最近会话、用户菜单；移动端侧栏收成抽屉。
import { aiEnabled } from "../lib/constants"
import * as DropdownMenu from "@radix-ui/react-dropdown-menu"
import * as Dialog from "@radix-ui/react-dialog"
import { useQuery } from "@tanstack/react-query"
import {
  ArrowDown, ArrowUp, Ellipsis, Pin, PinOff, Trash2, Database, FileSpreadsheet, FolderOpen, History, LogOut, Menu, MessageSquare, Monitor, Moon, Palette,
  PanelLeftClose, PanelLeftOpen, Plus, Sun, UserRound, X,
} from "lucide-react"
import { type CSSProperties, type KeyboardEvent, type PointerEvent, type ReactNode, useEffect, useId, useMemo, useRef, useState } from "react"
import { DeleteSessionDialog } from "./DeleteSessionDialog"
import { toast } from "../store/toast"
import { ai, type ChatSession } from "../api/ai"
import { type UserInfo } from "../api/users"
import { cn, dateGroup, dateGroups } from "../lib/utils"
import { type Route, navigate, useHashRoute } from "../lib/router"
import { type Theme, useApp } from "../store/app"
import { Appearance } from "./Appearance"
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
  const initial = nickname.match(/\p{L}/u)?.[0] ?? Array.from(nickname.trim())[0] ?? "U"
  return (
    <svg aria-hidden="true" viewBox="0 0 40 40" className={cn("size-8 shrink-0 rounded-full bg-verdant/12 text-verdant", className)}>
      <text x="20" y="20" dy=".36em" textAnchor="middle" fill="currentColor" fontSize="18" fontWeight="500">{initial.toUpperCase()}</text>
    </svg>
  )
}

function UserMenu({ user, onLogout }: { user: UserInfo; onLogout: () => void }) {
  const { theme, setTheme } = useApp()
  const [appearance, setAppearance] = useState(false)
  return (
    <Dialog.Root open={appearance} onOpenChange={setAppearance}>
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
          <DropdownMenu.Item className={menuItem} onSelect={() => setAppearance(true)}>
            <Palette className="size-4" strokeWidth={1.5} />外观设置
          </DropdownMenu.Item>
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
    <Dialog.Portal>
      <Dialog.Overlay className="fixed inset-0 z-[60] bg-black/40" />
      <Dialog.Content className="fixed top-1/2 left-1/2 z-[61] max-h-[90dvh] w-[min(680px,94vw)] -translate-x-1/2 -translate-y-1/2 overflow-y-auto rounded-dialog border bg-background p-5 shadow-float sm:p-8">
        <Dialog.Title className="text-2xl font-medium">外观</Dialog.Title>
        <Dialog.Description className="mt-1 mb-6 text-sm text-muted-foreground">选择应用中显示的颜色和字体</Dialog.Description>
        <Dialog.Close asChild><Button variant="ghost" size="icon" aria-label="关闭外观设置" className="absolute top-4 right-4"><X /></Button></Dialog.Close>
        <Appearance />
      </Dialog.Content>
    </Dialog.Portal>
    </Dialog.Root>
  )
}

// 最近会话：按今天、昨天、近 7 天、更早分组；接口未接通时给出明确提示。
function RecentSessions({ onPick, userId }: { onPick: () => void; userId: string }) {
  const query = useQuery({ queryKey: ["chatSessions"], queryFn: ai.sessions, enabled: aiEnabled })
  const { query: routeQuery } = useHashRoute()
  const [removing, setRemoving] = useState<ChatSession | null>(null)
  const storageKey = `chat2data:sidebar:${userId}`
  type Layout = { pinned: string[]; order: string[] }
  const [layout, setLayout] = useState<Layout>(() => {
    try {
      const saved = JSON.parse(localStorage.getItem(storageKey) ?? "null")
      if (Array.isArray(saved?.pinned) && Array.isArray(saved?.order)) return saved
    } catch { /* 浏览器存储不可用时使用默认排序。 */ }
    return { pinned: [], order: [] }
  })
  function save(next: Layout) {
    setLayout(next)
    try { localStorage.setItem(storageKey, JSON.stringify(next)) }
    catch { toast.info("排序仅在当前页面有效。") }
  }
  const groups = useMemo(() => {
    const sorted = [...(query.data ?? [])].sort((a, b) => b.updatedAt - a.updatedAt)
    const pinned = sorted.filter((item) => layout.pinned.includes(item.chatSessionId))
    const recent = sorted.filter((item) => !layout.pinned.includes(item.chatSessionId)).slice(0, 30)
    const rank = (item: ChatSession) => layout.order.indexOf(item.chatSessionId)
    return [{ name: "已置顶", items: pinned }, ...dateGroups.map((name) => ({
      name, items: recent.filter((item) => dateGroup(item.updatedAt) === name),
    }))].filter((group) => group.items.length).map((group) => ({
      ...group, items: group.items.sort((a, b) => rank(a) - rank(b)),
    }))
  }, [query.data, layout])

  function move(items: ChatSession[], index: number, offset: number) {
    const ids = items.map((item) => item.chatSessionId)
    const [id] = ids.splice(index, 1)
    ids.splice(index + offset, 0, id)
    save({ ...layout, order: [...ids, ...layout.order.filter((key) => !ids.includes(key))] })
  }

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
    <div className="grid grid-cols-1 gap-3">
      <DeleteSessionDialog removing={removing} setRemoving={setRemoving} />
      {groups.map((group) => (
        <div key={group.name}>
          <p className="px-2 pb-1 text-xs text-muted-foreground">{group.name}</p>
          {group.items.map((item, index) => {
            const id = item.chatSessionId
            const title = item.title || item.firstUserMessageContent || "新会话"
            const pinned = layout.pinned.includes(id)
            const active = routeQuery.get("open") === id
            return (
              <div key={id} className={cn("group flex min-w-0 items-center rounded-lg pr-1 transition-ui hover:bg-accent has-[[data-state=open]]:bg-accent", active && "bg-accent")}>
                <button title={title} aria-current={active ? "page" : undefined}
                  onClick={() => { navigate(item.sessionType, { open: id }); onPick() }}
                  className="min-w-0 flex-1 truncate px-2 py-1.5 text-left text-sm">
                  {title}
                </button>
                <DropdownMenu.Root>
                  <DropdownMenu.Trigger aria-label={`会话操作：${title}`} title="会话操作"
                    className={cn("grid size-7 shrink-0 place-items-center rounded-md text-muted-foreground hover:bg-background hover:text-foreground focus-visible:opacity-100 group-hover:opacity-100 data-[state=open]:opacity-100", !active && "md:opacity-0")}>
                    <Ellipsis className="size-4" />
                  </DropdownMenu.Trigger>
                  <DropdownMenu.Portal>
                    <DropdownMenu.Content align="start" sideOffset={4} collisionPadding={8}
                      className="z-[60] min-w-40 rounded-xl border bg-popover p-1 shadow-float [&_svg]:size-4">
                      <DropdownMenu.Item className={menuItem} onSelect={() => save({
                        ...layout, pinned: pinned ? layout.pinned.filter((key) => key !== id) : [id, ...layout.pinned],
                      })}>
                        {pinned ? <PinOff /> : <Pin />}{pinned ? "取消置顶" : "置顶会话"}
                      </DropdownMenu.Item>
                      <DropdownMenu.Item className={cn(menuItem, "data-[disabled]:opacity-40")} disabled={index === 0}
                        onSelect={() => move(group.items, index, -1)}><ArrowUp />上移</DropdownMenu.Item>
                      <DropdownMenu.Item className={cn(menuItem, "data-[disabled]:opacity-40")} disabled={index === group.items.length - 1}
                        onSelect={() => move(group.items, index, 1)}><ArrowDown />下移</DropdownMenu.Item>
                      <DropdownMenu.Separator className="my-1 h-px bg-border" />
                      <DropdownMenu.Item className={cn(menuItem, "text-destructive")} onSelect={() => setRemoving(item)}>
                        <Trash2 />删除会话
                      </DropdownMenu.Item>
                    </DropdownMenu.Content>
                  </DropdownMenu.Portal>
                </DropdownMenu.Root>
              </div>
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
  const drag = useRef<{ pointerId: number; clientX: number; width: number; currentWidth: number } | null>(null)
  const sidebarId = useId()
  const desktop = useMediaQuery("(min-width: 768px)")
  const visibleWidth = dragWidth ?? (sidebarCollapsed ? collapsedWidth : sidebarWidth)
  useEffect(() => { if (desktop) setDrawerOpen(false) }, [desktop])

  function startResize(event: PointerEvent<HTMLDivElement>) {
    if (event.button !== 0 || drag.current || sidebarCollapsed) return
    event.preventDefault()
    event.currentTarget.setPointerCapture(event.pointerId)
    drag.current = { pointerId: event.pointerId, clientX: event.clientX, width: sidebarWidth, currentWidth: sidebarWidth }
    setDragWidth(sidebarWidth)
  }

  function resizeFromPointer(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    start.currentWidth = Math.min(defaultSidebarWidth, start.width + event.clientX - start.clientX)
    if (start.currentWidth <= collapseThreshold) {
      // 拖过阈值时吸附到图标栏，重新展开沿用拖动前的宽度。
      toggleSidebar()
      cancelResize()
      event.currentTarget.releasePointerCapture(event.pointerId)
    } else {
      setDragWidth(start.currentWidth)
    }
  }

  function cancelResize() {
    drag.current = null
    setDragWidth(null)
  }

  function finishResize(event: PointerEvent<HTMLDivElement>) {
    const start = drag.current
    if (!start || start.pointerId !== event.pointerId) return
    setSidebarWidth(start.currentWidth)
    cancelResize()
  }

  function resizeFromKeyboard(event: KeyboardEvent<HTMLDivElement>) {
    if (!["ArrowLeft", "ArrowRight", "Home", "End", "Enter"].includes(event.key)) return
    event.preventDefault()
    if (event.key === "ArrowRight" || event.key === "End") {
      setSidebarWidth(event.key === "End" ? defaultSidebarWidth : Math.min(defaultSidebarWidth, sidebarWidth + 16))
      return
    }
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
        <p className="px-2 pb-3 pt-1 text-xs text-muted-foreground">最近会话</p>
        <RecentSessions key={user.userId} userId={user.userId} onPick={closeDrawer} />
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
          aria-description="左右拖动调整侧栏，向左收起后使用顶部按钮展开"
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
