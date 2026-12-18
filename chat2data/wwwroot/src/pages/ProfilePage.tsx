// 个人中心分区展示用户资料、文件列表、主题设置和退出入口。
import { QuestionActivity } from "../components/QuestionActivity"
import { aiEnabled } from "../lib/constants"
import { LogOut } from "lucide-react"
import { Avatar } from "../components/AppShell"
import { PageLayout } from "../components/PageLayout"
import { FileTable } from "../components/FileTable"
import { Button } from "../components/ui"
import { Appearance } from "../components/Appearance"
import { useApp } from "../store/app"

function Card({ title, children }: { title: string; children: React.ReactNode }) {
  return (
    <section aria-label={title} className="grid min-w-0 gap-5 border-b pb-8 last:border-0">
      <h2 className="text-lg font-semibold">{title}</h2>
      {children}
    </section>
  )
}

export function ProfilePage({ onLogout }: { onLogout: () => void }) {
  const user = useApp(state => state.user)
  if (!user) return null
  return (
    <PageLayout title="个人中心" className="grid max-w-5xl gap-8">
        <Card title="个人资料">
          <div className="grid min-w-0 justify-items-center gap-2 text-center">
            <Avatar nickname={user.nickname} className="mb-1 size-20 bg-verdant/12 text-3xl text-verdant" />
            <strong className="max-w-full break-all text-xl font-semibold">{user.nickname}</strong>
            <span className="max-w-full break-all text-xs text-muted-foreground">{user.email} · 在线</span>
          </div>
          {aiEnabled && <QuestionActivity userId={user.userId} />}
        </Card>
        <Card title="我的文件"><FileTable /></Card>
        <Card title="外观设置">
          <Appearance />
        </Card>
        <Card title="退出登录">
          <div><Button variant="outline" onClick={onLogout}><LogOut />退出登录</Button></div>
        </Card>
    </PageLayout>
  )
}
