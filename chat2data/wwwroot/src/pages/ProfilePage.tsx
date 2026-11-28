// 个人中心分区展示用户资料、文件列表、主题设置和退出入口。
import { LogOut } from "lucide-react"
import { Avatar } from "../components/AppShell"
import { PageLayout } from "../components/PageLayout"
import { FileTable } from "../components/FileTable"
import { Button } from "../components/ui"
import { cn } from "../lib/utils"
import { type Theme, useApp } from "../store/app"

const themes: { value: Theme; label: string }[] = [
  { value: "light", label: "浅色" },
  { value: "dark", label: "深色" },
  { value: "system", label: "跟随系统" },
]

function Card({ title, children }: { title: string; children: React.ReactNode }) {
  return (
    <section aria-label={title} className="grid min-w-0 gap-5 border-b pb-8 last:border-0">
      <h2 className="text-sm font-medium">{title}</h2>
      {children}
    </section>
  )
}

export function ProfilePage({ onLogout }: { onLogout: () => void }) {
  const { user, theme, setTheme } = useApp()
  if (!user) return null
  return (
    <PageLayout title="个人中心" className="grid max-w-5xl gap-8">
        <Card title="个人资料">
          <div className="flex items-center gap-4">
            <Avatar nickname={user.nickname} className="size-14 bg-verdant/12 text-xl text-verdant" />
            <dl className="grid min-w-0 gap-1 text-sm">
              <div className="flex gap-2"><dt className="text-muted-foreground">昵称</dt><dd className="truncate">{user.nickname}</dd></div>
              <div className="flex gap-2"><dt className="text-muted-foreground">邮箱</dt><dd className="truncate">{user.email}</dd></div>
              <div className="flex gap-2"><dt className="text-muted-foreground">状态</dt><dd>在线</dd></div>
            </dl>
          </div>
        </Card>
        <Card title="我的文件"><FileTable /></Card>
        <Card title="外观设置">
          <div role="group" aria-label="主题" className="segmented">
            {themes.map((item) => (
              <button
                key={item.value}
                aria-pressed={theme === item.value}
                onClick={() => setTheme(item.value)}
                className={cn("h-8 rounded-md px-3 text-sm transition-ui", theme === item.value ? "bg-secondary" : "text-muted-foreground hover:text-foreground")}
              >
                {item.label}
              </button>
            ))}
          </div>
        </Card>
        <Card title="退出登录">
          <div><Button variant="outline" onClick={onLogout}><LogOut />退出登录</Button></div>
        </Card>
    </PageLayout>
  )
}
